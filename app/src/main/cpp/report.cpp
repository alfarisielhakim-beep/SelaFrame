#include "report.h"

#include <cmath>
#include <cstdio>

void SampleRing::add(double value) {
    if (data_.size() < capacity_) {
        data_.push_back(value);
    } else {
        data_[next_] = value;
        next_ = (next_ + 1) % capacity_;
    }
}

bool latencySampleMs(int64_t presentNs, int64_t imageNs, double& ms) {
    const int64_t delta = presentNs - imageNs;
    if (delta < 0 || delta > 1'000'000'000) return false;
    ms = static_cast<double>(delta) / 1e6;
    return true;
}

namespace {

std::string number(double v) {
    if (!std::isfinite(v)) return "null";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.6g", v);
    return buf;
}

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) >= 0x20) out += c;
    }
    return out + '"';
}

std::string sideJson(const SideReport& s) {
    using std::to_string;
    std::string j = "{\"real\":" + to_string(s.real);
    j += ",\"middle\":" + to_string(s.middle);
    j += ",\"skippedLate\":" + to_string(s.skippedLate);
    j += ",\"skippedSceneCut\":" + to_string(s.skippedSceneCut);
    j += ",\"skippedDuplicate\":" + to_string(s.skippedDuplicate);
    j += ",\"skippedRate\":" + to_string(s.skippedRate);
    j += ",\"captureIntervalMedianMs\":" + number(s.captureIntervalMedianMs);
    j += ",\"captureGapShare\":" + number(s.captureGapShare);
    j += ",\"displayIntervalMedianMs\":" + number(s.displayIntervalMedianMs);
    j += ",\"displayIntervalP95Ms\":" + number(s.displayIntervalP95Ms);
    j += ",\"latencyMedianMs\":" + number(s.latencyMedianMs);
    j += ",\"latencyP95Ms\":" + number(s.latencyP95Ms);
    j += ",\"stagesMs\":{";
    for (size_t i = 0; i < kStages; ++i) {
        j += (i == 0 ? "" : ",") + quoted(kStageNames[i]) +
             ":{\"median\":" + number(s.stages[i].medianMs) +
             ",\"p95\":" + number(s.stages[i].p95Ms) + "}";
    }
    return j + "}}";
}

std::string frameGenJson(const FrameGenReport& f) {
    using std::to_string;
    std::string j = "{\"mode\":" + quoted(f.mode);
    j += ",\"disabledReason\":" +
         (f.disabledReason.empty() ? std::string("null") : quoted(f.disabledReason));
    j += ",\"delayMs\":" + number(f.delayMs);
    j += ",\"refreshMs\":" + number(f.refreshMs);
    j += ",\"sceneCuts\":" + to_string(f.sceneCuts);
    j += ",\"rests\":" + to_string(f.rests);
    j += ",\"middleShownLate\":" + to_string(f.middleShownLate);
    j += ",\"lockFps\":" + to_string(f.lockFps);
    j += ",\"held\":" + to_string(f.held);
    j += ",\"ingestMedianMs\":" + number(f.ingestMedianMs);
    j += ",\"ingestP95Ms\":" + number(f.ingestP95Ms);
    j += ",\"generateMedianMs\":" + number(f.generateMedianMs);
    j += ",\"generateP95Ms\":" + number(f.generateP95Ms);
    j += ",\"total\":" + sideJson(f.total);
    j += ",\"on\":" + sideJson(f.on);
    j += ",\"off\":" + sideJson(f.off);
    return j + "}";
}

}  // namespace

std::string deviceJson(const std::string& reason, const std::string& gpu, const std::string& vulkan,
                       bool displayTiming) {
    std::string j = std::string("{\"supported\":") + (reason.empty() ? "true" : "false");
    j += ",\"reason\":" + quoted(reason);
    j += ",\"gpu\":" + quoted(gpu);
    j += ",\"vulkan\":" + quoted(vulkan);
    j += std::string(",\"displayTiming\":") + (displayTiming ? "true" : "false");
    return j + "}";
}

std::string toJson(const Report& r) {
    using std::to_string;
    std::string s = "{";
    s += "\"framesCaptured\":" + to_string(r.framesCaptured);
    s += ",\"framesPresented\":" + to_string(r.framesPresented);
    s += ",\"framesDropped\":" + to_string(r.framesDropped);
    s += ",\"latencyMedianMs\":" + number(r.latencyMedianMs);
    s += ",\"latencyP95Ms\":" + number(r.latencyP95Ms);
    s += ",\"latencySource\":" + quoted(r.latencySource);
    s += ",\"invalidLatencySamples\":" + to_string(r.invalidLatencySamples);
    s += ",\"width\":" + to_string(r.width);
    s += ",\"height\":" + to_string(r.height);
    s += ",\"loadTargetMs\":" + to_string(r.loadTargetMs);
    s += ",\"loadIdleMs\":" + number(r.loadIdleMs);
    s += ",\"loadMedianMs\":" + number(r.loadMedianMs);
    s += ",\"loadP95Ms\":" + number(r.loadP95Ms);
    s += ",\"drawGpuMedianMs\":" + number(r.drawGpuMedianMs);
    s += ",\"captureIntervalMedianMs\":" + number(r.captureIntervalMedianMs);
    s += ",\"gpu\":{\"name\":" + quoted(r.gpuName);
    s += ",\"apiVersion\":" + quoted(r.apiVersion);
    s += std::string(",\"float16\":") + (r.float16 ? "true" : "false");
    s += std::string(",\"globalPriority\":") +
         (r.globalPriority < 0 ? "null" : r.globalPriority > 0 ? "true" : "false");
    s += ",\"ahbFormat\":" + (r.ahbFormat.empty() ? std::string("null") : quoted(r.ahbFormat));
    s += "}";
    if (*r.framegen.mode != '\0') s += ",\"framegen\":" + frameGenJson(r.framegen);
    return s + "}";
}
