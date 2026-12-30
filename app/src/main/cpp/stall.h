#pragma once

#include <cstdint>

// An overlay that has shown nothing this long draws the frames of the reader before the current one.
constexpr int64_t kBlankNs = 300'000'000;
// And this long without a picture of the current reader is a stall.
constexpr int64_t kStallNs = 1'000'000'000;

// Watches a new overlay until it has shown a picture of the current reader. Times are on the
// monotonic clock. Not thread safe.
class StallWatch {
public:
    enum class Result {
        None,
        Quiet,    // nothing shown and no frames either: a still game, worth a log line only
        Stalled,  // the overlay has to be restarted
    };

    void overlayUp(int64_t now) {
        up_ = true;
        upAt_ = now;
        announcedAt_ = 0;
        watching_ = true;
        shown_ = fed_ = quiet_ = false;
    }
    // Another reader took over. Android always draws into a new one, even for a still game.
    void readerChanged() {
        if (!up_) return;
        announcedAt_ = 0;
        watching_ = true;
        fed_ = quiet_ = false;
    }
    void overlayDown() { up_ = watching_ = false; }
    // A frame of the current reader was taken.
    void taken() { fed_ = true; }
    // Something was presented. It counts once a frame of the current reader was taken: until then
    // the picture is an old one.
    void presented() {
        shown_ = true;
        if (fed_) watching_ = unresolved_ = false;
    }
    bool watching() const { return watching_; }
    bool blank(int64_t now) const { return up_ && !shown_ && now - upAt_ >= kBlankNs; }
    // When check() has something to do without a new frame, 0: never.
    int64_t due() const {
        if (!watching_) return 0;
        if (announcedAt_ != 0) return announcedAt_ + kStallNs;
        return shown_ || quiet_ ? 0 : upAt_ + kStallNs;
    }
    // announced: a reader has announced a frame since the overlay went up. The time counts from
    // the first one seen, so that a game that was still has a moment to get its frame shown.
    Result check(int64_t now, bool announced) {
        if (!watching_) return Result::None;
        if (announced && announcedAt_ == 0) announcedAt_ = now;
        if (due() == 0 || now < due()) return Result::None;
        // After a stall, a black overlay is a failed restart even if no frame arrives any more.
        if (announcedAt_ == 0 && !unresolved_) {
            quiet_ = true;
            return Result::Quiet;
        }
        watching_ = false;
        unresolved_ = true;
        return Result::Stalled;
    }

private:
    bool up_ = false;
    bool watching_ = false;
    bool shown_ = false;
    bool fed_ = false;
    bool quiet_ = false;
    bool unresolved_ = false;  // stalled, and no picture of the current reader since
    int64_t upAt_ = 0;
    int64_t announcedAt_ = 0;
};
