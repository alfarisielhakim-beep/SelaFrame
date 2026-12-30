#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "pacer.h"

// Locks the output at a fixed rate, however unevenly the game runs. The slot at S shows the game as
// it was at S - D, made from the two captured frames around that time.
//
// Per captured frame: frame(), plan(), then dropFrame() for a repeat, or ready() once the pictures
// can be presented. A slot that was handed out is never moved, and slots only increase.

constexpr double kMaxLockDelayMs = 160.0;
constexpr int kMaxLockGenerated = 6;  // for one captured frame; FrameGen::kMaxGenerated

class LockPacer {
public:
    // The picture for one slot. phase: where between the two newest frames. 0 is the one before
    // the newest, 1 the newest, and anything between has to be generated.
    struct Item {
        int64_t slot = 0;
        float phase = 1;
        bool generated() const { return phase > 0 && phase < 1; }
    };
    struct Plan {
        std::vector<Item> items;  // in slot order
        int lateGenerated = 0;    // slots that needed a generated picture and cannot be met any more
    };

    void setTarget(int fps) { fps_ = fps; }  // pictures a second
    void setRefresh(int64_t ns);
    int64_t refresh() const { return refresh_; }
    int64_t step() const;  // from one slot to the next: whole refreshes, nearest to the target
    // How many pictures may wait for the display at once; the delay does not reach further ahead.
    void setQueue(int pictures) { queue_ = pictures; }
    // A time at which the display did refresh, to keep the grid on.
    void anchor(int64_t vsyncNs) { anchor_ = vsyncNs; }
    // What display timing reported for a picture planned for slot. Late ones widen the margin.
    void presented(int64_t slot, int64_t actualNs);
    // Forgets the frames and the grid after a pause; keeps the delay.
    void reset();
    // Every picture handed out is gone and the screen is empty: the next one gets the first slot.
    void restart() { state_.next = state_.last = 0; }

    void frame(int64_t timestampNs);  // a new captured frame
    void dropFrame() { state_ = before_; }  // it repeats the one before: as if it never came
    // The newest frame follows the one before closely enough to make pictures between them.
    bool paired() const { return state_.paired; }
    // The open slots that can be filled now. soonestNs: the first time a slot can still be met.
    // Without generate only the newest frame is shown.
    Plan plan(int64_t soonestNs, bool generate);
    // The plan spans a scene cut: only its last slot remains, with the newest frame.
    void cut(Plan& plan);
    // The plan's pictures can be presented from nowNs on: what the delay follows.
    void ready(int64_t nowNs);
    // The next slot that can be met, for showing the newest frame when no other frame comes.
    int64_t flush(int64_t nowNs);

    // A new picture was presented for slot. Returns how many slots passed without one since the
    // picture before; 0 after a pause of more than a second.
    int issued(int64_t slot);

    // Least time between presenting and the slot.
    int64_t minLead() const { return refresh_ + 1'000'000 + extra_; }
    bool due(int64_t slot, int64_t nowNs) const { return slot - nowNs >= minLead(); }
    int64_t desiredTime(int64_t slot) const { return slot - refresh_ / 2; }

    double delayMs() const { return delayMs_; }
    int64_t period() const { return state_.clock.period(); }

private:
    struct State {  // everything a repeated frame must leave as it was
        FrameClock clock;
        int64_t raw = 0;       // capture time of the newest frame, 0: none
        int64_t time = 0;      // its smoothed time
        int64_t previous = 0;  // and that of the one before it
        bool paired = false;
        int64_t next = 0;   // the first slot neither handed out nor passed over, 0: no grid
        int64_t last = 0;   // the newest slot handed out, 0: the screen is empty
        int64_t shown = 0;  // the game time of the newest picture handed out
    };

    int64_t align(int64_t t) const;     // nearest refresh
    int64_t alignUp(int64_t t) const;   // first refresh not (much) before t
    int64_t gridFrom(int64_t t) const;  // first slot of the grid from t on
    void follow();

    State state_;
    State before_;  // state_ without the newest frame
    int fps_ = 60;
    int queue_ = 0;  // 0: no limit
    int64_t refresh_ = 16'666'667;
    int64_t anchor_ = 0;
    int64_t extra_ = 0;  // learned from late pictures
    int64_t issued_ = 0;
    double delayMs_ = 0;
    double goalMs_ = 0;        // the delay that puts slots on captured frames, 0: none sought
    std::deque<double> need_;  // newest delays that would have been just enough, less the lead
};
