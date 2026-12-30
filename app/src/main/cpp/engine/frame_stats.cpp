#include "frame_stats.h"

#include <cstdio>
#include <initializer_list>

#include "../stats.h"

void FrameStats::start(int64_t nowNs, bool alternate) {
    start_ = nowNs;
    alternate_ = alternate;
}

// Frames captured just before the start belong to the first phase.
int64_t FrameStats::segment(int64_t timeNs) const {
    return !alternate_ || timeNs < start_ ? 0 : (timeNs - start_) / kPhaseNs;
}

bool FrameStats::on(int64_t timeNs) const { return segment(timeNs) % 2 == 0; }

int64_t FrameStats::nextSwitch(int64_t timeNs) const {
    return alternate_ && start_ != 0 ? start_ + (segment(timeNs) + 1) * kPhaseNs : 0;
}

void FrameStats::pause() {
    lastCapture_ = 0;
    lastShown_ = 0;
}

FrameStats::Side* FrameStats::interval(int64_t fromNs, int64_t toNs) {
    const int64_t at = segment(fromNs);
    if (segment(toNs) != at) return nullptr;
    if (at > 0 && fromNs - (start_ + at * kPhaseNs) < kSettleNs) return nullptr;
    return &side(fromNs);
}

void FrameStats::captured(int64_t timestampNs) {
    const int64_t gap = timestampNs - lastCapture_;
    if (lastCapture_ != 0 && gap > 0 && gap < kPauseNs) {
        for (Side* s : {&total_, interval(lastCapture_, timestampNs)}) {
            if (s == nullptr) continue;
            s->captureMs.add(static_cast<double>(gap) / 1e6);
            ++s->intervals;
            if (gap >= kLongGapNs) ++s->longGaps;
        }
    }
    lastCapture_ = timestampNs;
}

void FrameStats::real(int64_t captureNs) {
    ++total_.counts.real;
    ++side(captureNs).counts.real;
}

void FrameStats::middle(int64_t captureNs) {
    ++total_.counts.middle;
    ++side(captureNs).counts.middle;
}

void FrameStats::skipped(Skip reason, int64_t captureNs) {
    for (Side* s : {&total_, &side(captureNs)}) {
        switch (reason) {
            case Skip::Late: ++s->counts.skippedLate; break;
            case Skip::SceneCut: ++s->counts.skippedSceneCut; break;
            case Skip::Duplicate: ++s->counts.skippedDuplicate; break;
            case Skip::Rate: ++s->counts.skippedRate; break;
        }
    }
}

void FrameStats::shown(bool isReal, int64_t captureNs, int64_t actualNs) {
    const int64_t gap = actualNs - lastShown_;
    if (lastShown_ != 0 && gap > 0 && gap < kPauseNs) {
        for (Side* s : {&total_, interval(lastShown_, actualNs)}) {
            if (s != nullptr) s->displayMs.add(static_cast<double>(gap) / 1e6);
        }
    }
    if (actualNs > lastShown_) lastShown_ = actualNs;
    double ms = 0;
    if (!isReal || !latencySampleMs(actualNs, captureNs, ms)) return;
    total_.latencyMs.add(ms);
    // Right after a switch the delay still carries over from the other side.
    const int64_t at = segment(captureNs);
    if (at > 0 && captureNs - (start_ + at * kPhaseNs) < kSettleNs) return;
    side(captureNs).latencyMs.add(ms);
}

void FrameStats::stage(Stage which, int64_t captureNs, int64_t fromNs, int64_t toNs) {
    double ms = 0;
    if (!latencySampleMs(toNs, fromNs, ms)) return;
    const auto i = static_cast<size_t>(which);
    total_.stageMs[i].add(ms);
    side(captureNs).stageMs[i].add(ms);
    recentMs_[i].add(ms);
}

std::string FrameStats::takeStages() {
    std::string text;
    for (size_t i = 0; i < kStages; ++i) {
        char part[48];
        std::snprintf(part, sizeof part, "%s%s=%.1f/%.1f", i == 0 ? "" : " ", kStageNames[i],
                      percentile(recentMs_[i].values(), 50), percentile(recentMs_[i].values(), 95));
        text += part;
        recentMs_[i] = SampleRing();
    }
    return text;
}

SideReport FrameStats::finish(const Side& side) {
    SideReport r = side.counts;
    r.captureIntervalMedianMs = percentile(side.captureMs.values(), 50);
    if (side.intervals != 0) {
        r.captureGapShare =
            static_cast<double>(side.longGaps) / static_cast<double>(side.intervals);
    }
    r.displayIntervalMedianMs = percentile(side.displayMs.values(), 50);
    r.displayIntervalP95Ms = percentile(side.displayMs.values(), 95);
    r.latencyMedianMs = percentile(side.latencyMs.values(), 50);
    r.latencyP95Ms = percentile(side.latencyMs.values(), 95);
    for (size_t i = 0; i < kStages; ++i) {
        r.stages[i].medianMs = percentile(side.stageMs[i].values(), 50);
        r.stages[i].p95Ms = percentile(side.stageMs[i].values(), 95);
    }
    return r;
}

void FrameStats::fill(FrameGenReport& report) const {
    report.total = finish(total_);
    report.on = finish(on_);
    report.off = finish(off_);
}
