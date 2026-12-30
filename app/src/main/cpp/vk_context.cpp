#include "vk_context.h"

#include <cstring>
#include <vector>

namespace {

bool contains(const std::vector<VkExtensionProperties>& list, const char* name) {
    for (const auto& e : list) {
        if (std::strcmp(e.extensionName, name) == 0) return true;
    }
    return false;
}

#ifndef NDEBUG
VKAPI_ATTR VkBool32 VKAPI_CALL onValidation(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                            VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    LOGE("validation: %s", data->pMessage);
    return VK_FALSE;
}
#endif

// Asks for a HIGH priority queue on a device that is thrown away immediately.
int probeHighPriority(VkPhysicalDevice physical, uint32_t family, const char* extension) {
    const float priority = 1.0f;
    const VkDeviceQueueGlobalPriorityCreateInfoKHR global{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
        .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR,
    };
    const VkDeviceQueueCreateInfo queue{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .pNext = &global,
        .queueFamilyIndex = family,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    const VkDeviceCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue,
        .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = &extension,
    };
    VkDevice device = VK_NULL_HANDLE;
    if (vkCreateDevice(physical, &info, nullptr, &device) != VK_SUCCESS) return 0;
    vkDestroyDevice(device, nullptr);
    return 1;
}

}  // namespace

