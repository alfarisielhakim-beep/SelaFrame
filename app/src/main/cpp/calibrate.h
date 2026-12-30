#pragma once

#include <cstdint>
#include <functional>

// Finds the iteration count of the artificial GPU load. Pure, host-testable.

constexpr int kCalibrationRuns = 9;
constexpr double kCalibrationTolerance = 0.1;

struct Calibration {
    bool ok = false;
    uint32_t iterations = 0;
    double medianMs = 0;  // of the accepted count, else the closest median seen (NaN if none)
    double spreadMs = 0;  // of an accepted count: width of the middle half of its runs
};

// Times one run with the given iteration count. Returning false aborts the search.
using MeasureRun = std::function<bool(uint32_t iterations, double& ms)>;

// Accepts a count whose median over kCalibrationRuns is within the tolerance of targetMs and whose
// middle half of the runs is no wider than the tolerance band.
Calibration findIterations(double targetMs, uint32_t first, uint32_t min, uint32_t max,
                           const MeasureRun& measure);
