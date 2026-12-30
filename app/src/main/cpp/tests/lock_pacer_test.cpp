// Host test: g++ -std=c++20 -static -o lock_pacer_test lock_pacer_test.cpp ../engine/lock_pacer.cpp ../engine/pacer.cpp ../stats.cpp
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "../engine/lock_pacer.h"

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kSecond = 1000 * kMs;
constexpr int64_t kRefresh = 8'333'333;  // 120 Hz
constexpr int64_t kStep = 2 * kRefresh;  // locked to 60
constexpr int64_t kEngine = 8 * kMs;
constexpr int64_t kStart = 5 * kSecond;
constexpr int64_t kWarm = 3 * kSecond;  // the delay has settled and been aligned

struct Picture {
    int64_t capture;  // of the newest frame when it was made
    int64_t slot;
    float phase;
    double content;  // the game time it shows, from the true capture times
};

// Feeds a LockPacer as the render thread does and checks what must always hold.
struct Run {
    LockPacer lock;
    int64_t previous = 0;  // capture time of the frame before
    int64_t latest = 0;
    int64_t done = 0;  // when the engine finished the last one
    int64_t lastSlot = 0;
    std::vector<Picture> shown;
    int late = 0;          // slots missed, before or after the engine
    int held = 0;          // slots passed without a picture, once warm
    LockPacer::Plan plan;  // the last one
    bool even = false;      // captures without jitter, so that their times are the smoothed ones

    explicit Run(int fps = 60) {
        lock.setTarget(fps);
        lock.setRefresh(kRefresh);
    }

    void present(int64_t slot, float phase, int64_t capture, double content, int64_t now) {
        assert(slot > lastSlot);  // slots strictly increase
        assert(lock.due(slot, now));
        const int passed = lock.issued(slot);
        if (capture - kStart >= kWarm) held += passed;
        lastSlot = slot;
        shown.push_back({capture, slot, phase, content});
    }

    // A frame captured at capture that is through the engine readyNs later.
    void frame(int64_t capture, int64_t readyNs = 27 * kMs, bool generate = true,
               bool cut = false) {
        const int64_t end = std::max(capture + readyNs, done + kEngine);
        const int64_t start = end - kEngine;
        lock.frame(capture);
        const double delay = lock.delayMs();
        plan = lock.plan(start + lock.minLead() + kEngine / 2, generate);
        done = end;
        previous = latest;
        latest = capture;
        if (cut) lock.cut(plan);
        lock.ready(end);
        late += plan.lateGenerated;
        assert(lock.delayMs() >= 0 && lock.delayMs() <= kMaxLockDelayMs);
        int made = 0;
        int64_t last = lastSlot;
        for (const LockPacer::Item& item : plan.items) {
            assert(item.slot > last);
            last = item.slot;
            assert(item.phase >= 0 && item.phase <= 1);
            made += item.generated();
            const double content = previous + item.phase * static_cast<double>(capture - previous);
            if (!lock.due(item.slot, end)) {
                late += item.generated();
                continue;
            }
            // Away from the frames themselves the phase is that of the slot's time.
            if (even && item.generated() && item.phase > 0.09f) {
                const double wanted = (item.slot - delay * 1e6 - previous) / (capture - previous);
                assert(std::fabs(item.phase - wanted) < 0.12);
            }
            present(item.slot, item.phase, capture, content, end);
        }
        assert(made <= kMaxLockGenerated);
    }

    int64_t step() const { return lock.step(); }

    // Of the pictures made once warm: the share of slots filled, and of pictures that are frames.
    size_t firstWarm() const {
        size_t i = 0;
        while (i < shown.size() && shown[i].capture - kStart < kWarm) ++i;
        return i;
    }
    double filled() const {
        const double n = static_cast<double>(shown.size() - firstWarm());
        return n / (n + held);
    }
    double real() const {
        size_t n = 0;
        for (size_t i = firstWarm(); i < shown.size(); ++i) {
            n += shown[i].phase == 0 || shown[i].phase == 1;
        }
        return static_cast<double>(n) / static_cast<double>(shown.size() - firstWarm());
    }
};

// Every slot filled, evenly, and each picture a step of game time after the one before.
void steadyTest(int fps) {
    Run run;
    run.even = true;
    const int64_t period = kSecond / fps;
    for (int i = 0; i < 10 * fps; ++i) run.frame(kStart + i * period);
    double worst = 0;
    for (size_t i = run.firstWarm() + 1; i < run.shown.size(); ++i) {
        assert(run.shown[i].slot - run.shown[i - 1].slot == kStep);
        const double advance = run.shown[i].content - run.shown[i - 1].content;
        worst = std::max(worst, std::fabs(advance - kStep) / 1e6);
    }
    std::printf("  %2d fps: D %5.1f ms, %4.1f%% real, late %d, content step off by %.1f ms at most\n",
                fps, run.lock.delayMs(), 100 * run.real(), run.late, worst);
    assert(run.held == 0 && run.late == 0);
    // Showing the nearer frame instead of one between can be off by half a frame.
    const double snap = (fps >= 60 ? 0.5 : 0.08) * period / 1e6;
    assert(worst <= snap + 1.0);
    if (fps == 30) assert(run.real() > 0.48 && run.real() < 0.52);
    if (fps == 60) assert(run.real() > 0.98);
}

