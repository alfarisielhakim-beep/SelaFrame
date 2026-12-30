#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <ctime>

// Small helpers shared by the two render paths.

constexpr uint64_t kFenceTimeoutNs = 2'000'000'000;

inline int64_t monotonicNs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
}

inline VkImageMemoryBarrier imageBarrier(VkImage image, VkAccessFlags srcAccess,
                                         VkAccessFlags dstAccess, VkImageLayout from,
                                         VkImageLayout to, uint32_t srcFamily,
                                         uint32_t dstFamily) {
    return {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = srcAccess,
        .dstAccessMask = dstAccess,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = srcFamily,
        .dstQueueFamilyIndex = dstFamily,
        .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
}

inline void barrier(VkCommandBuffer command, VkPipelineStageFlags from, VkPipelineStageFlags to,
                    const VkImageMemoryBarrier& b) {
    vkCmdPipelineBarrier(command, from, to, 0, 0, nullptr, 0, nullptr, 1, &b);
}
