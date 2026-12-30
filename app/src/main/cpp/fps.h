#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "geometry.h"

// Frames per second over the last second, from the times of the frames.
class FpsMeter {
public:
    void add(int64_t t) {
        if (!times_.empty() && t <= times_.back()) return;
        times_.push_back(t);
        while (times_.back() - times_.front() > kWindowNs) times_.pop_front();
    }
    // Takes back the newest frame, if it is the one from time t (it turned out to be a repeat).
    void remove(int64_t t) {
        if (!times_.empty() && times_.back() == t) times_.pop_back();
    }
    void reset() { times_.clear(); }

    int rate(int64_t now) const {
        if (times_.size() < 2 || now - times_.back() > kWindowNs) return 0;
        const double span = static_cast<double>(times_.back() - times_.front());
        return static_cast<int>(static_cast<double>(times_.size() - 1) * 1e9 / span + 0.5);
    }

private:
    static constexpr int64_t kWindowNs = 1'000'000'000;
    std::deque<int64_t> times_;
};

// Seven-segment digits and '/', as rectangles, so that drawing them needs no font or texture.
constexpr int digitWidth(int height) { return height * 11 / 20; }
constexpr int digitAdvance(int height) { return height * 15 / 20; }

inline int textWidth(const std::string& text, int height) {
    if (text.empty()) return 0;
    return static_cast<int>(text.size() - 1) * digitAdvance(height) + digitWidth(height);
}

inline std::vector<Rect> textRects(const std::string& text, int x, int y, int height) {
    // Bits: top, upper left, upper right, middle, lower left, lower right, bottom.
    constexpr uint8_t kSegments[10] = {0b1110111, 0b0100100, 0b1011101, 0b1101101, 0b0101110,
                                       0b1101011, 0b1111011, 0b0100101, 0b1111111, 0b1101111};
    const int w = digitWidth(height);
    const int t = std::max(1, height / 7);
    const int half = (height + t) / 2;  // the upper half including the middle bar
    std::vector<Rect> rects;
    for (const char c : text) {
        if (c >= '0' && c <= '9') {
            const Rect segments[7] = {
                {x, y, w, t},
                {x, y, t, half},
                {x + w - t, y, t, half},
                {x, y + half - t, w, t},
                {x, y + half - t, t, height - half + t},
                {x + w - t, y + half - t, t, height - half + t},
                {x, y + height - t, w, t},
            };
            for (int i = 0; i < 7; ++i) {
                if (kSegments[c - '0'] & (1 << i)) rects.push_back(segments[i]);
            }
        } else if (c == '/') {
            constexpr int kSteps = 5;
            for (int i = 0; i < kSteps; ++i) {
                const int top = y + height * i / kSteps;
                const int bottom = y + height * (i + 1) / kSteps;
                rects.push_back({x + (w - t) * (kSteps - 1 - i) / (kSteps - 1), top, t, bottom - top});
            }
        }
        x += digitAdvance(height);
    }
    return rects;
}
