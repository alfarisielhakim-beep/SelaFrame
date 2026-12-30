// Host test: g++ -std=c++20 -static -o pacer_test pacer_test.cpp ../engine/pacer.cpp ../engine/frame_stats.cpp ../report.cpp ../stats.cpp
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "../engine/frame_stats.h"
#include "../engine/pacer.h"

namespace {

constexpr int64_t kMs = 1'000'000;
constexpr int64_t kSecond = 1000 * kMs;
constexpr int64_t kRefresh = 8'333'333;
constexpr int64_t kPeriod = 4 * kRefresh;  // 30 fps on a 120 Hz panel

// Feeds a Pacer and checks on every frame what must always hold.
struct Run {
    Pacer pacer;
    int64_t lastReal = 0;
    int lateMiddles = 0;
    int middles = 0;
    bool possible = false;
    Pacer::Plan plan;

    Run() { pacer.setRefresh(kRefresh); }

    // A frame captured at capture that is ready readyNs later.
    void frame(int64_t capture, int64_t readyNs, int64_t assumedNs = 0, bool wantMiddle = true) {
        possible = pacer.frame(capture);
        const int64_t now = capture + readyNs;
        plan = pacer.ready(now, possible && wantMiddle, assumedNs);
        assert(plan.real - now >= pacer.minLead() - kRefresh / 4);
        assert(lastReal == 0 || plan.real > lastReal);  // present times strictly increase
        if (plan.middle != 0) {
            assert(plan.middle < plan.real);  // never after its real frame
            assert(lastReal == 0 || plan.middle > lastReal);
            assert(pacer.middleDue(plan.middle, now));
            assert(pacer.desiredTime(plan.middle) < pacer.desiredTime(plan.real));
            ++middles;
        }
        lateMiddles += plan.middleLate;
        assert(pacer.delayMs() >= 0 && pacer.delayMs() <= kMaxDelayMs);
        lastReal = plan.real;
    }
};

constexpr int64_t kStart = 5 * kSecond;

void steadyTest() {
    Run run;
    int64_t previous = 0;
    for (int i = 0; i < 300; ++i) {
        run.frame(kStart + i * kPeriod, 20 * kMs);
        if (i > 20) {
            assert(run.possible && run.plan.middle != 0);
            assert(run.plan.real - previous == kPeriod);
            assert(run.plan.real - run.plan.middle == 2 * kRefresh);
        }
        previous = run.plan.real;
    }
    assert(run.lateMiddles == 0);
    // Ready time + half a period + the margin.
    const double expected = 20 + kPeriod / 2e6 + run.pacer.minLead() / 1e6 + 3;
    assert(std::fabs(run.pacer.delayMs() - expected) < 1.0);
    const int64_t capture = kStart + 299 * kPeriod;
    assert(std::llabs(run.plan.real - capture - static_cast<int64_t>(expected * 1e6)) <= kRefresh);
}

// Capture times on a refresh or one later: gaps of 25, 33 and 42 ms, as measured on the phone.
void jitterTest() {
    Run run;
    int uneven = 0;
    int64_t previous = 0;
    unsigned seed = 1;
    for (int i = 0; i < 900; ++i) {
        seed = seed * 1103515245u + 12345u;
        const int64_t jitter = static_cast<int64_t>((seed >> 16) % 2) * kRefresh;
        const int64_t ideal = kStart + i * kPeriod;
        run.frame(ideal + jitter, 20 * kMs - jitter);
        if (i > 60) {
            assert(run.possible);
            uneven += run.plan.real - previous != kPeriod;
            assert(std::llabs(run.pacer.period() - kPeriod) < kMs);
        }
        previous = run.plan.real;
    }
    std::printf("  jitter: %d of 840 uneven steps, %d late middles, D %.1f ms\n", uneven,
                run.lateMiddles, run.pacer.delayMs());
    assert(uneven <= 42);  // under 5%
    assert(run.lateMiddles <= 27);
}

void lateFrameTest() {
    Run run;
    int i = 0;
    for (; i < 100; ++i) run.frame(kStart + i * kPeriod, 20 * kMs);
    const double before = run.pacer.delayMs();
    run.frame(kStart + i * kPeriod, 70 * kMs);  // far past its slot
    assert(run.plan.middle == 0 && run.plan.middleLate);
    assert(run.plan.real >= kStart + i * kPeriod + 70 * kMs);  // the real frame still shows
    assert(run.pacer.delayMs() - before < 2.01);                // one frame moves D little
    int late = 0;
    for (++i; i < 140; ++i) {
        run.frame(kStart + i * kPeriod, 20 * kMs);
        late += run.plan.middleLate;
    }
    assert(late <= 1 && run.plan.middle != 0);
}

void droppedFrameTest() {
    Run run;
    int i = 0;
    for (; i < 50; ++i) run.frame(kStart + i * kPeriod, 20 * kMs);
    ++i;  // one frame is missing
    run.frame(kStart + i * kPeriod, 20 * kMs);
    assert(!run.possible && run.plan.middle == 0 && !run.plan.middleLate);
    ++i;
    run.frame(kStart + i * kPeriod, 20 * kMs);
    assert(run.possible && run.plan.middle != 0);
    assert(std::llabs(run.pacer.period() - kPeriod) < kMs);
}

void rateChangeTest() {
    Run run;
    int64_t t = kStart;
    for (int i = 0; i < 60; ++i) {  // a menu at 120 fps: no middle frames
        run.frame(t, 12 * kMs);
        assert(run.plan.middle == 0);
        t += kRefresh;
    }
    t += kPeriod - kRefresh;  // the game at 30
    int first = -1;
    for (int i = 0; i < 60; ++i) {
        run.frame(t, 20 * kMs);
        if (run.plan.middle != 0 && first < 0) first = i;
        if (i > 20) assert(run.plan.middle != 0 || run.plan.middleLate);
        t += kPeriod;
    }
    assert(first >= 0 && first <= 8);
    assert(std::llabs(run.pacer.period() - kPeriod) < kMs);
    t -= kPeriod;
    for (int i = 0; i < 30; ++i) {  // back to 120
        t += kRefresh;
        run.frame(t, 12 * kMs);
        if (i > 8) assert(run.plan.middle == 0);
    }
    assert(run.pacer.period() < kMinMiddlePeriodNs);
}

// A 60 fps game on a 120 Hz panel: one middle frame on every refresh in between.
void sixtyTest() {
    Run run;
    int64_t previous = 0;
    int blocked = 0;
    for (int i = 0; i < 600; ++i) {
        const int64_t capture = kStart + i * 2 * kRefresh;
        const int64_t ready = (i % 7 == 3 ? 18 : 12) * kMs;
        run.frame(capture, ready);
        if (run.plan.middle != 0) {
            if (run.pacer.issueAt(true) > capture + std::max(ready, 2 * kRefresh)) ++blocked;
            else run.pacer.issued(true, run.plan.middle);
        }
        if (i > 100) {
            assert(run.possible && run.plan.middle != 0);
            assert(run.plan.real - previous == 2 * kRefresh);
            assert(run.plan.real - run.plan.middle == kRefresh);
        }
        previous = run.plan.real;
    }
    assert(blocked == 0);

    // The panel at 60 Hz has no room for more, and that must not count as late.
    Run slow;
    slow.pacer.setRefresh(2 * kRefresh);
    for (int i = 0; i < 100; ++i) {
        slow.possible = slow.pacer.frame(kStart + i * 2 * kRefresh);
        assert(!slow.possible);
    }
}

// The same game with three in ten captures one refresh late, as Mobile Legends has them.
void sixtyJitterTest() {
    Run run;
    int uneven = 0;
    int middles = 0;
    int64_t previous = 0;
    unsigned seed = 1;
    for (int i = 0; i < 2000; ++i) {
        seed = seed * 1103515245u + 12345u;
        const int64_t jitter = (seed >> 16) % 10 < 3 ? kRefresh : 0;
        run.frame(kStart + i * 2 * kRefresh + jitter, 12 * kMs);
        if (i >= 200) {
            middles += run.plan.middle != 0;
            uneven += run.plan.real - previous != 2 * kRefresh;
        }
        previous = run.plan.real;
    }
    std::printf("  60 fps jitter: %d of 1800 with a middle, %d uneven, D %.1f ms\n", middles, uneven,
                run.pacer.delayMs());
    assert(middles >= 1710);  // 95%
    assert(uneven <= 90);
    assert(std::llabs(run.pacer.period() - 2 * kRefresh) < kMs);
}

// What the looser limits for 60 fps must not break at other rates.
void clockTest() {
    // Feeds captures rounded to the refreshes of a panel.
    const auto feed = [](FrameClock& clock, double& t, double fps, double hz, int frames) {
        for (int i = 0; i < frames; ++i) {
            clock.add(std::llround(std::llround(t * hz) * 1e9 / hz));
            t += 1 / fps;
        }
    };
    // 50 ms at 30 fps is a hitch: no frame across it and no old phase after it.
    FrameClock hitch;
    double t = 5;
    feed(hitch, t, 30, 120, 80);
    const auto late = static_cast<int64_t>(std::llround((t - 1.0 / 30 + 0.05) * 1e9));
    assert(!hitch.add(late) && hitch.time() == late);

    const struct { double from, to, hz; } changes[] = {{60, 45, 144}, {45, 60, 90}, {45, 60, 120},
                                                       {50, 30, 120}, {60, 40, 120}, {90, 45, 144}};
    for (const auto& c : changes) {
        FrameClock clock;
        t = 5;
        feed(clock, t, c.from, c.hz, 100);
        feed(clock, t, c.to, c.hz, 20);
        assert(std::fabs(static_cast<double>(clock.period()) * c.to / 1e9 - 1) < 0.08);
    }
}

void pauseTest() {
    Run run;
    int i = 0;
    for (; i < 100; ++i) run.frame(kStart + i * kPeriod, 20 * kMs);
    const double delay = run.pacer.delayMs();
    const int64_t after = kStart + i * kPeriod + kSecond;
    run.frame(after, 20 * kMs);
    assert(!run.possible && run.plan.middle == 0);
    assert(std::fabs(run.pacer.delayMs() - delay) < 2.01);
    assert(std::llabs(run.plan.real - after - static_cast<int64_t>(delay * 1e6)) <= kRefresh);
    run.frame(after + kPeriod, 20 * kMs);
    assert(run.possible && run.plan.middle != 0);

    // The same after the overlay was hidden.
    run.pacer.reset();
    run.lastReal = 0;
    run.frame(after + 10 * kSecond, 20 * kMs);
    assert(!run.possible && std::fabs(run.pacer.delayMs() - delay) < 2.01);
}

void delayTest() {
    Run run;
    int i = 0;
    for (; i < 150; ++i) run.frame(kStart + i * kPeriod, 20 * kMs);
    const double low = run.pacer.delayMs();
    int late = 0;
    for (; i < 180; ++i) {  // one second of 20 ms slower frames
        run.frame(kStart + i * kPeriod, 40 * kMs);
        late += run.plan.middleLate;
    }
    assert(run.pacer.delayMs() > low + 18);
    assert(late <= 20);
    for (; i < 200; ++i) run.frame(kStart + i * kPeriod, 40 * kMs);
    assert(run.plan.middle != 0);

    // Down again, but slowly.
    const double high = run.pacer.delayMs();
    for (int k = 0; k < 90; ++k, ++i) run.frame(kStart + i * kPeriod, 20 * kMs);
    assert(run.pacer.delayMs() > high - 4);
    for (int k = 0; k < 300; ++k, ++i) run.frame(kStart + i * kPeriod, 20 * kMs);
    assert(run.pacer.delayMs() < low + 5);

    for (int k = 0; k < 200; ++k, ++i) run.frame(kStart + i * kPeriod, 300 * kMs);
    assert(run.pacer.delayMs() == kMaxDelayMs);
}

// Without the middle frame the delay must stay as if it had been made.
void assumedTest() {
    Run on;
    Run off;
    for (int i = 0; i < 300; ++i) {
        on.frame(kStart + i * kPeriod, 22 * kMs);
        off.frame(kStart + i * kPeriod, 14 * kMs, 8 * kMs, false);
        assert(off.plan.middle == 0);
    }
    assert(std::fabs(on.pacer.delayMs() - off.pacer.delayMs()) < 0.01);
    assert(on.plan.real == off.plan.real);
}

void lateFeedbackTest() {
    Pacer pacer;
    pacer.setRefresh(kRefresh);
    const int64_t lead = pacer.minLead();
    for (int i = 0; i < 5; ++i) pacer.presented(kSecond, kSecond + kRefresh);
    assert(pacer.minLead() == lead + 5 * kMs);
    for (int i = 0; i < 100; ++i) pacer.presented(kSecond, kSecond + kRefresh);
    assert(pacer.minLead() == lead + 2 * kRefresh);  // bounded
    for (int i = 0; i < 2000; ++i) pacer.presented(kSecond, kSecond);
    assert(pacer.minLead() == lead);
    pacer.setRefresh(0);  // nonsense is ignored
    assert(pacer.refresh() == kRefresh);
}

// A repeated frame must leave no trace: 60 captures a second of a 30 fps game.
void repeatedFrameTest() {
    Run run;
    for (int i = 0; i < 100; ++i) {
        run.frame(kStart + i * kPeriod, 20 * kMs);
        if (i > 2) assert(run.possible && run.plan.middle != 0);
        const int64_t period = run.pacer.period();
        run.pacer.frame(kStart + i * kPeriod + kPeriod / 2);
        run.pacer.dropFrame();
        assert(run.pacer.period() == period);
    }
    assert(run.lateMiddles == 0 && std::llabs(run.pacer.period() - kPeriod) < kMs);
}

// Never more than two middle and two real frames ahead of the display.
void issueTest() {
    Pacer pacer;
    assert(pacer.issueAt(true) == 0 && pacer.issueAt(false) == 0);
    pacer.issued(true, kSecond);
    assert(pacer.issueAt(true) == 0 && pacer.issueAt(false) == 0);
    pacer.issued(true, kSecond + kPeriod);
    assert(pacer.issueAt(true) == kSecond && pacer.issueAt(false) == 0);
    pacer.issued(false, kSecond + 2 * kRefresh);
    pacer.issued(false, kSecond + 6 * kRefresh);
    assert(pacer.issueAt(true) == kSecond && pacer.issueAt(false) == kSecond + 2 * kRefresh);
    pacer.reset();
    assert(pacer.issueAt(true) == 0 && pacer.issueAt(false) == 0);
}

// As in the game with a busy GPU: captures are usually complete after 27 ms, sometimes after 53, so
// the delay is long. A middle frame that is ready must get out before the next capture is taken in.
void longDelayTest() {
    Run run;
    int blocked = 0;
    for (int i = 0; i < 600; ++i) {
        const int64_t capture = kStart + i * kPeriod;
        const int64_t ready = (i % 7 == 3 ? 58 : 32) * kMs;
        run.frame(capture, ready);
        const int64_t next = std::max(capture + kPeriod, capture + ready);
        if (run.plan.middle != 0) {
            if (run.pacer.issueAt(true) > next) ++blocked;
            else run.pacer.issued(true, run.plan.middle);
        }
        if (i > 100) assert(run.pacer.delayMs() > 80);
    }
    assert(blocked == 0);
}

// lateOfTen: how many of every ten frames are late.
bool trips(int lateOfTen, int frames, int64_t step) {
    LateRule rule;
    for (int i = 0; i < frames; ++i) {
        if (rule.add(kStart + i * step, i % 10 < lateOfTen)) {
            assert(i * step >= LateRule::kSettleNs + LateRule::kWindowNs);
            return true;
        }
    }
    return false;
}

void lateRuleTest() {
    assert(!trips(0, 1200, kPeriod));
    assert(!trips(4, 1200, kPeriod));
    assert(trips(6, 1200, kPeriod));
    assert(!trips(10, 389, kPeriod));  // three seconds to settle, then not yet ten more
    assert(trips(10, 400, kPeriod));

    // Late only while the delay settles, after the start and after every switch.
    LateRule settling;
    for (int phase = 0; phase < 6; ++phase) {
        const int64_t from = kStart + phase * 20 * kSecond;
        settling.settle(from);
        for (int i = 0; i < 300; ++i) assert(!settling.add(from + i * kPeriod, i < 85));
        settling.settle(from + 10 * kSecond);  // off for ten seconds
    }

    // Always late, ten seconds on and ten off: seven of each on phase count, so the rule breaks
    // in the second one.
    LateRule turns;
    int64_t tripped = 0;
    for (int phase = 0; phase < 3 && tripped == 0; ++phase) {
        const int64_t from = kStart + phase * 20 * kSecond;
        turns.settle(from);
        for (int i = 0; i < 300 && tripped == 0; ++i) {
            if (turns.add(from + i * kPeriod, true)) tripped = from + i * kPeriod;
        }
    }
    assert(tripped > kStart + 25 * kSecond && tripped < kStart + 27 * kSecond);

    // Good for a minute, then bad: breaks once over half of the last ten seconds were late.
    LateRule later;
    int i = 0;
    for (; i < 1800; ++i) assert(!later.add(kStart + i * kPeriod, false));
    int bad = 0;
    while (!later.add(kStart + i * kPeriod, true)) {
        ++i;
        assert(++bad < 160);
    }
    assert(bad > 140);
    later.reset();  // starts over
    for (int k = 0; k < 389; ++k) assert(!later.add(kStart + (i + k) * kPeriod, true));
}

void restRuleTest() {
    RestRule rule;
    assert(!rule.resting(kStart));
    int64_t now = kStart;
    rule.broke(now);
    assert(rule.length() == 10 * kSecond && rule.until() == now + 10 * kSecond);
    assert(rule.resting(now) && rule.resting(now + 10 * kSecond - 1));
    assert(!rule.resting(now + 10 * kSecond));

    // Breaking again soon after each rest: twice as long every time, up to a minute.
    for (const int seconds : {20, 40, 60, 60}) {
        now = rule.until() + 15 * kSecond;
        rule.broke(now);
        assert(rule.length() == seconds * kSecond && rule.until() == now + seconds * kSecond);
    }
    rule.broke(rule.until() + 30 * kSecond);  // the last moment that still counts as soon
    assert(rule.length() == 60 * kSecond);

    // It held: short again.
    rule.broke(rule.until() + 30 * kSecond + 1);
    assert(rule.length() == 10 * kSecond);

    rule.reset();
    assert(!rule.resting(kStart) && !rule.resting(now));
    rule.broke(now);
    assert(rule.length() == 10 * kSecond);
}

void stageTest() {
    FrameStats stats;
    stats.start(kStart, true);
    const int64_t on = kStart + kSecond;
    const int64_t off = kStart + 11 * kSecond;
    for (int i = 1; i <= 100; ++i) stats.stage(Stage::Engine, on, on, on + i * kMs);
    stats.stage(Stage::Engine, off, off, off + 3 * kMs);
    stats.stage(Stage::Queue, on, on, on - kMs);  // nonsense
    stats.stage(Stage::Queue, on, on, on + 5 * kSecond);
    FrameGenReport r;
    stats.fill(r);
    const auto engine = static_cast<size_t>(Stage::Engine);
    assert(std::fabs(r.on.stages[engine].medianMs - 50.5) < 1e-6);
    assert(std::fabs(r.on.stages[engine].p95Ms - 95.05) < 1e-6);
    assert(r.off.stages[engine].medianMs == 3 && r.off.stages[engine].p95Ms == 3);
    assert(std::isnan(r.on.stages[static_cast<size_t>(Stage::Queue)].medianMs));
    assert(stats.takeStages().find(" engine=50.0/95.0 ") != std::string::npos);
    stats.stage(Stage::Engine, on, on, on + 7 * kMs);  // only what is new since then
    assert(stats.takeStages().find(" engine=7.0/7.0 ") != std::string::npos);
    stats.fill(r);  // the totals keep everything
    assert(r.total.stages[engine].p95Ms > 80);

    std::string at;
    int64_t last = 0;
    for (int64_t t = kStart; t <= kStart + 45 * kSecond; t += 100 * kMs) {
        if (!progressDue(kStart, last, t)) continue;
        last = t;
        at += std::to_string((t - kStart) / kSecond) + " ";
    }
    assert(at == "2 4 6 8 10 20 30 40 ");
}

void phaseTest() {
    FrameStats plain;
    plain.start(kStart, false);
    assert(plain.on(kStart) && plain.on(kStart + 35 * kSecond));
    assert(plain.nextSwitch(kStart) == 0);

    FrameStats stats;
    assert(!stats.started());
    stats.start(kStart, true);
    assert(stats.started());
    assert(stats.on(kStart) && stats.on(kStart + 10 * kSecond - 1));
    assert(!stats.on(kStart + 10 * kSecond) && stats.on(kStart + 20 * kSecond));
    assert(stats.on(kStart - kSecond));
    assert(stats.nextSwitch(kStart) == kStart + 10 * kSecond);
    assert(stats.nextSwitch(kStart + 10 * kSecond) == kStart + 20 * kSecond);

    // 30 fps captures for 20 s, with one long gap early in each phase and one in the steady part.
    int64_t t = kStart;
    int longOn = 0;
    int longOff = 0;
    while (t < kStart + 20 * kSecond) {
        stats.captured(t);
        int64_t step = kPeriod;
        const int64_t into = t - kStart;
        const auto crosses = [&](int64_t at) { return into <= at && into + kPeriod > at; };
        // In the on phase: two real long gaps. In the off phase: one inside the first second
        // after the switch, which is left out, and one later.
        if (crosses(3 * kSecond) || crosses(5 * kSecond)) {
            step = 2 * kPeriod;
            ++longOn;
        }
        if (crosses(10 * kSecond + 500 * kMs) || crosses(15 * kSecond)) {
            step = 2 * kPeriod;
            ++longOff;
        }
        t += step;
    }
    assert(longOn == 2 && longOff == 2);
    stats.captured(t + 30 * kSecond);  // a pause is not an interval
    FrameGenReport r;
    stats.fill(r);
    assert(std::fabs(r.total.captureIntervalMedianMs - kPeriod / 1e6) < 1e-6);
    assert(std::fabs(r.total.captureGapShare - 4 / (20.0 * kSecond / kPeriod)) < 0.0002);
    const double onIntervals = 10.0 * kSecond / kPeriod;
    const double offIntervals = 9.0 * kSecond / kPeriod;
    assert(std::fabs(r.on.captureGapShare - 2 / onIntervals) < 0.0002);
    assert(std::fabs(r.off.captureGapShare - 1 / offIntervals) < 0.0002);

    stats.real(kStart + kSecond);
    stats.middle(kStart + kSecond);
    stats.real(kStart + 11 * kSecond);
    stats.skipped(Skip::Late, kStart + 2 * kSecond);
    stats.skipped(Skip::SceneCut, kStart + 2 * kSecond);
    stats.skipped(Skip::Duplicate, kStart + 12 * kSecond);
    stats.skipped(Skip::Rate, kStart + 2 * kSecond);
    // Display: steady 60 per second in the first phase, 30 in the second.
    for (int64_t at = kStart + 100 * kMs; at < kStart + 10 * kSecond; at += 2 * kRefresh) {
        stats.shown(at % 2 == 0, at - 50 * kMs, at);
    }
    for (int64_t at = kStart + 10 * kSecond; at < kStart + 20 * kSecond; at += kPeriod) {
        stats.shown(true, at - 60 * kMs, at);
    }
    stats.fill(r);
    assert(r.total.real == 2 && r.total.middle == 1 && r.on.real == 1 && r.off.real == 1);
    assert(r.on.middle == 1 && r.off.middle == 0 && stats.counts().middle == 1);
    assert(r.on.skippedLate == 1 && r.on.skippedSceneCut == 1 && r.on.skippedRate == 1);
    assert(r.off.skippedDuplicate == 1 && r.total.skippedDuplicate == 1);
    assert(std::fabs(r.on.displayIntervalMedianMs - 2 * kRefresh / 1e6) < 1e-6);
    assert(std::fabs(r.off.displayIntervalMedianMs - kPeriod / 1e6) < 1e-6);
    assert(std::fabs(r.off.displayIntervalP95Ms - kPeriod / 1e6) < 1e-6);
    assert(r.on.latencyMedianMs == 50 && r.off.latencyMedianMs == 60);
}

}  // namespace

int main() {
    steadyTest();
    jitterTest();
    lateFrameTest();
    droppedFrameTest();
    rateChangeTest();
    sixtyTest();
    sixtyJitterTest();
    clockTest();
    pauseTest();
    delayTest();
    assumedTest();
    lateFeedbackTest();
    repeatedFrameTest();
    issueTest();
    longDelayTest();
    lateRuleTest();
    restRuleTest();
    stageTest();
    phaseTest();
    std::puts("pacer_test: ok");
}
