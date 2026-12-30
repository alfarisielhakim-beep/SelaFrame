#include "marker.h"

#include <algorithm>
#include <cmath>

bool markerIsMagenta(int64_t sinceStartNs) { return (sinceStartNs / kMarkerPhaseNs) % 2 == 0; }

MarkerColor classify(const uint8_t* rgba, size_t pixels) {
    size_t magenta = 0;
    size_t green = 0;
    for (size_t i = 0; i < pixels; ++i) {
        const uint8_t r = rgba[i * 4];
        const uint8_t g = rgba[i * 4 + 1];
        const uint8_t b = rgba[i * 4 + 2];
        if (r > 180 && g < 90 && b > 180) ++magenta;
        if (r < 90 && g > 180 && b < 90) ++green;
    }
    if (pixels > 0 && magenta * 10 >= pixels * 9) return MarkerColor::Magenta;
    if (pixels > 0 && green * 10 >= pixels * 9) return MarkerColor::Green;
    return MarkerColor::Other;
}

Rect markerSampleRect(int overlayW, int overlayH, int captureW, int captureH) {
    // The screen is scaled into the capture with its aspect ratio kept (black bars around it).
    const Rect fit = fitRect(overlayW, overlayH, captureW, captureH);
    const double scale = overlayW > 0 ? static_cast<double>(fit.w) / overlayW : 1.0;
    // Only the middle half, so that filtering at the edges does not matter.
    const double lo = kMarkerSize * 0.25 * scale;
    const double hi = kMarkerSize * 0.75 * scale;
    const int x = std::clamp(fit.x + static_cast<int>(std::ceil(lo)), 0, std::max(captureW - 1, 0));
    const int y = std::clamp(fit.y + static_cast<int>(std::ceil(lo)), 0, std::max(captureH - 1, 0));
    const int right = fit.x + static_cast<int>(std::floor(hi));
    const int bottom = fit.y + static_cast<int>(std::floor(hi));
    return {x, y, std::clamp(right - x, 1, std::max(captureW - x, 1)),
            std::clamp(bottom - y, 1, std::max(captureH - y, 1))};
}

void MarkerDetector::add(MarkerColor color) {
    ++samples_;
    if (color == MarkerColor::Magenta) ++magenta_;
    if (color == MarkerColor::Green) ++green_;
}
