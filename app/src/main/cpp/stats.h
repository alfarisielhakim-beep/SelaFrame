#pragma once

#include <vector>

// Linearly interpolated percentile, p in [0, 100]. Returns NaN for an empty input.
double percentile(std::vector<double> v, double p);
