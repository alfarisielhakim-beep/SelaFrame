// Host test: g++ -std=c++20 -static -o calibrate_test calibrate_test.cpp ../calibrate.cpp ../stats.cpp
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>

#include "../calibrate.h"

namespace {

constexpr uint32_t kMin = 64;
constexpr uint32_t kMax = 4'000'000;

template <class Cost>
Calibration run(double target, uint32_t first, Cost cost, int* calls = nullptr) {
    int n = 0;
    const Calibration c = findIterations(target, first, kMin, kMax, [&](uint32_t iterations, double& ms) {
        ms = cost(iterations, n++);
        return true;
    });
    if (calls != nullptr) *calls = n;
    return c;
}

bool within(double ms, double target) { return std::fabs(ms - target) <= target * 0.1; }

}  // namespace

int main() {
    // Linear cost, from far below and far above.
    for (const double target : {4.0, 8.0, 12.0}) {
        for (const uint32_t first : {64u, 4096u, 4'000'000u}) {
            const auto cost = [](uint32_t n, int) { return n / 50'000.0; };
            int calls = 0;
            const Calibration c = run(target, first, cost, &calls);
            assert(c.ok && within(c.medianMs, target) && within(cost(c.iterations, 0), target));
            assert(c.spreadMs == 0);
            assert(calls >= 9 && calls % 9 == 0);  // every candidate is measured nine times
        }
    }

    // Constant offset (dispatch overhead).
    const auto offset = [](uint32_t n, int) { return 2.5 + n / 80'000.0; };
    const Calibration a = run(4.0, 4096, offset);
    assert(a.ok && within(offset(a.iterations, 0), 4.0));

    // Small jitter and a rare outlier do not matter.
    const auto jitter = [](uint32_t n, int i) { return n / 50'000.0 * (i % 9 == 0 ? 3.0 : 1.0 + (i % 3 - 1) * 0.02); };
    const Calibration b = run(8.0, 4096, jitter);
    assert(b.ok && b.spreadMs > 0 && b.spreadMs <= 1.6);

    // Unreachable: cost saturates below the target, or the minimum is already above it.
    const Calibration low = run(8.0, 4096, [](uint32_t n, int) { return std::fmin(n / 50'000.0, 3.0); });
    assert(!low.ok && std::fabs(low.medianMs - 3.0) < 0.001);
    assert(!run(4.0, 4096, [](uint32_t n, int) { return 10.0 + n / 50'000.0; }).ok);

    // A step in the cost that no iteration count can hit.
    assert(!run(8.0, 4096, [](uint32_t n, int) { return n < 100'000 ? 2.0 : 20.0; }).ok);

    // Noisy beyond tolerance: half the runs are far off, even where the median is right.
    assert(!run(8.0, 400'000, [](uint32_t n, int i) { return n / 50'000.0 * (i % 2 ? 1.5 : 0.5); }).ok);
    assert(!run(8.0, 400'000, [](uint32_t n, int i) {
                const double f[9] = {0.5, 0.6, 0.7, 1.0, 1.0, 1.0, 1.3, 1.4, 1.5};
                return n / 50'000.0 * f[i % 9];
            }).ok);

    // The caller can abort (time limit, cancel, device error).
    int calls = 0;
    const Calibration stopped = findIterations(8.0, 4096, kMin, kMax, [&](uint32_t, double& ms) {
        ms = 1;
        return ++calls < 3;
    });
    assert(!stopped.ok && calls == 3 && std::isnan(stopped.medianMs));

    std::puts("calibrate_test: ok");
}
