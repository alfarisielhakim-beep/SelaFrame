#pragma once

#include <cstddef>
#include <cstdint>

#include "geometry.h"

// Decides whether our own overlay shows up in the recording. The overlay draws a square in its
// top-left corner that alternates magenta and green; a game cannot be expected to do both there.

constexpr int kMarkerSize = 64;
constexpr int64_t kMarkerDurationNs = 1'000'000'000;
// Late captured frames still carry the marker for a moment after it stops being drawn.
constexpr int64_t kMarkerEvaluateNs = 1'300'000'000;
constexpr int64_t kMarkerPhaseNs = 100'000'000;

enum class MarkerColor { Magenta, Green, Other };

bool markerIsMagenta(int64_t sinceStartNs);

// Magenta or Green only when at least 90% of the RGBA8 pixels are that colour.
MarkerColor classify(const uint8_t* rgba, size_t pixels);

// Where the centre of the overlay's square lands in a captured frame that holds the whole screen.
Rect markerSampleRect(int overlayW, int overlayH, int captureW, int captureH);

class MarkerDetector {
public:
    void add(MarkerColor color);
    void reset() { *this = MarkerDetector(); }
    bool overlayCaptured() const { return magenta_ >= 2 && green_ >= 2; }
    int samples() const { return samples_; }

private:
    int magenta_ = 0;
    int green_ = 0;
    int samples_ = 0;
};