bool VkContext::init(std::string& error, bool useHighPriority) {
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> instanceExtensions(count);
    vkEnumerateInstanceExtensionProperties(nullptr, &count, instanceExtensions.data());

    std::vector<const char*> extensions{VK_KHR_SURFACE_EXTENSION_NAME,
                                        VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    std::vector<const char*> layers;
    bool debugUtils = false;
#ifndef NDEBUG
    static const char* kValidation = "VK_LAYER_KHRONOS_validation";
    uint32_t layerCount = 0;
    vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
    std::vector<VkLayerProperties> available(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount, available.data());
    for (const auto& l : available) {
        if (std::strcmp(l.layerName, kValidation) != 0) continue;
        layers.push_back(kValidation);
        uint32_t n = 0;
        vkEnumerateInstanceExtensionProperties(kValidation, &n, nullptr);
        std::vector<VkExtensionProperties> fromLayer(n);
        vkEnumerateInstanceExtensionProperties(kValidation, &n, fromLayer.data());
        debugUtils = contains(instanceExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) ||
                     contains(fromLayer, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (debugUtils) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        break;
    }
    LOGI("validation layer: %d", static_cast<int>(!layers.empty()));
#endif

    const VkApplicationInfo app{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "selaframe",
        .apiVersion = VK_API_VERSION_1_1,
    };
    const VkInstanceCreateInfo instanceInfo{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledLayerCount = static_cast<uint32_t>(layers.size()),
        .ppEnabledLayerNames = layers.data(),
        .enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
        .ppEnabledExtensionNames = extensions.data(),
    };
    if (vkCreateInstance(&instanceInfo, nullptr, &instance) != VK_SUCCESS) {
        error = "Vulkan: could not create an instance.";
        return false;
    }
#ifndef NDEBUG
    if (debugUtils) {
        const auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        const VkDebugUtilsMessengerCreateInfoEXT info{
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
            .pfnUserCallback = onValidation,
        };
        if (create != nullptr) create(instance, &info, nullptr, &messenger);
    }
#endif

    count = 1;
    if (vkEnumeratePhysicalDevices(instance, &count, &physical) < 0 || count == 0) {
        error = "Vulkan: no GPU found.";
        return false;
    }
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    gpuName = properties.deviceName;
    timestampPeriod = properties.limits.timestampPeriod;
    apiVersion = std::to_string(VK_API_VERSION_MAJOR(properties.apiVersion)) + "." +
                 std::to_string(VK_API_VERSION_MINOR(properties.apiVersion)) + "." +
                 std::to_string(VK_API_VERSION_PATCH(properties.apiVersion));

    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    family = UINT32_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            family = i;
            timestampValidBits = families[i].timestampValidBits;
            break;
        }
    }
    if (family == UINT32_MAX) {
        error = "Vulkan: no graphics queue.";
        return false;
    }

    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> deviceExtensions(count);
    vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, deviceExtensions.data());

    std::vector<const char*> enabled{
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
    };
    for (const char* name : enabled) {
        if (!contains(deviceExtensions, name)) {
            missingExtension = name;
            error = std::string("Vulkan: missing extension: ") + name;
            return false;
        }
    }
    if (contains(deviceExtensions, VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)) {
        enabled.push_back(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);
        foreignFamily = VK_QUEUE_FAMILY_FOREIGN_EXT;
    }
    if (contains(deviceExtensions, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME)) {
        enabled.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
        displayTiming = true;
    }

    if (contains(deviceExtensions, VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME)) {
        VkPhysicalDeviceShaderFloat16Int8Features small{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
        };
        VkPhysicalDeviceFeatures2 features{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
            .pNext = &small,
        };
        vkGetPhysicalDeviceFeatures2(physical, &features);
        float16 = small.shaderFloat16 == VK_TRUE;
    }
    for (const char* name : {"VK_KHR_global_priority", "VK_EXT_global_priority"}) {
        if (!contains(deviceExtensions, name)) continue;
        highPriority = probeHighPriority(physical, family, name);
        if (useHighPriority && highPriority == 1) enabled.push_back(name);
        break;
    }

    // The default (MEDIUM) global priority unless HIGH was asked for and is allowed.
    const VkDeviceQueueGlobalPriorityCreateInfoKHR high{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
        .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR,
    };
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .pNext = useHighPriority && highPriority == 1 ? &high : nullptr,
        .queueFamilyIndex = family,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    const VkDeviceCreateInfo deviceInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queueInfo,
        .enabledExtensionCount = static_cast<uint32_t>(enabled.size()),
        .ppEnabledExtensionNames = enabled.data(),
    };
    VkResult created = vkCreateDevice(physical, &deviceInfo, nullptr, &device);
    if (created != VK_SUCCESS && queueInfo.pNext != nullptr) {
        queueInfo.pNext = nullptr;
        highPriority = 0;
        created = vkCreateDevice(physical, &deviceInfo, nullptr, &device);
    }
    if (created != VK_SUCCESS) {
        error = "Vulkan: could not create a device.";
        return false;
    }
    vkGetDeviceQueue(device, family, 0, &queue);

    getAhbProperties = reinterpret_cast<PFN_vkGetAndroidHardwareBufferPropertiesANDROID>(
        vkGetDeviceProcAddr(device, "vkGetAndroidHardwareBufferPropertiesANDROID"));
    if (displayTiming) {
        getPastTiming = reinterpret_cast<PFN_vkGetPastPresentationTimingGOOGLE>(
            vkGetDeviceProcAddr(device, "vkGetPastPresentationTimingGOOGLE"));
        getRefreshCycle = reinterpret_cast<PFN_vkGetRefreshCycleDurationGOOGLE>(
            vkGetDeviceProcAddr(device, "vkGetRefreshCycleDurationGOOGLE"));
        displayTiming = getPastTiming != nullptr && getRefreshCycle != nullptr;
    }
    if (getAhbProperties == nullptr) {
        error = "Vulkan: no AHardwareBuffer function.";
        return false;
    }
    LOGI("vulkan %s displayTiming=%d float16=%d highPriority=%d used=%d", apiVersion.c_str(),
         static_cast<int>(displayTiming), static_cast<int>(float16), highPriority,
         static_cast<int>(useHighPriority && highPriority == 1));
    return true;
}

void VkContext::destroy() {
    if (device != VK_NULL_HANDLE) vkDestroyDevice(device, nullptr);
    device = VK_NULL_HANDLE;
    if (messenger != VK_NULL_HANDLE) {
        const auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
        if (destroyMessenger != nullptr) destroyMessenger(instance, messenger, nullptr);
        messenger = VK_NULL_HANDLE;
    }
    if (instance != VK_NULL_HANDLE) vkDestroyInstance(instance, nullptr);
    instance = VK_NULL_HANDLE;
}

uint32_t VkContext::memoryType(uint32_t typeBits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    return UINT32_MAX;
}
