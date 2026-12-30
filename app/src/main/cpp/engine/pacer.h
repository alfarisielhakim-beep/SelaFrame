#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

// Decides when captured and generated frames are shown. Pure logic, host-testable. Every time is
// in nanoseconds of CLOCK_MONOTONIC, the clock of capture timestamps and of display timing.

constexpr int64_t kRelockGapNs = 100'000'000;   // a longer pause restarts the clock
constexpr int64_t kMinMiddlePeriodNs = 15'000'000;  // a 60 fps game becomes 120
constexpr int64_t kMaxMiddlePeriodNs = 70'000'000;
constexpr double kMaxDelayMs = 100.0;

// Smooths capture timestamps, which jitter by a display refresh, into a steady clock.
class FrameClock {
public:
    void reset() { *this = FrameClock(); }
    // Adds the timestamp of a new frame. True if it follows the one before it without a gap, so
    // that a frame halfway between the two makes sense.
    bool add(int64_t timestampNs);
    int64_t time() const { return time_; }      // smoothed time of the newest frame
    int64_t period() const { return period_; }  // 0 while unknown

private:
    int64_t last_ = 0;
    int64_t time_ = 0;
    int64_t period_ = 0;
    std::vector<int64_t> gaps_;  // the newest few, to notice a change of rate
    bool settling_ = false;      // period_ is still the mean of gaps_
};

// A real frame captured at t is shown at t + D, the frame halfway before it at t - period/2 + D.
// D follows the time it takes until a frame is ready and changes slowly.
class Pacer {
public:
    struct Plan {
        int64_t middle = 0;  // vsync time to show at; 0: no middle frame
        int64_t real = 0;
        bool middleLate = false;  // wanted, but its slot can no longer be met
    };

    void setRefresh(int64_t ns);
    int64_t refresh() const { return refresh_; }
    // Forgets the clock and the schedule after a pause; keeps the delay.
    void reset();
    // A time at which the display did refresh, to align to.
    void anchor(int64_t vsyncNs) { anchor_ = vsyncNs; }
    // What display timing reported for a frame planned for slot. Late frames widen the margin.
    void presented(int64_t slot, int64_t actualNs);

    // A new real frame. True if a middle frame may be made for it.
    bool frame(int64_t timestampNs);
    // Takes that frame back: it turned out to repeat the one before.
    void dropFrame() { clock_ = before_; }
    // That frame can be presented from nowNs on. assumedNs: what making the middle frame would
    // have added, when it was not made, so that the delay stays the same without it.
    Plan ready(int64_t nowNs, bool middle, int64_t assumedNs = 0);

    // Least time between presenting and the slot.
    int64_t minLead() const { return refresh_ + 1'000'000 + extra_; }
    // From when on the next middle or real frame may be presented, 0: at once. With only one ahead,
    // delays above about 80 ms lost frames that were ready in time.
    static constexpr int kAhead = 2;
    int64_t issueAt(bool middle) const { return issued_[middle][0]; }
    void issued(bool middle, int64_t slot) {
        issued_[middle][0] = issued_[middle][1];
        issued_[middle][1] = slot;
    }
    bool middleDue(int64_t slot, int64_t nowNs) const { return slot - nowNs >= minLead(); }
    // The desiredPresentTime that makes a frame appear at this refresh and not an earlier one.
    int64_t desiredTime(int64_t slot) const { return slot - refresh_ / 2; }

    double delayMs() const { return delayMs_; }
    int64_t period() const { return clock_.period(); }

private:
    int64_t align(int64_t t) const;    // nearest refresh
    int64_t alignUp(int64_t t) const;  // first refresh not (much) before t
    void follow(double readyMs);

    FrameClock clock_;
    FrameClock before_;  // clock_ without the newest frame
    int64_t issued_[2][kAhead]{};  // slots of the last presents, oldest first: [middle]
    int64_t refresh_ = 16'666'667;
    int64_t anchor_ = 0;
    int64_t extra_ = 0;  // learned from late frames
    int64_t lastSlot_ = 0;
    int64_t lastTime_ = 0;  // clock time of the frame in lastSlot_
    double delayMs_ = 0;
    int64_t delayPeriod_ = 0;  // the period the delay was last set for
    std::deque<double> ready_;  // newest ready times, ms after the frame's clock time
};

// Says when too many middle frames are late: over half of them across 10 seconds. Only time in
// which they were wanted and the delay had settled counts.
class LateRule {
public:
    static constexpr int64_t kWindowNs = 10'000'000'000;
    static constexpr int64_t kSettleNs = 3'000'000'000;  // ignored after a start or a switch
    static constexpr int64_t kMaxGapNs = 100'000'000;    // a longer gap counts as this much
    static constexpr size_t kMinSamples = 40;

    void reset() { *this = LateRule(); }
    // Generation starts, or is switched on or off.
    void settle(int64_t nowNs) { settled_ = nowNs + kSettleNs; }
    // One wanted middle frame; the first after reset() counts as a start. True once the rule is
    // broken.
    bool add(int64_t nowNs, bool late);

private:
    struct Entry {
        int64_t time;  // on a clock that runs only while frames are judged
        bool late;
    };
    std::deque<Entry> entries_;
    size_t late_ = 0;
    int64_t settled_ = 0;
    int64_t last_ = 0;    // when the previous entry came
    int64_t judged_ = 0;  // that clock
};

// How long generation rests after LateRule broke, before it is tried again: mostly the phone is
// busy or hot only for a while. Breaking soon after a rest doubles the next one.
class RestRule {
public:
    static constexpr int64_t kFirstNs = 10'000'000'000;
    static constexpr int64_t kMaxNs = 60'000'000'000;
    static constexpr int64_t kHeldNs = 30'000'000'000;  // held longer than this: start short again

    void reset() { *this = RestRule(); }
    void broke(int64_t nowNs);
    bool resting(int64_t nowNs) const { return nowNs < until_; }
    int64_t until() const { return until_; }    // end of the newest rest
    int64_t length() const { return length_; }  // of the newest rest

private:
    int64_t until_ = 0;
    int64_t length_ = 0;  // 0 before the first rest
};
