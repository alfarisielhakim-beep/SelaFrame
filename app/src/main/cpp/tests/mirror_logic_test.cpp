// Host test: g++ -std=c++20 -static -o mirror_logic_test mirror_logic_test.cpp ../geometry.cpp ../marker.cpp ../report.cpp ../stats.cpp
#undef NDEBUG
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "../fps.h"
#include "../geometry.h"
#include "../marker.h"
#include "../report.h"
#include "../stall.h"

namespace {

std::vector<uint8_t> solid(uint8_t r, uint8_t g, uint8_t b, int pixels = 100) {
    std::vector<uint8_t> v;
    for (int i = 0; i < pixels; ++i) v.insert(v.end(), {r, g, b, 255});
    return v;
}

MarkerColor classifyVec(const std::vector<uint8_t>& v) { return classify(v.data(), v.size() / 4); }

void markerTests() {
    assert(classifyVec(solid(255, 0, 255)) == MarkerColor::Magenta);
    assert(classifyVec(solid(0, 255, 0)) == MarkerColor::Green);
    assert(classifyVec(solid(240, 30, 235)) == MarkerColor::Magenta);  // display colour transforms
    assert(classifyVec(solid(120, 120, 120)) == MarkerColor::Other);
    assert(classify(nullptr, 0) == MarkerColor::Other);
    auto mixed = solid(255, 0, 255, 50);
    const auto half = solid(0, 0, 0, 50);
    mixed.insert(mixed.end(), half.begin(), half.end());
    assert(classifyVec(mixed) == MarkerColor::Other);

    MarkerDetector both;
    for (int i = 0; i < 3; ++i) {
        both.add(MarkerColor::Magenta);
        both.add(MarkerColor::Green);
    }
    assert(both.overlayCaptured());

    MarkerDetector magentaGame;  // the game's own corner is constantly magenta
    for (int i = 0; i < 100; ++i) magentaGame.add(MarkerColor::Magenta);
    assert(!magentaGame.overlayCaptured());
    assert(magentaGame.samples() == 100);
    magentaGame.add(MarkerColor::Green);  // a single stray frame is not enough
    assert(!magentaGame.overlayCaptured());
    magentaGame.reset();
    assert(magentaGame.samples() == 0);

    assert(markerIsMagenta(0));
    assert(!markerIsMagenta(100'000'000));
    assert(markerIsMagenta(200'000'000));
}

void geometryTests() {
    assert((fitRect(720, 1560, 1080, 2340) == Rect{0, 0, 1080, 2340}));
    assert((fitRect(100, 100, 200, 100) == Rect{50, 0, 100, 100}));
    assert((fitRect(200, 100, 100, 100) == Rect{0, 25, 100, 50}));

    // Whole screen recorded and scaled by 2/3: the centre half of the 64 px square.
    const Rect a = markerSampleRect(1080, 2340, 720, 1560);
    assert((a == Rect{11, 11, 21, 21}));
    // Landscape screen into a portrait-sized capture: black bars above and below.
    const Rect b = markerSampleRect(2340, 1080, 720, 1560);
    const Rect fit = fitRect(2340, 1080, 720, 1560);
    assert(fit.y > 0 && fit.x == 0);
    assert(b.y >= fit.y + 4 && b.y + b.h <= fit.y + 20);
    assert(b.x >= 4 && b.x + b.w <= 20 && b.w >= 1 && b.h >= 1);
    const Rect tiny = markerSampleRect(4000, 4000, 20, 20);
    assert(tiny.w >= 1 && tiny.h >= 1 && tiny.x + tiny.w <= 20 && tiny.y + tiny.h <= 20);

    const Rect r{10, 20, 30, 40};
    assert((toFramebuffer(r, Rotation::R0, 100, 200) == r));
    assert((toFramebuffer(r, Rotation::R90, 100, 200) == Rect{140, 10, 40, 30}));
    assert((toFramebuffer(r, Rotation::R180, 100, 200) == Rect{60, 140, 30, 40}));
    assert((toFramebuffer(r, Rotation::R270, 100, 200) == Rect{20, 60, 40, 30}));

    // The clip matrix must agree with toFramebuffer for every rotation.
    for (Rotation rot : {Rotation::R0, Rotation::R90, Rotation::R180, Rotation::R270}) {
        const bool swap = rot == Rotation::R90 || rot == Rotation::R270;
        const int w = 100, h = 200, fw = swap ? h : w, fh = swap ? w : h;
        const auto m = clipMatrix(rot);
        const float nx = 2.0f * 10 / w - 1, ny = 2.0f * 20 / h - 1;
        const float px = (m[0] * nx + m[2] * ny + 1) / 2 * fw;
        const float py = (m[1] * nx + m[3] * ny + 1) / 2 * fh;
        const Rect out = toFramebuffer(Rect{10, 20, 0, 0}, rot, w, h);
        assert(std::fabs(px - out.x) < 0.01f && std::fabs(py - out.y) < 0.01f);
    }
}

void reportTests() {
    double ms = 0;
    assert(latencySampleMs(50'000'000, 10'000'000, ms) && ms == 40.0);
    assert(!latencySampleMs(10, 20, ms));
    assert(!latencySampleMs(2'000'000'000, 0, ms));

    SampleRing ring(3);
    for (int i = 1; i <= 5; ++i) ring.add(i);
    assert(ring.values().size() == 3);
    double sum = 0;
    for (double v : ring.values()) sum += v;
    assert(sum == 12);  // the newest three

    Report r;
    std::string json = toJson(r);
    assert(json.find("\"latencyMedianMs\":null") != std::string::npos);
    assert(json.find("\"latencyP95Ms\":null") != std::string::npos);
    assert(json.find("\"globalPriority\":null") != std::string::npos);
    assert(json.find("\"ahbFormat\":null") != std::string::npos);
    assert(json.find("nan") == std::string::npos);
    for (const char* key : {"loadIdleMs", "loadMedianMs", "loadP95Ms", "drawGpuMedianMs", "captureIntervalMedianMs"}) {
        assert(json.find("\"" + std::string(key) + "\":null") != std::string::npos);
    }
    Report load;
    load.loadIdleMs = 8.1;
    load.loadMedianMs = 9.5;
    load.loadP95Ms = 12;
    load.drawGpuMedianMs = 1.5;
    load.captureIntervalMedianMs = 33.25;
    const std::string loaded = toJson(load);
    for (const char* part : {"\"loadIdleMs\":8.1", "\"loadMedianMs\":9.5", "\"loadP95Ms\":12",
                             "\"drawGpuMedianMs\":1.5", "\"captureIntervalMedianMs\":33.25"}) {
        assert(loaded.find(part) != std::string::npos);
    }

    r.framesCaptured = 7;
    r.latencyMedianMs = 41.25;
    r.latencySource = "display_timing";
    r.gpuName = "Mali \"G68\"";
    r.float16 = true;
    r.globalPriority = 0;
    json = toJson(r);
    for (const char* part : {"\"framesCaptured\":7", "\"framesPresented\":0", "\"framesDropped\":0",
                             "\"invalidLatencySamples\":0", "\"width\":0", "\"height\":0", "\"loadTargetMs\":0",
                             "\"latencyMedianMs\":41.25", "\"latencySource\":\"display_timing\"",
                             "\"name\":\"Mali \\\"G68\\\"\"", "\"float16\":true", "\"globalPriority\":false"}) {
        assert(json.find(part) != std::string::npos);
    }

    assert(json.find("framegen") == std::string::npos);  // plain mirroring
    r.framegen.mode = "auto";
    json = toJson(r);
    for (const char* part : {"\"framegen\":{\"mode\":\"auto\"", "\"disabledReason\":null",
                             "\"delayMs\":null", "\"sceneCuts\":0", "\"rests\":0", "\"total\":{\"real\":0",
                             "\"lockFps\":0", "\"held\":0",
                             "\"captureGapShare\":null", "\"off\":{",
                             "\"stagesMs\":{\"arrive\":{\"median\":null,\"p95\":null},\"fence\":",
                             "\"display\":{\"median\":null,\"p95\":null}}}"}) {
        assert(json.find(part) != std::string::npos);
    }
    assert(json.find("nan") == std::string::npos);
    r.framegen.disabledReason = "terlalu \"telat\"";
    r.framegen.delayMs = 52.5;
    r.framegen.rests = 3;
    r.framegen.lockFps = 60;
    r.framegen.held = 7;
    r.framegen.on.middle = 12;
    r.framegen.on.captureGapShare = 0.04;
    r.framegen.on.stages[static_cast<size_t>(Stage::Engine)] = {11.5, 16};
    json = toJson(r);
    for (const char* part : {"\"disabledReason\":\"terlalu \\\"telat\\\"\"", "\"delayMs\":52.5",
                             "\"rests\":3", "\"middle\":12", "\"captureGapShare\":0.04",
                             "\"engine\":{\"median\":11.5,\"p95\":16}", "\"lockFps\":60", "\"held\":7"}) {
        assert(json.find(part) != std::string::npos);
    }
    int depth = 0;
    for (const char c : json) depth += c == '{' ? 1 : c == '}' ? -1 : 0;
    assert(depth == 0);

    assert(deviceJson("", "Mali \"G68\"", "1.3.219", true) ==
           "{\"supported\":true,\"reason\":\"\",\"gpu\":\"Mali \\\"G68\\\"\",\"vulkan\":\"1.3.219\","
           "\"displayTiming\":true}");
    assert(deviceJson("no_vulkan", "", "", false).find("\"supported\":false,\"reason\":\"no_vulkan\"") !=
           std::string::npos);
}

void fpsTests() {
    constexpr int64_t kMs = 1'000'000;
    FpsMeter meter;
    assert(meter.rate(0) == 0);
    int64_t t = 5'000 * kMs;
    for (int i = 0; i < 90; ++i) meter.add(t += 33'333'333);
    assert(meter.rate(t) == 30);
    for (int i = 0; i < 90; ++i) meter.add(t += 16'666'667);  // the old rate is forgotten
    assert(meter.rate(t) == 60);
    meter.add(t);  // the same time twice is one frame
    assert(meter.rate(t) == 60);
    assert(meter.rate(t + 1'500 * kMs) == 0);  // stopped

    // Every second capture repeats the one before: 60 captures, 30 new frames.
    FpsMeter half;
    for (int i = 0; i < 120; ++i) {
        half.add(t += 16'666'667);
        if (i % 2 == 1) half.remove(t);
    }
    assert(half.rate(t) == 30);
    half.remove(t + 1);  // not the newest: nothing happens
    assert(half.rate(t) == 30);
    half.reset();
    assert(half.rate(t) == 0);

    // Each digit looks different, and everything stays inside its box.
    std::vector<std::vector<Rect>> seen;
    for (char c = '0'; c <= '9'; ++c) {
        const auto rects = textRects(std::string(1, c), 0, 0, 22);
        for (const auto& other : seen) assert(!(other == rects));
        seen.push_back(rects);
    }
    assert(textRects("8", 0, 0, 22).size() == 7 && textRects("1", 0, 0, 22).size() == 2);
    for (const int height : {10, 15, 22, 33}) {
        const std::string text = "30/120";
        for (const Rect& r : textRects(text, 7, 9, height)) {
            assert(r.w > 0 && r.h > 0 && r.x >= 7 && r.y >= 9);
            assert(r.x + r.w <= 7 + textWidth(text, height) && r.y + r.h <= 9 + height);
        }
    }
    assert(textWidth("", 22) == 0);
}

void stallTests() {
    using Result = StallWatch::Result;
    constexpr int64_t kMs = 1'000'000;
    constexpr int64_t t = 5'000 * kMs;
    StallWatch watch;
    assert(!watch.watching() && !watch.blank(t) && watch.due() == 0);
    assert(watch.check(t, true) == Result::None);

    // A frame of the current reader that gets presented: nothing to do any more.
    watch.overlayUp(t);
    assert(watch.watching() && watch.due() == t + kStallNs);
    watch.taken();
    watch.presented();
    assert(!watch.watching() && watch.due() == 0 && !watch.blank(t + kBlankNs));
    assert(watch.check(t + 2 * kStallNs, true) == Result::None);

    // Frames are announced and nothing is shown.
    watch.overlayUp(t);
    assert(watch.check(t + 10 * kMs, true) == Result::None);
    assert(!watch.blank(t + kBlankNs - 1) && watch.blank(t + kBlankNs));
    assert(watch.check(t + kStallNs, true) == Result::None);  // 1 s after the first frame
    assert(watch.due() == t + 10 * kMs + kStallNs);
    assert(watch.check(watch.due(), true) == Result::Stalled);
    assert(!watch.watching() && watch.due() == 0);
    assert(watch.check(t + 3 * kStallNs, true) == Result::None);  // reported once

    // The restarted overlay is black and no frame arrives any more: still a stall.
    watch.overlayDown();
    watch.overlayUp(t);
    assert(watch.check(t + kStallNs - 1, false) == Result::None);
    assert(watch.check(t + kStallNs, false) == Result::Stalled);

    // It shows an old picture only: stalled once frames arrive, not without them.
    watch.overlayUp(t);
    watch.presented();
    assert(watch.watching() && watch.due() == 0 && !watch.blank(t + kStallNs));
    assert(watch.check(t + 2 * kStallNs, false) == Result::None);
    assert(watch.check(t + 2 * kStallNs, true) == Result::None);
    assert(watch.check(t + 3 * kStallNs, true) == Result::Stalled);

    // A current frame taken but never presented.
    watch.overlayUp(t);
    watch.taken();
    assert(watch.check(t, true) == Result::None);
    assert(watch.check(t + kStallNs, true) == Result::Stalled);

    // Recovered. A still game that sends nothing is then only worth a log line, once.
    watch.overlayUp(t);
    watch.taken();
    watch.presented();
    watch.overlayUp(t);
    assert(watch.check(t + kStallNs, false) == Result::Quiet);
    assert(watch.due() == 0 && watch.watching());
    assert(watch.check(t + 5 * kStallNs, false) == Result::None);
    // Its first frame much later gets the same second to be shown.
    assert(watch.check(t + 9 * kStallNs, true) == Result::None);
    watch.taken();
    watch.presented();
    assert(watch.check(t + 11 * kStallNs, true) == Result::None);

    // The game turned and the new reader stays empty, as when another recording took over.
    watch.overlayUp(t);
    watch.taken();
    watch.presented();
    watch.readerChanged();
    assert(watch.watching() && !watch.blank(t + kStallNs));  // the old picture is still up
    assert(watch.check(t, true) == Result::None);
    watch.presented();  // the old picture again does not count
    assert(watch.check(t + kStallNs, true) == Result::Stalled);
    // It delivers in time.
    watch.readerChanged();
    assert(watch.check(t, true) == Result::None);
    watch.taken();
    watch.presented();
    assert(!watch.watching() && watch.check(t + 2 * kStallNs, true) == Result::None);

    // No overlay, no stall.
    watch.overlayUp(t);
    watch.overlayDown();
    watch.readerChanged();
    assert(!watch.watching() && !watch.blank(t + kStallNs));
    assert(watch.check(t + 2 * kStallNs, true) == Result::None);
}

}  // namespace

int main() {
    stallTests();
    fpsTests();
    markerTests();
    geometryTests();
    reportTests();
    std::puts("mirror_logic_test: ok");
}
