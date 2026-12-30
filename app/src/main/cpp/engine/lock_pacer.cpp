#include "lock_pacer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "../stats.h"

namespace {

constexpr size_t kNeedSamples = 90;
constexpr size_t kSettleSamples = 10;  // the delay jumps to its value this long
constexpr double kRiseMs = 3.0;        // per frame
constexpr double kFallMs = 0.2;
constexpr double kDeadbandMs = 4.0;    // do not shrink the delay for less
constexpr double kAlignMs = 0.4;       // per frame, towards the delay that hits captured frames
constexpr double kAlignSlackMs = 2.0;  // that delay may be this much below what is wanted
constexpr double kAlignable = 0.03;    // how far the period may be from whole steps
constexpr double kMarginMs = 3.0;
constexpr double kSnapLow = 0.08;      // phases this close to a frame show the frame itself
constexpr double kSnapHigh = 0.92;
constexpr int64_t kUsualPeriodNs = 33'333'333;
constexpr int64_t kMinSpacingNs = 1'000'000;  // of two smoothed frame times
constexpr int64_t kArrivingNs = 1'000'000'000;  // a longer gap between pictures is a pause

}  // namespace

void LockPacer::setRefresh(int64_t ns) {
    if (ns < 2'000'000 || ns > 50'000'000) return;
    if (std::llabs(ns - refresh_) * 50 > refresh_) state_.next = 0;  // another grid
    refresh_ = ns;
}

int64_t LockPacer::step() const {
    const double refreshes = 1e9 / fps_ / static_cast<double>(refresh_);
    return std::max<int64_t>(1, std::llround(refreshes)) * refresh_;
}

