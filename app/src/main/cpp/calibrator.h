#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

// Calibrates the artificial GPU load before anything is recorded, on its own thread with a
// Vulkan context that lives only for this measurement.

struct LoadResult {
    uint32_t iterations = 0;
    double idleMs = 0;
    std::string error;  // empty on success
};

class Calibrator {
public:
    // Starts at once. onDone runs on the calibration thread, must not block, and is not called
    // if the calibration was cancelled. onThreadExit is the thread's last action.
    Calibrator(int loadMs, std::function<void(const LoadResult&)> onDone,
               std::function<void()> onThreadExit);
    // Cancels, waits for the thread and so for the Vulkan context to be gone.
    ~Calibrator();

private:
    LoadResult calibrate();

    const int loadMs_;
    std::atomic<bool> cancel_{false};
    std::thread thread_;
};
