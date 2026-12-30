#include "geometry.h"

#include <algorithm>

Rect fitRect(int srcW, int srcH, int dstW, int dstH) {
    if (srcW <= 0 || srcH <= 0) return {0, 0, dstW, dstH};
    int w = dstW;
    int h = static_cast<int>(static_cast<int64_t>(dstW) * srcH / srcW);
    if (h > dstH) {
        h = dstH;
        w = static_cast<int>(static_cast<int64_t>(dstH) * srcW / srcH);
    }
    w = std::max(w, 1);
    h = std::max(h, 1);
    return {(dstW - w) / 2, (dstH - h) / 2, w, h};
}

Rect toFramebuffer(Rect r, Rotation rotation, int logicalW, int logicalH) {
    switch (rotation) {
        case Rotation::R90: return {logicalH - (r.y + r.h), r.x, r.h, r.w};
        case Rotation::R180: return {logicalW - (r.x + r.w), logicalH - (r.y + r.h), r.w, r.h};
        case Rotation::R270: return {r.y, logicalW - (r.x + r.w), r.h, r.w};
        case Rotation::R0: break;
    }
    return r;
}

std::array<float, 4> clipMatrix(Rotation rotation) {
    switch (rotation) {
        case Rotation::R90: return {0, 1, -1, 0};
        case Rotation::R180: return {-1, 0, 0, -1};
        case Rotation::R270: return {0, -1, 1, 0};
        case Rotation::R0: break;
    }
    return {1, 0, 0, 1};
}
