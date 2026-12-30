// Host test: g++ -std=c++20 -static -o stats_test stats_test.cpp ../stats.cpp
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>

#include "../stats.h"

int main() {
    assert(percentile({40, 10, 20, 30}, 50) == 25);
    assert(percentile({40, 10, 20, 30}, 0) == 10);
    assert(percentile({40, 10, 20, 30}, 100) == 40);
    assert(percentile({5}, 95) == 5);
    assert(std::isnan(percentile({}, 50)));
    std::puts("stats_test: ok");
}
