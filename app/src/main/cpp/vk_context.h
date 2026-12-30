#pragma once

#include <android/hardware_buffer.h>
#include <android/log.h>
#include <android/native_window.h>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "SelaFrame", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "SelaFrame", __VA_ARGS__)

// Instance, device, one queue and what the GPU can do. Used only by the render thread.
struct VkContext {
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    uint32_t foreignFamily = VK_QUEUE_FAMILY_EXTERNAL;
    VkPhysicalDeviceMemoryProperties memory{};

    bool displayTiming = false;  // VK_GOOGLE_display_timing

    float timestampPeriod = 0;  // nanoseconds per tick
    uint32_t timestampValidBits = 0;

    std::string gpuName;
    std::string apiVersion;
    bool float16 = false;
    int highPriority = -1;  // 1 granted, 0 refused, -1 unknown
    std::string missingExtension;  // the required device extension init() failed for

    PFN_vkGetAndroidHardwareBufferPropertiesANDROID getAhbProperties = nullptr;
    PFN_vkGetPastPresentationTimingGOOGLE getPastTiming = nullptr;
    PFN_vkGetRefreshCycleDurationGOOGLE getRefreshCycle = nullptr;

    // useHighPriority: ask for a HIGH global priority queue. At the default priority our draws wait
    // for the render passes a game has running (measured with tests/contention_bench.cpp).
    bool init(std::string& error, bool useHighPriority = false);
    void destroy();  // safe on a partly initialised context
    // Index of a memory type in typeBits with all the flags, or UINT32_MAX.
    uint32_t memoryType(uint32_t typeBits, VkMemoryPropertyFlags flags) const;
};