unsigned seed = 1;
unsigned roll(unsigned of) {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) % of;
}

// Capture times on a refresh or one later: gaps of 25, 33 and 42 ms, as measured on the phone.
void jitterTest() {
    Run run;
    for (int i = 0; i < 900; ++i) {
        const int64_t jitter = static_cast<int64_t>(roll(2)) * kRefresh;
        run.frame(kStart + i * 4 * kRefresh + jitter, 27 * kMs - jitter);
    }
    std::printf("  jitter: %.1f%% filled, %.1f%% real, late %d, D %.1f ms\n", 100 * run.filled(),
                100 * run.real(), run.late, run.lock.delayMs());
    assert(run.filled() > 0.99);
}

// A heavy scene: 24 to 30 fps, captures on refreshes, and 15% of the frames ready late.
void unevenTest() {
    Run run;
    double game = 0;  // ns since kStart
    double lowest = 1e9;
    double highest = 0;
    while (game < 60.0 * kSecond) {
        const double fps = 27 + 3 * std::sin(game / kSecond * 0.7);
        game += 1e9 / fps;
        const int64_t capture = kStart + (static_cast<int64_t>(game) + kRefresh - 1) / kRefresh * kRefresh;
        run.frame(capture, (roll(100) < 15 ? 55 : 27) * kMs);
        if (game > kWarm) {
            lowest = std::min(lowest, run.lock.delayMs());
            highest = std::max(highest, run.lock.delayMs());
        }
    }
    std::printf("  24-30 fps, 15%% late: %.2f%% filled, %d slots missed, D %.1f ms (%.1f..%.1f)\n",
                100 * run.filled(), run.late, run.lock.delayMs(), lowest, highest);
    assert(run.filled() >= 0.97);
}

void hitchTest() {
    Run run;
    int i = 0;
    for (; i < 150; ++i) run.frame(kStart + i * 4 * kRefresh);
    const double delay = run.lock.delayMs();
    const int64_t after = kStart + 149 * 4 * kRefresh + 90 * kMs;
    run.frame(after);
    assert(!run.plan.items.empty());
    assert(run.plan.items.size() > 1);  // up to 100 ms is interpolated
    for (i = 1; i < 30; ++i) run.frame(after + i * 4 * kRefresh);
    const int held = run.held;
    const int late = run.late;
    for (; i < 150; ++i) run.frame(after + i * 4 * kRefresh);
    std::printf("  90 ms hitch: %d slots held, %d late, D %.1f -> %.1f ms\n", held, late, delay,
                run.lock.delayMs());
    assert(run.held == held && run.late == late);  // a second later all is as before
    assert(held <= 4 && std::fabs(run.lock.delayMs() - delay) < 17);
}

void pauseTest() {
    Run run;
    int i = 0;
    for (; i < 150; ++i) run.frame(kStart + i * 4 * kRefresh);
    const double delay = run.lock.delayMs();
    const int64_t after = kStart + 149 * 4 * kRefresh + 500 * kMs;
    run.frame(after);
    assert(run.plan.items.size() == 1 && run.plan.items[0].phase == 1);
    assert(std::fabs(run.lock.delayMs() - delay) < 1);
    const int held = run.held;  // the pause itself: its gap was under a second
    assert(held > 20 && held < 32);
    for (i = 1; i < 60; ++i) run.frame(after + i * 4 * kRefresh);
    assert(run.held - held <= 4);
    const size_t end = run.shown.size();
    assert(run.shown[end - 1].slot - run.shown[end - 20].slot == 19 * kStep);

    // A pause of over a second is not counted.
    Run longer;
    for (i = 0; i < 150; ++i) longer.frame(kStart + i * 4 * kRefresh);
    longer.frame(kStart + 150 * 4 * kRefresh + 3 * kSecond);
    assert(longer.held == 0);

    // A still game: the newest frame goes out on the next slot.
    const int64_t now = run.done + 200 * kMs;
    const int64_t slot = run.lock.flush(now);
    assert(slot > run.lastSlot && run.lock.due(slot, now) && slot - now < 3 * kStep);
    assert((slot - run.lastSlot) % kStep == 0);
    run.present(slot, 1, run.latest, static_cast<double>(run.latest), now);
}

// Captures that repeat the one before leave no trace.
void duplicateTest() {
    Run plain;
    Run doubled;
    for (int i = 0; i < 300; ++i) {
        const int64_t capture = kStart + i * 4 * kRefresh;
        plain.frame(capture);
        doubled.frame(capture);
        const int64_t repeat = capture + 2 * kRefresh;
        doubled.lock.frame(repeat);
        doubled.lock.plan(repeat + 30 * kMs, true);
        doubled.lock.dropFrame();
    }
    assert(plain.shown.size() == doubled.shown.size() && plain.lock.delayMs() == doubled.lock.delayMs());
    for (size_t i = 0; i < plain.shown.size(); ++i) {
        assert(plain.shown[i].slot == doubled.shown[i].slot);
        assert(plain.shown[i].phase == doubled.shown[i].phase);
    }
}

