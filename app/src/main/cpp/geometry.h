#pragma once

#include <array>
#include <cstdint>

// Pure pixel and pre-rotation math, host-testable.

struct Rect {
    int32_t x, y, w, h;
    bool operator==(const Rect&) const = default;
};

// The rotation the presentation engine applies, which we have to apply first.
enum class Rotation { R0, R90, R180, R270 };

// Largest rectangle of the source aspect ratio, centred in the destination.
Rect fitRect(int srcW, int srcH, int dstW, int dstH);

// Maps a rectangle in the upright (logical) window to the pre-rotated framebuffer.
Rect toFramebuffer(Rect r, Rotation rotation, int logicalW, int logicalH);

// Column-major 2x2 matrix taking upright clip coordinates to pre-rotated ones.
std::array<float, 4> clipMatrix(Rotation rotation);
