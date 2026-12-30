#pragma once

#include <cstdint>
#include <string>

#include "../report.h"

// The on/off timeline of the automatic comparison and the numbers kept for each side of it.
// Pure logic, host-testable; times are nanoseconds of CLOCK_MONOTONIC.

constexpr int64_t kPhaseNs = 10'000'000'000;
constexpr int64_t kSettleNs = 1'000'000'000;  // left out after each switch
constexpr int64_t kPauseNs = 1'000'000'000;   // a longer gap is a pause, not an interval
constexpr int64_t kLongGapNs = 49'000'000;    // capture gaps from here on count against the game

// Whether to log progress again: every 2 seconds in the first 10 of a session, then every 10.
// lastNs: the last line, 0 before the first.
constexpr bool progressDue(int64_t startNs, int64_t lastNs, int64_t nowNs) {
    const int64_t from = lastNs > startNs ? lastNs : startNs;
    return nowNs - from >= (from - startNs < 9'000'000'000 ? 2'000'000'000 : 10'000'000'000);
}

enum class Skip { Late, SceneCut, Duplicate, Rate };

class FrameStats {
public:
    // Starts the timeline with generation on. alternate: off and on again every kPhaseNs.
    void start(int64_t nowNs, bool alternate);
    bool started() const { return start_ != 0; }
    int64_t startTime() const { return start_; }
    bool on(int64_t timeNs) const;               // generation wanted for a frame captured then
    int64_t nextSwitch(int64_t timeNs) const;    // 0 if there is none

    // Forgets the previous times, after a pause.
    void pause();
    void captured(int64_t timestampNs);  // every captured frame, in order
    void real(int64_t captureNs);        // a real frame presented
    void middle(int64_t captureNs);      // a middle frame presented
    void skipped(Skip reason, int64_t captureNs);
    // From display timing, in presentation order. isReal also gives a latency sample.
    void shown(bool isReal, int64_t captureNs, int64_t actualNs);
    // How long one stage of a real frame took. Implausible durations are left out.
    void stage(Stage which, int64_t captureNs, int64_t fromNs, int64_t toNs);
    // "arrive=12.0/30.1 fence=..." for the log: median/p95 of the stages since the last call.
    std::string takeStages();

    void fill(FrameGenReport& report) const;
    const SideReport& counts() const { return total_.counts; }  // the counters only

private:
    struct Side {
        SideReport counts;
        SampleRing captureMs;
        SampleRing displayMs;
        SampleRing latencyMs;
        SampleRing stageMs[kStages];
        uint64_t intervals = 0;
        uint64_t longGaps = 0;
    };

    int64_t segment(int64_t timeNs) const;
    Side& side(int64_t timeNs) { return on(timeNs) ? on_ : off_; }
    // The side an interval belongs to, or nullptr if it spans a switch or starts right after one.
    Side* interval(int64_t fromNs, int64_t toNs);
    static SideReport finish(const Side& side);

    int64_t start_ = 0;
    bool alternate_ = false;
    int64_t lastCapture_ = 0;
    int64_t lastShown_ = 0;
    Side total_;
    Side on_;
    Side off_;
    SampleRing recentMs_[kStages];  // for takeStages()
};
