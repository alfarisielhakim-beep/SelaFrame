#pragma once

#include <cstdint>
#include <string>

#include "vk_context.h"

// The artificial GPU load and the timestamps that measure GPU time. Render thread only.

// One begin/end timestamp pair inside a command buffer, with an optional split in between.
struct GpuTimer {
    VkQueryPool pool = VK_NULL_HANDLE;

    bool create(VkDevice device);
    void destroy(VkDevice device);
    void begin(VkCommandBuffer command) const;
    void split(VkCommandBuffer command) const;
    void end(VkCommandBuffer command) const;
    // Call only after the command buffer has finished executing.
    bool read(const VkContext& vk, double& ms) const;
    // The parts before and after the split, which must have been recorded.
    bool readSplit(const VkContext& vk, double& beforeMs, double& afterMs) const;
};

class Burn {
public:
    static constexpr uint32_t kMinIterations = 64;
    static constexpr uint32_t kMaxIterationsPerDispatch = 4096;  // keeps a dispatch well under 1 ms
    static constexpr uint32_t kMaxIterations = kMaxIterationsPerDispatch * 1024;

    bool init(const VkContext& vk, std::string& error);
    void destroy(VkDevice device);  // the GPU must be idle; safe after a failed init

    // Records commands() for this many iterations. Not while it is executing.
    bool record(uint32_t iterations);
    VkCommandBuffer commands() const { return command_; }
    bool readMs(const VkContext& vk, double& ms) const { return timer_.read(vk, ms); }
    // Records, submits, waits and times one run. For calibration.
    bool run(const VkContext& vk, uint32_t iterations, double& ms);

private:
    bool submitAndWait(const VkContext& vk);

    VkDevice device_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    VkCommandBuffer command_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    GpuTimer timer_;
};
