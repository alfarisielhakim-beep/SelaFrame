#include "pacer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>

#include "../stats.h"

namespace {

constexpr size_t kRateGaps = 6;
constexpr int64_t kLateNs = 12'000'000;  // a refresh at 120 Hz and the rounding to it
constexpr size_t kReadySamples = 90;
constexpr size_t kRecentSamples = 10;
constexpr size_t kSettleSamples = 10;  // the delay jumps to its value this long
constexpr double kRiseMs = 2.0;        // per frame
constexpr double kFallMs = 0.2;
constexpr double kDeadbandMs = 4.0;    // do not shrink the delay for less
constexpr int64_t kUsualPeriodNs = 33'333'333;

}  // namespace

bool FrameClock::add(int64_t t) {
    const int64_t gap = t - last_;
    const bool first = last_ == 0;
    last_ = t;
    if (first || gap <= 0 || gap > kRelockGapNs) {
        time_ = t;
        period_ = 0;
        gaps_.clear();
        return false;
    }
    gaps_.push_back(gap);
    if (gaps_.size() > kRateGaps) gaps_.erase(gaps_.begin());
    if (period_ == 0) {
        time_ = t;
        period_ = gap;
        settling_ = true;
        return true;
    }
    const int64_t mean = std::accumulate(gaps_.begin(), gaps_.end(), int64_t{0}) /
                         static_cast<int64_t>(gaps_.size());
    if (settling_) {
        period_ = mean;  // jitter makes a single gap up to half a period wrong
        settling_ = gaps_.size() < kRateGaps;
    } else if (gaps_.size() == kRateGaps) {
        auto sorted = gaps_;
        std::sort(sorted.begin(), sorted.end());
        const int64_t median = (sorted[kRateGaps / 2 - 1] + sorted[kRateGaps / 2]) / 2;
        // The game changed its rate. Jitter moves the median alone, a single hitch the mean alone.
        const auto off = [this](int64_t value) { return std::llabs(value - period_) * 7 > period_; };
        if (off(median) && off(mean)) {
            period_ = median;
            time_ = t;
            gaps_.clear();
            settling_ = true;
            return false;
        }
    }
    // A frame may come one refresh late, which at 60 fps is half a period, and is then still the
    // next frame. At lower rates half a period is a hitch.
    const int64_t late = std::max(period_ * 45 / 100, std::min(period_ * 55 / 100, kLateNs));
    const int64_t byGap = (gap + period_ / 2) / period_;
    const int64_t byTime = (t - time_ - late + period_ - 1) / period_;
    const int64_t frames = std::max<int64_t>(1, std::min(byGap, byTime));
    const int64_t predicted = time_ + frames * period_;
    const int64_t error = t - predicted;
    const bool continuous = gap * 100 <= period_ * (frames == 1 ? 190 : 145);
    if (std::llabs(error) > late) {
        time_ = t;  // a hitch moved the phase
    } else {
        time_ = predicted + error / 10;
        period_ += error / (100 * frames);
    }
    return continuous;
}

void Pacer::setRefresh(int64_t ns) {
    if (ns >= 2'000'000 && ns <= 50'000'000) refresh_ = ns;
}

void Pacer::reset() {
    clock_.reset();
    before_.reset();
    for (auto& kind : issued_) kind[0] = kind[1] = 0;
    anchor_ = 0;
    lastSlot_ = 0;
    lastTime_ = 0;
}

