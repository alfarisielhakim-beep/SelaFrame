#include "calibrate.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "stats.h"

Calibration findIterations(double targetMs, uint32_t first, uint32_t min, uint32_t max,
                           const MeasureRun& measure) {
    constexpr int kSteps = 20;
    const double band = targetMs * kCalibrationTolerance;
    Calibration result;
    result.medianMs = std::numeric_limits<double>::quiet_NaN();

    uint32_t n = std::clamp(first, min, max);
    uint32_t below = 0;  // largest count known to be too cheap (0: none)
    uint32_t above = 0;  // smallest count known to be too expensive (0: none)
    uint32_t lastN = 0;
    double lastMs = 0;
    for (int step = 0; step < kSteps; ++step) {
        std::vector<double> runs;
        for (int i = 0; i < kCalibrationRuns; ++i) {
            double ms = 0;
            if (!measure(n, ms)) return result;
            runs.push_back(ms);
        }
        const double median = percentile(runs, 50);
        if (std::isnan(result.medianMs) || std::fabs(median - targetMs) < std::fabs(result.medianMs - targetMs)) {
            result.medianMs = median;
            result.iterations = n;
        }
        const bool close = std::fabs(median - targetMs) <= band;
        const double spread = percentile(runs, 75) - percentile(runs, 25);
        if (close && spread <= 2 * band) return {true, n, median, spread};

        if (!close && median < targetMs) below = std::max(below, n);
        if (!close && median > targetMs) above = above == 0 ? n : std::min(above, n);

        // Secant through the last two points (handles a constant cost), else proportional.
        double next = median > 0 ? n * (targetMs / median) : n * 4.0;
        if (lastN != 0 && lastN != n) {
            const double slope = (median - lastMs) / (static_cast<double>(n) - lastN);
            if (slope > 0) next = n + (targetMs - median) / slope;
        }
        next = std::clamp(next, n / 4.0, n * 4.0);
        // Stay strictly inside what is already known.
        if (below != 0 && above != 0 && (next <= below || next >= above)) {
            next = (static_cast<double>(below) + above) / 2;
        }
        lastN = n;
        lastMs = median;
        const auto candidate = static_cast<uint32_t>(
            std::clamp(next, static_cast<double>(min), static_cast<double>(max)));
        // A noisy but close median is measured again; otherwise no movement means unreachable.
        if (candidate == n && !close) break;
        n = candidate;
    }
    result.ok = false;
    return result;
}
