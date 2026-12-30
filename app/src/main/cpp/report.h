#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

// Latency bookkeeping and the summary() JSON, host-testable.

// Room for over 27 minutes of samples at 60 fps (800 kB); beyond that the oldest are overwritten.
constexpr size_t kMaxLatencySamples = 100'000;

class SampleRing {
public:
    explicit SampleRing(size_t capacity = kMaxLatencySamples) : capacity_(capacity) {}
    void add(double value);
    bool empty() const { return data_.empty(); }
    const std::vector<double>& values() const { return data_; }  // unordered

private:
    size_t capacity_;
    size_t next_ = 0;
    std::vector<double> data_;
};

// False for a sample that is negative or over one second.
bool latencySampleMs(int64_t presentNs, int64_t imageNs, double& ms);

// Where the time of a real frame goes, one stage after the other:
//   Arrive   capture timestamp to the arrival of the frame in our reader
//   Fence    until its picture is finished
//   Start    until our GPU work for it is submitted
//   Engine   until the CPU knows that this work is done
//   Queue    until its present is queued
//   Display  until the display shows it, including the wait for its slot
enum class Stage { Arrive, Fence, Start, Engine, Queue, Display };
constexpr size_t kStages = 6;
constexpr const char* kStageNames[kStages] = {"arrive", "fence", "start",
                                              "engine", "queue", "display"};

struct StageReport {
    double medianMs = std::numeric_limits<double>::quiet_NaN();
    double p95Ms = std::numeric_limits<double>::quiet_NaN();
};

// The frame generation numbers, in total or for one side of the automatic comparison.
struct SideReport {
    uint64_t real = 0;    // real frames presented
    uint64_t middle = 0;  // middle frames presented
    uint64_t skippedLate = 0;
    uint64_t skippedSceneCut = 0;
    uint64_t skippedDuplicate = 0;
    uint64_t skippedRate = 0;  // frame rate out of range, or a gap before the frame
    double captureIntervalMedianMs = std::numeric_limits<double>::quiet_NaN();
    double captureGapShare = std::numeric_limits<double>::quiet_NaN();  // gaps of 49 ms or more
    double displayIntervalMedianMs = std::numeric_limits<double>::quiet_NaN();
    double displayIntervalP95Ms = std::numeric_limits<double>::quiet_NaN();
    double latencyMedianMs = std::numeric_limits<double>::quiet_NaN();  // real frames
    double latencyP95Ms = std::numeric_limits<double>::quiet_NaN();
    StageReport stages[kStages];
};

struct FrameGenReport {
    const char* mode = "";       // empty: no frame generation in this session, nothing written
    std::string disabledReason;  // empty: still on
    double delayMs = std::numeric_limits<double>::quiet_NaN();
    double refreshMs = std::numeric_limits<double>::quiet_NaN();
    uint64_t sceneCuts = 0;
    uint64_t rests = 0;  // times generation paused because the middle frames came too late
    uint64_t middleShownLate = 0;  // presented, but the display showed it a refresh late
    int lockFps = 0;               // locked output rate, 0: off
    uint64_t held = 0;             // locked slots that passed without a new picture
    double ingestMedianMs = std::numeric_limits<double>::quiet_NaN();
    double ingestP95Ms = std::numeric_limits<double>::quiet_NaN();
    double generateMedianMs = std::numeric_limits<double>::quiet_NaN();
    double generateP95Ms = std::numeric_limits<double>::quiet_NaN();
    SideReport total;
    SideReport on;
    SideReport off;
};

struct Report {
    FrameGenReport framegen;
    uint64_t framesCaptured = 0;
    uint64_t framesPresented = 0;
    uint64_t framesDropped = 0;
    uint64_t invalidLatencySamples = 0;
    double latencyMedianMs = std::numeric_limits<double>::quiet_NaN();
    double latencyP95Ms = std::numeric_limits<double>::quiet_NaN();
    const char* latencySource = "queue_present";
    int width = 0;
    int height = 0;
    int loadTargetMs = 0;
    double loadIdleMs = std::numeric_limits<double>::quiet_NaN();    // end of calibration
    double loadMedianMs = std::numeric_limits<double>::quiet_NaN();  // while running
    double loadP95Ms = std::numeric_limits<double>::quiet_NaN();
    double drawGpuMedianMs = std::numeric_limits<double>::quiet_NaN();
    double captureIntervalMedianMs = std::numeric_limits<double>::quiet_NaN();
    std::string gpuName;
    std::string apiVersion;
    bool float16 = false;
    int globalPriority = -1;  // HIGH granted: 1 yes, 0 no, -1 unknown
    std::string ahbFormat;    // empty until a frame has been imported
};

std::string toJson(const Report& r);
// What NativeEngine.deviceInfo() returns. reason: a code, empty when supported.
std::string deviceJson(const std::string& reason, const std::string& gpu, const std::string& vulkan,
                       bool displayTiming);