void refreshTest() {
    for (const int fps : {60, 40}) {
        Run run(fps);
        assert(run.step() == (fps == 60 ? 2 : 3) * kRefresh);
        int i = 0;
        for (; i < 200; ++i) run.frame(kStart + i * 4 * kRefresh);
        run.lock.setRefresh(2 * kRefresh);  // the panel drops to 60 Hz
        for (; i < 400; ++i) run.frame(kStart + i * 4 * kRefresh);  // order is checked by Run
        const size_t end = run.shown.size();
        for (size_t k = end - 100; k < end; ++k) {
            assert(run.shown[k].slot - run.shown[k - 1].slot == run.step());
        }
        run.lock.setRefresh(0);  // nonsense is ignored
        assert(run.lock.refresh() == 2 * kRefresh);
    }
}

void anchorTest() {
    Run run;
    const int64_t vsync = kStart + 3 * kMs;
    int i = 0;
    for (; i < 100; ++i) run.frame(kStart + i * 4 * kRefresh);
    run.lock.anchor(vsync);
    for (; i < 200; ++i) run.frame(kStart + i * 4 * kRefresh);
    for (size_t k = run.shown.size() - 50; k < run.shown.size(); ++k) {
        assert((run.shown[k].slot - vsync) % kRefresh == 0);
    }
}

void restAndCutTest() {
    Run run;
    int i = 0;
    for (; i < 150; ++i) run.frame(kStart + i * 4 * kRefresh);
    for (; i < 250; ++i) {  // a rest: real frames only, still on the grid, the delay stays
        run.frame(kStart + i * 4 * kRefresh, 24 * kMs, false);
        assert(run.plan.items.size() <= 1);
        for (const auto& item : run.plan.items) assert(item.phase == 1);
    }
    for (size_t k = run.shown.size() - 50; k < run.shown.size(); ++k) {
        const int64_t apart = run.shown[k].slot - run.shown[k - 1].slot;
        assert(apart % kStep == 0 && apart >= kStep && apart <= 3 * kStep);
    }
    for (int k = 0; k < 20; ++k, ++i) run.frame(kStart + i * 4 * kRefresh);
    run.frame(kStart + i * 4 * kRefresh, 27 * kMs, true, true);
    assert(run.plan.items.size() == 1 && run.plan.items[0].phase == 1);
}

void queueTest() {
    Run run;
    run.lock.setQueue(3);
    for (int i = 0; i < 300; ++i) {
        run.frame(kStart + i * 4 * kRefresh);
        assert(run.lock.delayMs() <= 3 * kStep / 1e6 + 1e-6);
        for (const auto& item : run.plan.items) assert(item.slot - run.done <= 3 * kStep + kRefresh);
    }
}

// A rotation loses what was queued: the first picture after it comes at once, not a delay later.
void restartTest() {
    for (const bool resized : {false, true}) {
        Run run;
        int i = 0;
        for (; i < 150; ++i) run.frame(kStart + i * 4 * kRefresh);
        const double delay = run.lock.delayMs();
        run.lock.restart();
        if (resized) run.lock.reset();
        run.lastSlot = 0;
        run.frame(kStart + i++ * 4 * kRefresh);
        assert(run.plan.items.size() == 1 && run.plan.items[0].phase == 1);
        const int64_t wait = run.plan.items[0].slot - run.done;
        assert(wait < run.lock.minLead() + kRefresh);
        run.lock.flush(run.done);  // should it have missed that slot
        for (; i < 300; ++i) run.frame(kStart + i * 4 * kRefresh);
        const size_t end = run.shown.size();
        for (size_t k = end - 100; k < end; ++k) {
            assert(run.shown[k].slot - run.shown[k - 1].slot == kStep);
        }
        assert(std::fabs(run.lock.delayMs() - delay) < 17);
        std::printf("  restart%s: first picture after %.1f ms, D %.1f ms\n",
                    resized ? ", resized" : "", wait / 1e6, delay);
    }
}

void issuedTest() {
    LockPacer lock;
    lock.setRefresh(kRefresh);
    assert(lock.issued(kStart) == 0);
    assert(lock.issued(kStart + kStep) == 0);
    assert(lock.issued(kStart + 4 * kStep) == 2);
    assert(lock.issued(kStart + 4 * kStep + 2 * kSecond) == 0);
    lock.reset();
    assert(lock.issued(kStart + 8 * kSecond) == 0);
}

}  // namespace

int main() {
    for (const int fps : {24, 27, 30, 40, 45, 60}) steadyTest(fps);
    jitterTest();
    unevenTest();
    hitchTest();
    pauseTest();
    duplicateTest();
    refreshTest();
    anchorTest();
    restAndCutTest();
    queueTest();
    restartTest();
    issuedTest();
    std::puts("lock_pacer_test: ok");
}
