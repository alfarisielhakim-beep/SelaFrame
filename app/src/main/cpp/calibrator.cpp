#include "calibrator.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

#include "burn.h"
#include "calibrate.h"
#include "vk_context.h"

namespace {

constexpr auto kWarmUp = std::chrono::seconds(1);
constexpr auto kTimeLimit = std::chrono::seconds(4);

}  // namespace

Calibrator::Calibrator(int loadMs, std::function<void(const LoadResult&)> onDone,
                       std::function<void()> onThreadExit)
    : loadMs_(loadMs) {
    thread_ = std::thread([this, done = std::move(onDone), exit = std::move(onThreadExit)] {
        const LoadResult result = calibrate();
        if (!cancel_) done(result);
        exit();
    });
}

Calibrator::~Calibrator() {
    cancel_ = true;
    thread_.join();
}

LoadResult Calibrator::calibrate() {
    const auto begin = std::chrono::steady_clock::now();
    const double target = loadMs_;
    LoadResult result;
    VkContext vk;
    Burn burn;
    bool broken = false;
    const MeasureRun measure = [&](uint32_t iterations, double& ms) {
        if (cancel_ || std::chrono::steady_clock::now() - begin > kTimeLimit) return false;
        broken = !burn.run(vk, iterations, ms);
        return !broken;
    };

    if (!cancel_ && vk.init(result.error) && burn.init(vk, result.error)) {
        result.error.clear();

        // Back-to-back runs of about the target length, so that the GPU clock settles.
        uint32_t iterations = Burn::kMaxIterationsPerDispatch;
        double ms = 0;
        while (std::chrono::steady_clock::now() - begin < kWarmUp && measure(iterations, ms)) {
            if (ms < target / 2 && iterations <= Burn::kMaxIterations / 2) iterations *= 2;
            else if (ms > target * 2 && iterations >= Burn::kMinIterations * 2) iterations /= 2;
        }
        const double guess = ms > 0 ? iterations * (target / ms) : iterations;
        const Calibration found = findIterations(
            target, static_cast<uint32_t>(std::min<double>(guess, Burn::kMaxIterations)),
            Burn::kMinIterations, Burn::kMaxIterations, measure);

        if (broken) {
            result.error = "Vulkan: the GPU load failed to run.";
        } else if (!found.ok) {
            const std::string closest =
                std::isfinite(found.medianMs)
                    ? " (closest " + std::to_string(found.medianMs).substr(0, 4) + " ms)"
                    : "";
            result.error = "Could not calibrate a " + std::to_string(loadMs_) + " ms GPU load" +
                           closest + ". Close other apps and try again.";
        } else {
            result.iterations = found.iterations;
            result.idleMs = found.medianMs;
            LOGI("calibration: target %d ms, %u iterations, %.2f ms idle, spread %.2f ms", loadMs_,
                 found.iterations, found.medianMs, found.spreadMs);
        }
    }
    if (!cancel_ && !result.error.empty()) LOGE("%s", result.error.c_str());

    if (vk.device != VK_NULL_HANDLE) vkDeviceWaitIdle(vk.device);
    burn.destroy(vk.device);
    vk.destroy();
    return result;
}