void Pacer::presented(int64_t slot, int64_t actualNs) {
    if (slot == 0) return;
    if (actualNs > slot + refresh_ / 2) {
        extra_ = std::min<int64_t>(extra_ + 1'000'000, 2 * refresh_);
    } else {
        extra_ = std::max<int64_t>(extra_ - 20'000, 0);
    }
}

bool Pacer::frame(int64_t timestampNs) {
    before_ = clock_;
    const bool continuous = clock_.add(timestampNs);
    const int64_t period = clock_.period();
    // Twice the rate has to fit on the panel.
    return continuous && period >= std::max(kMinMiddlePeriodNs, refresh_ * 7 / 4) &&
           period <= kMaxMiddlePeriodNs;
}

int64_t Pacer::align(int64_t t) const {
    const int64_t d = t - anchor_;
    const int64_t n = (d >= 0 ? d + refresh_ / 2 : d - refresh_ / 2) / refresh_;
    return anchor_ + n * refresh_;
}

int64_t Pacer::alignUp(int64_t t) const {
    const int64_t slot = align(t);
    return slot < t - refresh_ / 4 ? slot + refresh_ : slot;
}

void Pacer::follow(double readyMs) {
    const int64_t period = clock_.period() != 0 ? clock_.period() : kUsualPeriodNs;
    // At another frame rate the old ready times say little: settle anew.
    if (delayPeriod_ != 0 && std::llabs(period - delayPeriod_) * 4 > delayPeriod_) ready_.clear();
    delayPeriod_ = period;
    ready_.push_back(readyMs);
    if (ready_.size() > kReadySamples) ready_.pop_front();
    const double margin = static_cast<double>(minLead()) / 1e6 + 3.0;
    // The long history ignores a few stragglers; the newest few notice quickly when everything
    // has become slower.
    const auto newest = ready_.end() - std::min(ready_.size(), kRecentSamples);
    const double usual = std::max(percentile({ready_.begin(), ready_.end()}, 90),
                                  percentile({newest, ready_.end()}, 70));
    const double wanted =
        std::min(kMaxDelayMs, usual + static_cast<double>(period) / 2e6 + margin);
    if (ready_.size() <= kSettleSamples) {
        delayMs_ = wanted;
    } else if (wanted > delayMs_) {
        delayMs_ += std::min(wanted - delayMs_, kRiseMs);
    } else if (wanted < delayMs_ - kDeadbandMs) {
        delayMs_ -= kFallMs;
    }
    delayMs_ = std::clamp(delayMs_, 0.0, kMaxDelayMs);
}

Pacer::Plan Pacer::ready(int64_t nowNs, bool middle, int64_t assumedNs) {
    const int64_t time = clock_.time();
    const int64_t period = clock_.period() != 0 ? clock_.period() : kUsualPeriodNs;
    const double sample = static_cast<double>(nowNs + assumedNs - time) / 1e6;
    if (sample > -50 && sample < 500) follow(sample);

    const int64_t target = time + static_cast<int64_t>(delayMs_ * 1e6);
    if (anchor_ == 0) anchor_ = target;
    Plan plan;
    plan.real = alignUp(target);
    const int64_t slotsPerFrame = std::max<int64_t>(1, (period + refresh_ / 2) / refresh_);
    if (lastSlot_ != 0) {
        // Keep the cadence unless the target has moved well away from it. Hardly ever earlier than
        // the target: the middle frame would run out of time.
        const int64_t frames = std::max<int64_t>(1, (time - lastTime_ + period / 2) / period);
        const int64_t expected = align(lastSlot_ + frames * slotsPerFrame * refresh_);
        if (expected >= target - refresh_ / 4 && expected <= target + refresh_) plan.real = expected;
    }
    int64_t earliest = nowNs + minLead();
    if (lastSlot_ != 0) earliest = std::max(earliest, lastSlot_ + refresh_);
    if (plan.real < earliest - refresh_ / 4) plan.real = alignUp(earliest);

    if (middle) {
        const int64_t half = std::max<int64_t>(1, (period + refresh_) / (2 * refresh_));
        const int64_t slot = plan.real - half * refresh_;
        if (!middleDue(slot, nowNs) || (lastSlot_ != 0 && slot < lastSlot_ + refresh_ / 2)) {
            plan.middleLate = true;
        } else {
            plan.middle = slot;
        }
    }
    lastSlot_ = plan.real;
    lastTime_ = time;
    return plan;
}

bool LateRule::add(int64_t nowNs, bool late) {
    if (settled_ == 0) settle(nowNs);
    if (nowNs < settled_) {
        last_ = 0;
        return false;
    }
    if (last_ != 0) judged_ += std::clamp<int64_t>(nowNs - last_, 0, kMaxGapNs);
    last_ = nowNs;
    while (!entries_.empty() && judged_ - entries_.front().time > kWindowNs) {
        if (entries_.front().late) --late_;
        entries_.pop_front();
    }
    entries_.push_back({judged_, late});
    if (late) ++late_;
    return judged_ >= kWindowNs && entries_.size() >= kMinSamples && late_ * 2 > entries_.size();
}

void RestRule::broke(int64_t nowNs) {
    const bool soon = length_ != 0 && nowNs - until_ <= kHeldNs;
    length_ = soon ? std::min(2 * length_, kMaxNs) : kFirstNs;
    until_ = nowNs + length_;
}