void LockPacer::presented(int64_t slot, int64_t actualNs) {
    if (slot == 0) return;
    if (actualNs > slot + refresh_ / 2) {
        extra_ = std::min<int64_t>(extra_ + 1'000'000, 2 * refresh_);
    } else {
        extra_ = std::max<int64_t>(extra_ - 20'000, 0);
    }
}

void LockPacer::reset() {
    const int64_t last = state_.last;  // slots only increase, also across a pause
    state_ = State();
    state_.last = last;
    before_ = state_;
    anchor_ = 0;
    issued_ = 0;
    goalMs_ = 0;
}

int64_t LockPacer::align(int64_t t) const {
    const int64_t d = t - anchor_;
    const int64_t n = (d >= 0 ? d + refresh_ / 2 : d - refresh_ / 2) / refresh_;
    return anchor_ + n * refresh_;
}

int64_t LockPacer::alignUp(int64_t t) const {
    const int64_t slot = align(t);
    return slot < t - refresh_ / 4 ? slot + refresh_ : slot;
}

int64_t LockPacer::gridFrom(int64_t t) const {
    if (t <= state_.next) return state_.next;
    const int64_t step = this->step();
    return state_.next + (t - state_.next + step - 1) / step * step;
}

void LockPacer::frame(int64_t timestampNs) {
    before_ = state_;
    State& s = state_;
    const bool first = s.raw == 0;
    const int64_t gap = timestampNs - s.raw;
    s.clock.add(timestampNs);
    const int64_t time = first ? s.clock.time() : std::max(s.clock.time(), s.time + kMinSpacingNs);
    s.paired = !first && gap > 0 && gap <= kRelockGapNs;
    s.previous = s.time;
    s.time = time;
    s.raw = timestampNs;
    // Stay on the display's refreshes; this moves open slots by half a refresh at most.
    if (anchor_ != 0 && s.next != 0 && align(s.next) > s.last) s.next = align(s.next);
}

LockPacer::Plan LockPacer::plan(int64_t soonestNs, bool generate) {
    Plan plan;
    State& s = state_;
    if (s.raw == 0) return plan;
    const int64_t step = this->step();
    const auto delay = static_cast<int64_t>(delayMs_ * 1e6);
    const bool empty = s.last == 0;
    if (s.next == 0) {
        s.next = alignUp(empty ? soonestNs : std::max({soonestNs, s.time + delay, s.last + step}));
    }

    if (!s.paired || !generate || empty) {
        // The newest frame alone, at the last slot whose time it has reached. A first frame, or
        // one after a gap, may be all there is: it gets the next slot even if none has.
        const bool reached = s.next - delay <= s.time;
        if (!reached && s.paired) return plan;
        const int64_t wanted = reached && !empty ? s.next + (s.time + delay - s.next) / step * step : s.next;
        const int64_t slot = std::max(wanted, gridFrom(soonestNs));
        plan.items.push_back({slot, 1});
        s.next = slot + step;
        s.last = slot;
        s.shown = s.time;
        return plan;
    }

    // Slots more than a step before the frame before are history.
    s.next = gridFrom(s.previous + delay - step);
    const int64_t gap = s.time - s.previous;
    const bool between = gap * 5 >= step * 6;  // closer frames: the nearer one will do
    int made = 0;
    for (; s.next - delay <= s.time; s.next += step) {
        const int64_t content = s.next - delay;
        if (content <= s.shown) continue;
        const bool unused = s.previous > s.shown;  // the frame before has not been shown
        double phase = static_cast<double>(content - s.previous) / static_cast<double>(gap);
        if (!between) {
            phase = phase < 0.5 && unused ? 0 : 1;
        } else if (phase > kSnapHigh) {
            phase = 1;
        } else if (phase < kSnapLow) {
            phase = unused ? 0 : kSnapLow;
        }
        // Never the same picture twice.
        const int64_t picture = s.previous + std::llround(phase * static_cast<double>(gap));
        if (picture <= s.shown) continue;
        const Item item{s.next, static_cast<float>(phase)};
        if (s.next < soonestNs) {
            plan.lateGenerated += item.generated();
            continue;
        }
        if (item.generated() && made == kMaxLockGenerated) continue;
        made += item.generated();
        plan.items.push_back(item);
        s.last = s.next;
        s.shown = picture;
    }
    return plan;
}

void LockPacer::cut(Plan& plan) {
    plan.lateGenerated = 0;
    if (plan.items.empty()) return;
    plan.items = {{plan.items.back().slot, 1}};
    state_.shown = state_.time;
}

void LockPacer::ready(int64_t nowNs) {
    const State& s = state_;
    if (s.raw == 0) return;
    const int64_t period = s.clock.period() != 0 ? s.clock.period() : kUsualPeriodNs;
    // The first slot after the frame before needs this picture: D reaches back to that frame.
    // Frames after a pause say nothing, except at the very start.
    if (s.paired || need_.empty()) {
        const int64_t from = s.paired ? s.previous : s.time - period;
        const double need = static_cast<double>(nowNs - from) / 1e6;
        if (need > -50 && need < 500) {
            need_.push_back(need);
            if (need_.size() > kNeedSamples) need_.pop_front();
        }
    }
    follow();
}

void LockPacer::follow() {
    if (need_.empty()) return;
    const double step = static_cast<double>(this->step()) / 1e6;
    const double cap = queue_ > 0 ? std::min(kMaxLockDelayMs, queue_ * step) : kMaxLockDelayMs;
    const double wanted = std::min(cap, percentile({need_.begin(), need_.end()}, 95) +
                                            static_cast<double>(minLead()) / 1e6 + kMarginMs);
    if (need_.size() <= kSettleSamples) {
        delayMs_ = wanted;
        goalMs_ = 0;
        return;
    }
    const double period = static_cast<double>(state_.clock.period()) / 1e6;
    const double steps = std::round(period / step);
    if (steps >= 1 && std::fabs(period - steps * step) <= kAlignable * period && state_.next != 0) {
        // Seek a delay at which every steps-th slot falls on a captured frame. It is kept until it
        // is clearly too short or a whole step too long, so that it does not go back and forth.
        double goal = goalMs_ > 0 ? goalMs_ : delayMs_;
        goal += std::remainder(static_cast<double>(state_.next - state_.time) / 1e6 - goal, step);
        while (goal < wanted - kAlignSlackMs) goal += step;
        while (goal - step >= wanted + kDeadbandMs) goal -= step;
        while (goal > cap) goal -= step;
        goalMs_ = goal;
        if (goal > delayMs_) {
            delayMs_ += std::min(goal - delayMs_, delayMs_ < wanted ? kRiseMs : kAlignMs);
        } else {
            delayMs_ -= std::min(delayMs_ - goal, kAlignMs);
        }
    } else {
        goalMs_ = 0;
        if (wanted > delayMs_) {
            delayMs_ += std::min(wanted - delayMs_, kRiseMs);
        } else if (wanted < delayMs_ - kDeadbandMs) {
            delayMs_ -= kFallMs;
        }
    }
    delayMs_ = std::clamp(delayMs_, 0.0, cap);
}

int64_t LockPacer::flush(int64_t nowNs) {
    State& s = state_;
    const int64_t step = this->step();
    const int64_t soonest = nowNs + minLead();
    if (s.next == 0) s.next = alignUp(std::max(soonest, s.last + step));
    const int64_t slot = gridFrom(soonest);
    s.next = slot + step;
    s.last = slot;
    s.shown = s.time;
    return slot;
}

int LockPacer::issued(int64_t slot) {
    int64_t passed = 0;
    if (issued_ != 0 && slot > issued_ && slot - issued_ <= kArrivingNs) {
        const int64_t step = this->step();
        passed = (slot - issued_ + step / 2) / step - 1;
    }
    issued_ = slot;
    return static_cast<int>(std::max<int64_t>(0, passed));
}
