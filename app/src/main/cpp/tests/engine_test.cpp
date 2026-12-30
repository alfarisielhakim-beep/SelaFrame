// Host test (Windows PC with a Vulkan GPU): powershell -File engine_test.ps1 [-Images <folder>]
// Synthetic scenes with a known middle frame: the engine must beat repeating and averaging frames.

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "../engine/framegen.h"

namespace {

const uint32_t kReadbackShader[] =
#include "engine_readback.comp.inc"
    ;

int failures = 0;
int validationMessages = 0;
std::string imageFolder;

#define VK(call)                                                             \
    do {                                                                     \
        const VkResult result_ = (call);                                     \
        if (result_ != VK_SUCCESS) {                                         \
            std::printf("%s:%d: %s = %d\n", __FILE__, __LINE__, #call, result_); \
            std::exit(1);                                                    \
        }                                                                    \
    } while (0)

void expect(bool ok, const std::string& what) {
    if (ok) return;
    ++failures;
    std::printf("  FAIL: %s\n", what.c_str());
}

// Pictures

struct Color {
    float r = 0, g = 0, b = 0;
};

Color mix(Color a, Color b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

uint32_t pack(Color c) {
    const auto byte = [](float v) {
        return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    return byte(c.r) | byte(c.g) << 8 | byte(c.b) << 16 | 0xff000000u;
}

uint32_t hash(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t h = x * 374761393u + y * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float random01(uint32_t x, uint32_t y, uint32_t seed) {
    return static_cast<float>(hash(x, y, seed) & 0xffffff) / static_cast<float>(0xffffff);
}

float valueNoise(float x, float y, uint32_t seed) {
    const int ix = static_cast<int>(std::floor(x));
    const int iy = static_cast<int>(std::floor(y));
    float fx = x - ix, fy = y - iy;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    const float a = random01(ix, iy, seed), b = random01(ix + 1, iy, seed);
    const float c = random01(ix, iy + 1, seed), d = random01(ix + 1, iy + 1, seed);
    return a + (b - a) * fx + (c - a) * fy + (a - b - c + d) * fx * fy;
}

// A large textured picture: noise at several scales plus shapes with soft one pixel edges.
struct World {
    static constexpr int kSide = 2048;
    std::vector<Color> pixels;

    explicit World(uint32_t seed) : pixels(static_cast<size_t>(kSide) * kSide) {
        const float scales[] = {160, 64, 24, 10, 4};
        const float gains[] = {0.34f, 0.24f, 0.18f, 0.14f, 0.10f};
        for (int y = 0; y < kSide; ++y) {
            for (int x = 0; x < kSide; ++x) {
                float v = 0;
                for (int o = 0; o < 5; ++o) {
                    v += gains[o] * valueNoise(x / scales[o], y / scales[o], seed + o);
                }
                const float hue = valueNoise(x / 90.0f, y / 90.0f, seed + 20);
                const float tint = valueNoise(x / 40.0f, y / 40.0f, seed + 21);
                pixels[static_cast<size_t>(y) * kSide + x] = {
                    v * (0.7f + 0.6f * hue), v * (1.3f - 0.6f * hue), v * (0.6f + 0.8f * tint)};
            }
        }
        for (uint32_t s = 0; s < 900; ++s) {
            const float cx = random01(s, 1, seed) * kSide, cy = random01(s, 2, seed) * kSide;
            const float rx = 4 + 28 * random01(s, 3, seed), ry = 4 + 28 * random01(s, 4, seed);
            const Color color{random01(s, 5, seed), random01(s, 6, seed), random01(s, 7, seed)};
            const bool round = s % 2 == 0;
            for (int y = static_cast<int>(cy - ry - 2); y <= static_cast<int>(cy + ry + 2); ++y) {
                for (int x = static_cast<int>(cx - rx - 2); x <= static_cast<int>(cx + rx + 2); ++x) {
                    const float dx = std::abs(x - cx), dy = std::abs(y - cy);
                    const float outside =
                        round ? (std::sqrt(dx * dx / (rx * rx) + dy * dy / (ry * ry)) - 1) * std::min(rx, ry)
                              : std::max(dx - rx, dy - ry);
                    const float cover = std::clamp(0.5f - outside, 0.0f, 1.0f);
                    if (cover <= 0) continue;
                    Color& p = pixels[static_cast<size_t>(y & (kSide - 1)) * kSide + (x & (kSide - 1))];
                    p = mix(p, color, cover * 0.8f);
                }
            }
        }
    }

    Color at(float x, float y) const {
        const int ix = static_cast<int>(std::floor(x));
        const int iy = static_cast<int>(std::floor(y));
        const float fx = x - ix, fy = y - iy;
        const auto texel = [this](int tx, int ty) {
            return pixels[static_cast<size_t>(ty & (kSide - 1)) * kSide + (tx & (kSide - 1))];
        };
        return mix(mix(texel(ix, iy), texel(ix + 1, iy), fx),
                   mix(texel(ix, iy + 1), texel(ix + 1, iy + 1), fx), fy);
    }
};

using Picture = std::vector<uint32_t>;
using Scene = std::function<Color(float t, int x, int y)>;  // t: 0 previous, 0.5 middle, 1 current

Picture render(const Scene& scene, float t, int w, int h) {
    Picture out(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) out[static_cast<size_t>(y) * w + x] = pack(scene(t, x, y));
    }
    return out;
}

// The camera moves by (dx, dy) pixels of content per real frame.
Scene pan(const World& world, float dx, float dy) {
    return [&world, dx, dy](float t, int x, int y) {
        return world.at(x + 200 - dx * t, y + 200 - dy * t);
    };
}

struct Area {
    int x0, y0, x1, y1;
};

double psnr(const Picture& a, const Picture& b, int w, const std::function<bool(int, int)>& use) {
    double sum = 0;
    size_t count = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (!use(static_cast<int>(i % w), static_cast<int>(i / w))) continue;
        for (int shift = 0; shift < 24; shift += 8) {
            const int d = static_cast<int>((a[i] >> shift) & 255) - static_cast<int>((b[i] >> shift) & 255);
            sum += d * d;
        }
        count += 3;
    }
    if (count == 0 || sum == 0) return 99.0;
    return 10 * std::log10(255.0 * 255.0 * count / sum);
}

Picture average(const Picture& a, const Picture& b) {
    Picture out(a.size());
    for (size_t i = 0; i < a.size(); ++i) {
        uint32_t v = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            v |= ((((a[i] >> shift) & 255) + ((b[i] >> shift) & 255) + 1) / 2) << shift;
        }
        out[i] = v;
    }
    return out;
}

void save(const std::string& name, const Picture& picture, int w, int h) {
    if (imageFolder.empty()) return;
    FILE* file = std::fopen((imageFolder + "/" + name + ".ppm").c_str(), "wb");
    if (file == nullptr) return;
    std::fprintf(file, "P6\n%d %d\n255\n", w, h);
    std::vector<uint8_t> rgb;
    rgb.reserve(picture.size() * 3);
    for (const uint32_t p : picture) {
        rgb.push_back(p & 255);
        rgb.push_back((p >> 8) & 255);
        rgb.push_back((p >> 16) & 255);
    }
    std::fwrite(rgb.data(), 1, rgb.size(), file);
    std::fclose(file);
}

// Vulkan

VKAPI_ATTR VkBool32 VKAPI_CALL onMessage(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                         VkDebugUtilsMessageTypeFlagsEXT,
                                         const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
    if (++validationMessages <= 20) std::printf("validation: %s\n", data->pMessage);
    return VK_FALSE;
}

struct Gpu {
    VkInstance instance = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};
    float timestampPeriod = 0;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkQueryPool queries = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline readback = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    // For the benchmarks; set before create().
    const void* queueNext = nullptr;
    std::vector<const char*> deviceExtensions;

    void create() {
        uint32_t count = 0;
        VK(vkEnumerateInstanceLayerProperties(&count, nullptr));
        std::vector<VkLayerProperties> layers(count);
        VK(vkEnumerateInstanceLayerProperties(&count, layers.data()));
        const char* validation = "VK_LAYER_KHRONOS_validation";
        const bool validate = std::any_of(layers.begin(), layers.end(), [&](const auto& l) {
            return std::strcmp(l.layerName, validation) == 0;
        });
        std::printf("validation layer: %s\n", validate ? "on" : "not available on this PC");
        const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        const VkApplicationInfo app{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                                    .apiVersion = VK_API_VERSION_1_1};
        const VkInstanceCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
            .pApplicationInfo = &app,
            .enabledLayerCount = validate ? 1u : 0u,
            .ppEnabledLayerNames = &validation,
            .enabledExtensionCount = validate ? 1u : 0u,
            .ppEnabledExtensionNames = &extension,
        };
        VK(vkCreateInstance(&info, nullptr, &instance));
        if (validate) {
            const auto make = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
            const VkDebugUtilsMessengerCreateInfoEXT debug{
                .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                   VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
                .pfnUserCallback = onMessage,
            };
            VK(make(instance, &debug, nullptr, &messenger));
        }

        VK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
        std::vector<VkPhysicalDevice> devices(count);
        VK(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
        if (devices.empty()) std::exit((std::puts("no Vulkan device"), 1));
        physical = devices[0];
        for (const auto d : devices) {
            VkPhysicalDeviceProperties p;
            vkGetPhysicalDeviceProperties(d, &p);
            if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) physical = d;
        }
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(physical, &properties);
        std::printf("GPU: %s\n", properties.deviceName);
        timestampPeriod = properties.limits.timestampPeriod;
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);

        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
        uint32_t family = 0;
        while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
        const float priority = 1;
        const VkDeviceQueueCreateInfo queueInfo{
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .pNext = queueNext,
            .queueFamilyIndex = family,
            .queueCount = 1,
            .pQueuePriorities = &priority,
        };
        const VkDeviceCreateInfo deviceInfo{
            .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
            .queueCreateInfoCount = 1,
            .pQueueCreateInfos = &queueInfo,
            .enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size()),
            .ppEnabledExtensionNames = deviceExtensions.data(),
        };
        VK(vkCreateDevice(physical, &deviceInfo, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);

        const VkCommandPoolCreateInfo poolInfo{
            .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            .queueFamilyIndex = family,
        };
        VK(vkCreateCommandPool(device, &poolInfo, nullptr, &commandPool));
        const VkCommandBufferAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = commandPool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VK(vkAllocateCommandBuffers(device, &allocate, &cmd));
        const VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(device, &fenceInfo, nullptr, &fence));
        const VkQueryPoolCreateInfo queryInfo{
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = 2,
        };
        VK(vkCreateQueryPool(device, &queryInfo, nullptr, &queries));
        createReadback();
    }

    void createReadback() {
        const VkSamplerCreateInfo samplerInfo{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        VK(vkCreateSampler(device, &samplerInfo, nullptr, &sampler));
        const VkDescriptorSetLayoutBinding bindings[] = {
            {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };
        const VkDescriptorSetLayoutCreateInfo setInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .bindingCount = 2,
            .pBindings = bindings,
        };
        VK(vkCreateDescriptorSetLayout(device, &setInfo, nullptr, &setLayout));
        const VkPipelineLayoutCreateInfo layoutInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = 1,
            .pSetLayouts = &setLayout,
        };
        VK(vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout));
        VkShaderModule module;
        const VkShaderModuleCreateInfo code{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = sizeof kReadbackShader,
            .pCode = kReadbackShader,
        };
        VK(vkCreateShaderModule(device, &code, nullptr, &module));
        const VkComputePipelineCreateInfo pipeline{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                      .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                      .module = module,
                      .pName = "main"},
            .layout = layout,
        };
        VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &readback));
        vkDestroyShaderModule(device, module, nullptr);
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        const VkDescriptorPoolCreateInfo poolInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            .maxSets = 1,
            .poolSizeCount = 2,
            .pPoolSizes = sizes,
        };
        VK(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool));
        const VkDescriptorSetAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &setLayout,
        };
        VK(vkAllocateDescriptorSets(device, &allocate, &set));
    }

    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
        }
        std::exit((std::puts("no memory type"), 1));
    }

    void begin() {
        const VkCommandBufferBeginInfo info{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VK(vkBeginCommandBuffer(cmd, &info));
    }

    void submit() {
        VK(vkEndCommandBuffer(cmd));
        const VkSubmitInfo info{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &cmd,
        };
        VK(vkQueueSubmit(queue, 1, &info, fence));
        VK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ull));
        VK(vkResetFences(device, 1, &fence));
    }

    void destroy() {
        vkDestroyDescriptorPool(device, pool, nullptr);
        vkDestroyPipeline(device, readback, nullptr);
        vkDestroyPipelineLayout(device, layout, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        vkDestroySampler(device, sampler, nullptr);
        vkDestroyQueryPool(device, queries, nullptr);
        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, commandPool, nullptr);
        vkDestroyDevice(device, nullptr);
        if (messenger != VK_NULL_HANDLE) {
            reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"))(instance, messenger,
                                                                                    nullptr);
        }
        vkDestroyInstance(instance, nullptr);
    }
};

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint32_t* data = nullptr;

    void create(const Gpu& gpu, VkDeviceSize size, VkBufferUsageFlags usage) {
        const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                      .size = size,
                                      .usage = usage};
        VK(vkCreateBuffer(gpu.device, &info, nullptr, &buffer));
        VkMemoryRequirements need;
        vkGetBufferMemoryRequirements(gpu.device, buffer, &need);
        const VkMemoryAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = need.size,
            .memoryTypeIndex = gpu.memoryType(
                need.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
        };
        VK(vkAllocateMemory(gpu.device, &allocate, nullptr, &memory));
        VK(vkBindBufferMemory(gpu.device, buffer, memory, 0));
        void* mapped;
        VK(vkMapMemory(gpu.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
        data = static_cast<uint32_t*>(mapped);
    }

    void destroy(const Gpu& gpu) {
        vkDestroyBuffer(gpu.device, buffer, nullptr);
        vkFreeMemory(gpu.device, memory, nullptr);
    }
};

// An engine of one frame size with the source image the "capture" is uploaded into.
struct Rig {
    Gpu& gpu;
    int w, h;            // engine size
    int sw, sh;          // source image size
    int cropX, cropY;    // where the picture sits inside the source
    FrameGen engine;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory imageMemory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    Buffer upload, download;
    double ingestMs = 0, generateMs = 0;

    Rig(Gpu& g, int width, int height, int padX = 0, int padY = 0, int generated = 1)
        : gpu(g), w(width), h(height), sw(width + padX * 2), sh(height + padY * 2), cropX(padX), cropY(padY) {
        std::string error;
        if (!engine.init({gpu.device, gpu.memory}, w, h, error, generated)) {
            std::printf("init %dx%d failed: %s\n", w, h, error.c_str());
            std::exit(1);
        }
        const VkImageCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = {static_cast<uint32_t>(sw), static_cast<uint32_t>(sh), 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        };
        VK(vkCreateImage(gpu.device, &info, nullptr, &image));
        VkMemoryRequirements need;
        vkGetImageMemoryRequirements(gpu.device, image, &need);
        const VkMemoryAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = need.size,
            .memoryTypeIndex = gpu.memoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };
        VK(vkAllocateMemory(gpu.device, &allocate, nullptr, &imageMemory));
        VK(vkBindImageMemory(gpu.device, image, imageMemory, 0));
        const VkImageViewCreateInfo viewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        VK(vkCreateImageView(gpu.device, &viewInfo, nullptr, &view));
        upload.create(gpu, static_cast<VkDeviceSize>(sw) * sh * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        download.create(gpu, static_cast<VkDeviceSize>(w) * h * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    }

    ~Rig() {
        vkDeviceWaitIdle(gpu.device);
        engine.destroy();
        vkDestroyImageView(gpu.device, view, nullptr);
        vkDestroyImage(gpu.device, image, nullptr);
        vkFreeMemory(gpu.device, imageMemory, nullptr);
        upload.destroy(gpu);
        download.destroy(gpu);
    }

    void imageBarrier(VkPipelineStageFlags from, VkPipelineStageFlags to, VkAccessFlags srcAccess,
                      VkAccessFlags dstAccess, VkImageLayout oldLayout, VkImageLayout newLayout) {
        const VkImageMemoryBarrier b{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = srcAccess,
            .dstAccessMask = dstAccess,
            .oldLayout = oldLayout,
            .newLayout = newLayout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        vkCmdPipelineBarrier(gpu.cmd, from, to, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    double timed(const std::function<void()>& record) {
        gpu.begin();
        vkCmdResetQueryPool(gpu.cmd, gpu.queries, 0, 2);
        vkCmdWriteTimestamp(gpu.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, gpu.queries, 0);
        record();
        vkCmdWriteTimestamp(gpu.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, gpu.queries, 1);
        gpu.submit();
        uint64_t ticks[2];
        VK(vkGetQueryPoolResults(gpu.device, gpu.queries, 0, 2, sizeof ticks, ticks, sizeof ticks[0],
                                 VK_QUERY_RESULT_64_BIT));
        return static_cast<double>(ticks[1] - ticks[0]) * gpu.timestampPeriod / 1e6;
    }

    void ingest(const Picture& picture) {
        for (int y = 0; y < sh; ++y) {
            for (int x = 0; x < sw; ++x) {
                const bool in = x >= cropX && x < cropX + w && y >= cropY && y < cropY + h;
                // Padding is magenta so that any of it leaking into the result shows.
                upload.data[static_cast<size_t>(y) * sw + x] =
                    in ? picture[static_cast<size_t>(y - cropY) * w + (x - cropX)] : 0xffff00ffu;
            }
        }
        gpu.begin();
        imageBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkBufferImageCopy copy{
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {static_cast<uint32_t>(sw), static_cast<uint32_t>(sh), 1},
        };
        vkCmdCopyBufferToImage(gpu.cmd, upload.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &copy);
        imageBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        gpu.submit();
        const float uv[4] = {static_cast<float>(cropX) / sw, static_cast<float>(cropY) / sh,
                             static_cast<float>(w) / sw, static_cast<float>(h) / sh};
        ingestMs = timed([&] {
            engine.recordIngest(gpu.cmd, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, uv);
        });
    }

    void generate() {
        generateMs = timed([&] { engine.recordGenerate(gpu.cmd); });
    }

    void generate(const float* phases, int count) {
        generateMs = timed([&] { engine.recordGenerate(gpu.cmd, phases, count); });
    }

    Picture read(VkImageView source) {
        const VkDescriptorImageInfo texture{gpu.sampler, source, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorBufferInfo buffer{download.buffer, 0, VK_WHOLE_SIZE};
        const VkWriteDescriptorSet writes[] = {
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
             .dstSet = gpu.set,
             .dstBinding = 0,
             .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
             .pImageInfo = &texture},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
             .dstSet = gpu.set,
             .dstBinding = 1,
             .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
             .pBufferInfo = &buffer},
        };
        vkUpdateDescriptorSets(gpu.device, 2, writes, 0, nullptr);
        gpu.begin();
        vkCmdBindPipeline(gpu.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gpu.readback);
        vkCmdBindDescriptorSets(gpu.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, gpu.layout, 0, 1, &gpu.set, 0,
                                nullptr);
        vkCmdDispatch(gpu.cmd, (w + 7) / 8, (h + 7) / 8, 1);
        const VkMemoryBarrier toHost{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                     .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                     .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(gpu.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                             1, &toHost, 0, nullptr, 0, nullptr);
        gpu.submit();
        return Picture(download.data, download.data + static_cast<size_t>(w) * h);
    }
};

// Cases

struct Result {
    Picture previous, current, truth, generated;
};

Result run(Rig& rig, const Scene& scene) {
    Result r;
    r.previous = render(scene, 0.0f, rig.w, rig.h);
    r.current = render(scene, 1.0f, rig.w, rig.h);
    r.truth = render(scene, 0.5f, rig.w, rig.h);
    rig.ingest(r.previous);
    rig.ingest(r.current);
    rig.generate();
    r.generated = rig.read(rig.engine.generated());
    return r;
}

// PSNR of the result against the two trivial ways to fill the gap.
void judge(const std::string& name, const Result& r, int w, const std::function<bool(int, int)>& use,
           double overAverage, double overRepeat) {
    const double generated = psnr(r.generated, r.truth, w, use);
    const double mean = psnr(average(r.previous, r.current), r.truth, w, use);
    const double repeat =
        std::max(psnr(r.previous, r.truth, w, use), psnr(r.current, r.truth, w, use));
    std::printf("  %-34s generated %6.2f   average %6.2f   repeat %6.2f dB\n", name.c_str(), generated,
                mean, repeat);
    expect(generated >= mean + overAverage, name + ": not far enough above averaging");
    expect(generated >= repeat + overRepeat, name + ": not far enough above repeating");
}

void saveAll(const std::string& name, const Result& r, int w, int h) {
    save(name + "_prev", r.previous, w, h);
    save(name + "_cur", r.current, w, h);
    save(name + "_truth", r.truth, w, h);
    save(name + "_gen", r.generated, w, h);
    Picture error(r.truth.size());
    for (size_t i = 0; i < error.size(); ++i) {
        uint32_t v = 0xff000000u;
        for (int shift = 0; shift < 24; shift += 8) {
            const int d = std::abs(static_cast<int>((r.generated[i] >> shift) & 255) -
                                   static_cast<int>((r.truth[i] >> shift) & 255));
            v |= static_cast<uint32_t>(std::min(255, d * 4)) << shift;
        }
        error[i] = v;
    }
    save(name + "_error4x", error, w, h);
}

void flags(const std::string& name, Rig& rig, bool duplicate, bool cut) {
    const bool d = rig.engine.duplicate();
    const bool c = rig.engine.sceneCut();
    std::printf("  %-34s duplicate %d (want %d)   sceneCut %d (want %d)\n", name.c_str(), d, duplicate,
                c, cut);
    expect(d == duplicate, name + ": duplicate()");
    expect(c == cut, name + ": sceneCut()");
}

const auto kAll = [](int, int) { return true; };

void motionCases(Rig& rig, const World& world) {
    const int w = rig.w, h = rig.h;
    const auto border = [w, h](int x, int y) { return x < 64 || y < 64 || x >= w - 64 || y >= h - 64; };
    const struct {
        const char* name;
        float dx, dy;
    } pans[] = {{"pan8", 8, 0}, {"pan24", 24, 0}, {"pan60", 60, 0}, {"diagonal", 22, 14}};
    for (const auto& p : pans) {
        const Result r = run(rig, pan(world, p.dx, p.dy));
        judge(p.name, r, w, kAll, 3, 3);
        judge(std::string(p.name) + " (64 px border)", r, w, border, 3, 3);
        flags(p.name, rig, false, false);
        saveAll(p.name, r, w, h);
    }

    const Scene zoom = [&world, w, h](float t, int x, int y) {
        const float scale = 1.0f + 0.03f * t;
        return world.at(600 + w * 0.5f + (x + 0.5f - w * 0.5f) / scale,
                        300 + h * 0.5f + (y + 0.5f - h * 0.5f) / scale);
    };
    const Result zoomed = run(rig, zoom);
    judge("zoom 3%", zoomed, w, kAll, 3, 3);
    flags("zoom 3%", rig, false, false);
    saveAll("zoom", zoomed, w, h);
}

// A textured rounded box, moving on its own over the panning background.
void objectCase(Rig& rig, const World& world, const World& skin, const char* name, float camX, float camY,
                float objX, float objY) {
    const int w = rig.w, h = rig.h;
    const float halfW = 90, halfH = 110;
    const float startX = w * 0.5f - objX * 0.5f, startY = h * 0.5f - objY * 0.5f;
    const Scene behind = pan(world, camX, camY);
    const Scene scene = [&](float t, int x, int y) {
        const float lx = x - (startX + objX * t), ly = y - (startY + objY * t);
        const float qx = std::max(std::abs(lx) - (halfW - 30), 0.0f);
        const float qy = std::max(std::abs(ly) - (halfH - 30), 0.0f);
        const float cover = std::clamp(30.5f - std::sqrt(qx * qx + qy * qy), 0.0f, 1.0f);
        const Color back = behind(t, x, y);
        if (cover <= 0) return back;
        Color c = skin.at(lx + 900, ly + 900);
        c = {0.25f + 0.75f * c.g, 0.6f * c.b, 0.2f + 0.5f * c.r};
        return mix(back, c, cover);
    };
    const Result r = run(rig, scene);
    const Area area{static_cast<int>(w * 0.5f - std::abs(objX) * 0.5f - halfW - 32),
                    static_cast<int>(h * 0.5f - std::abs(objY) * 0.5f - halfH - 32),
                    static_cast<int>(w * 0.5f + std::abs(objX) * 0.5f + halfW + 32),
                    static_cast<int>(h * 0.5f + std::abs(objY) * 0.5f + halfH + 32)};
    judge(name, r, w, kAll, 3, 3);
    judge(std::string(name) + " (around object)", r, w,
          [area](int x, int y) { return x >= area.x0 && x < area.x1 && y >= area.y0 && y < area.y1; }, 3, 3);
    flags(name, rig, false, false);
    saveAll(name, r, w, h);
}

// Text-like strokes, an opaque box and a translucent panel over a panning background.
void uiCase(Rig& rig, const World& world) {
    const int w = rig.w, h = rig.h;
    std::vector<uint8_t> ui(static_cast<size_t>(w) * h);  // 1 opaque, 2 translucent
    const auto fill = [&](int x0, int y0, int width, int height, uint8_t kind) {
        for (int y = y0; y < y0 + height; ++y) {
            for (int x = x0; x < x0 + width; ++x) ui[static_cast<size_t>(y) * w + x] = kind;
        }
    };
    fill(40, 40, 420, 110, 2);
    fill(w - 300, h - 200, 240, 140, 1);
    for (int line = 0; line < 3; ++line) {
        for (int glyph = 0; glyph < 18; ++glyph) {  // 3 px strokes on a 12x18 grid
            const int x = 60 + glyph * 14, y = 55 + line * 30;
            const uint32_t bits = hash(glyph, line, 7);
            fill(x, y, 3, 18, 1);
            if (bits & 1) fill(x, y, 10, 3, 1);
            if (bits & 2) fill(x, y + 8, 10, 3, 1);
            if (bits & 4) fill(x, y + 15, 10, 3, 1);
            if (bits & 8) fill(x + 7, y, 3, 10, 1);
        }
    }
    for (int k = 0; k < 8; ++k) fill(w / 2 - 200 + k * 55, h - 90, 40, 40, 1);
    fill(w / 2 - 12, h / 2 - 1, 24, 2, 1);  // crosshair
    fill(w / 2 - 1, h / 2 - 12, 2, 24, 1);

    const Scene behind = pan(world, 24, 6);
    const Scene scene = [&](float t, int x, int y) {
        const uint8_t kind = ui[static_cast<size_t>(y) * w + x];
        if (kind == 1) return ((x / 7 + y / 5) % 3 == 0) ? Color{1, 0.9f, 0.3f} : Color{0.95f, 0.95f, 0.95f};
        const Color back = behind(t, x, y);
        return kind == 2 ? mix(back, Color{0.05f, 0.08f, 0.2f}, 0.55f) : back;
    };
    const Result r = run(rig, scene);
    int worst = 0;
    size_t wrong = 0;
    for (size_t i = 0; i < ui.size(); ++i) {
        if (ui[i] != 1) continue;
        for (int shift = 0; shift < 24; shift += 8) {
            const int d = std::abs(static_cast<int>((r.generated[i] >> shift) & 255) -
                                   static_cast<int>((r.current[i] >> shift) & 255));
            worst = std::max(worst, d);
            if (d > 1) ++wrong;
        }
    }
    std::printf("  opaque UI: worst difference %d/255, %zu channels above 1\n", worst, wrong);
    expect(worst <= 1, "opaque UI is not identical to the source");
    judge("static UI over pan", r, w, kAll, 3, 3);
    judge("static UI: translucent panel", r, w,
          [&](int x, int y) { return ui[static_cast<size_t>(y) * w + x] == 2; }, 3, 3);
    // Background within 40 px of the HUD boxes, where the overlay can be dragged along.
    judge("static UI: background next to it", r, w,
          [&](int x, int y) {
              if (ui[static_cast<size_t>(y) * w + x] != 0) return false;
              const bool box = x >= w - 340 && y >= h - 240;
              const bool panel = x < 500 && y < 190;
              const bool row = x >= w / 2 - 240 && x < w / 2 + 265 && y >= h - 130;
              return box || panel || row;
          },
          3, 3);
    flags("static UI over pan", rig, false, false);
    saveAll("ui", r, w, h);
}

// Times other than the middle, several in one call. The rig makes three.
void phaseCases(Rig& rig, const World& world) {
    const int w = rig.w, h = rig.h;
    const float phases[3] = {0.25f, 0.5f, 0.75f};
    const struct {
        const char* name;
        float dx, dy;
    } pans[] = {{"pan24", 24, 0}, {"pan60", 60, 0}, {"diagonal", 22, 14}};
    for (const auto& p : pans) {
        const Scene scene = pan(world, p.dx, p.dy);
        const Picture previous = render(scene, 0, w, h), current = render(scene, 1, w, h);
        rig.ingest(previous);
        rig.ingest(current);
        rig.generate(phases, 3);
        Picture together[3];
        for (int i = 0; i < 3; ++i) together[i] = rig.read(rig.engine.generated(i));
        flags(std::string(p.name) + ", three phases", rig, false, false);
        for (int i = 0; i < 3; ++i) {
            const Picture truth = render(scene, phases[i], w, h);
            const Picture& nearest = phases[i] < 0.5f ? previous : current;
            const double generated = psnr(together[i], truth, w, kAll);
            const double repeat = psnr(nearest, truth, w, kAll);
            const std::string name = std::string(p.name) + " at " + std::to_string(phases[i]).substr(0, 4);
            std::printf("  %-34s generated %6.2f   repeat nearest %6.2f dB\n", name.c_str(), generated,
                        repeat);
            expect(generated >= repeat + 6, name + ": not far enough above repeating");
            save(std::string(p.name) + "_at" + std::to_string(i), together[i], w, h);
            rig.generate(&phases[i], 1);
            expect(rig.read(rig.engine.generated()) == together[i],
                   name + ": differs from the same phase made alone");
        }
    }
}

void flagCases(Rig& rig, const World& world, const World& other) {
    const int w = rig.w, h = rig.h;
    run(rig, pan(world, 0, 0));
    flags("same frame twice", rig, true, false);

    const Scene cut = [&](float t, int x, int y) {
        return t < 0.75f ? world.at(x + 200, y + 200) : other.at(x + 700, y + 500);
    };
    run(rig, cut);
    flags("scene cut", rig, false, true);

    const Result fast = run(rig, pan(world, 90, 36));
    flags("fast pan (90, 36)", rig, false, false);
    std::printf("  %-34s generated %6.2f   average %6.2f dB (not a target)\n", "fast pan (90, 36)",
                psnr(fast.generated, fast.truth, w, kAll),
                psnr(average(fast.previous, fast.current), fast.truth, w, kAll));

    const Scene tiny = [&](float t, int x, int y) {
        const int left = w / 2 + static_cast<int>(8 * t), top = h / 3;
        if (x >= left && x < left + 6 && y >= top && y < top + 6) return Color{1, 1, 1};
        return world.at(x + 200, y + 200);
    };
    const Result moved = run(rig, tiny);
    flags("tiny object, still background", rig, false, false);
    save("tiny_gen", moved.generated, w, h);

    // A fast object over a still background: at some middle frame pixels both real frames show
    // background, and unchanged pixels are copied.
    const Scene fly = [&](float t, int x, int y) {
        const float left = w * 0.4f + 120 * t, top = h * 0.4f;
        if (x >= left && x < left + 40 && y >= top && y < top + 40) return Color{1, 0.2f, 0.1f};
        return world.at(x + 200, y + 200);
    };
    const Result flown = run(rig, fly);
    const auto lane = [w, h](int x, int y) {
        return y >= h * 0.4f - 8 && y < h * 0.4f + 48 && x >= w * 0.4f - 8 && x < w * 0.4f + 168;
    };
    std::printf("  %-34s generated %6.2f   average %6.2f dB (known limit, not a target)\n",
                "40 px object jumping 120 px", psnr(flown.generated, flown.truth, w, lane),
                psnr(average(flown.previous, flown.current), flown.truth, w, lane));
    saveAll("jump", flown, w, h);
}

}  // namespace

#ifndef ENGINE_TEST_NO_MAIN  // engine_bench.cpp brings its own
// Arguments: a folder for the pictures (or "-"), then the groups to run, out of motion, object, ui,
// flags, time, phase, odd, small, crop. Running them one at a time keeps a phone cool.
int main(int argc, char** argv) {
    const auto started = std::chrono::steady_clock::now();
    if (argc > 1 && std::strcmp(argv[1], "-") != 0) imageFolder = argv[1];
    const auto wanted = [argc, argv](const char* group) {
        for (int i = 2; i < argc; ++i) {
            if (std::strcmp(argv[i], group) == 0) return true;
        }
        return argc <= 2;
    };
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Gpu gpu;
    gpu.create();
    const World world(1), other(5001), skin(9001);

    if (wanted("motion") || wanted("object") || wanted("ui") || wanted("flags") || wanted("time")) {
        std::printf("1560x720\n");
        Rig rig(gpu, 1560, 720);
        if (wanted("motion")) motionCases(rig, world);
        if (wanted("object")) {
            objectCase(rig, world, skin, "object", 16, 4, -24, 6);
            objectCase(rig, world, skin, "object_fast", -20, 0, 40, -16);
            objectCase(rig, world, skin, "object_still_bg", 0, 0, 28, 10);
        }
        if (wanted("ui")) uiCase(rig, world);
        if (wanted("flags")) flagCases(rig, world, other);

        std::vector<double> ingest, generate;
        const Scene scene = pan(world, 24, 4);
        const Picture a = render(scene, 0, rig.w, rig.h), b = render(scene, 1, rig.w, rig.h);
        for (int i = 0; wanted("time") && i < 10; ++i) {
            rig.ingest(i % 2 ? a : b);
            rig.generate();
            ingest.push_back(rig.ingestMs);
            generate.push_back(rig.generateMs);
        }
        if (!ingest.empty()) {
            std::sort(ingest.begin(), ingest.end());
            std::sort(generate.begin(), generate.end());
            std::printf("  GPU time on this GPU (median): ingest %.2f ms, generate %.2f ms\n", ingest[5],
                        generate[5]);
        }
    }

    if (wanted("phase")) {
        std::printf("1560x720, other times\n");
        Rig rig(gpu, 1560, 720, 0, 0, 3);
        phaseCases(rig, world);
    }

    if (wanted("odd")) {
        std::printf("721x1561\n");
        Rig rig(gpu, 721, 1561);
        const Result r = run(rig, pan(world, 24, 14));
        judge("odd size, pan (24, 14)", r, rig.w, kAll, 3, 3);
        const int w = rig.w, h = rig.h;
        judge("odd size, 16 px border", r, w,
              [w, h](int x, int y) { return x < 16 || y < 16 || x >= w - 16 || y >= h - 16; }, 3, 3);
        flags("odd size", rig, false, false);
        expect(rig.read(rig.engine.latest()) == r.current, "latest() differs from the source");
        expect(rig.read(rig.engine.previous()) == r.previous, "previous() differs from the source");
        saveAll("odd", r, w, h);
    }

    if (wanted("small")) {  // the lighter settings of the app
        for (const int height : {432, 360}) {
            const int width = height * 13 / 6;
            std::printf("%dx%d\n", width, height);
            Rig rig(gpu, width, height);
            const Result r = run(rig, pan(world, 12, 6));
            judge("small size, pan (12, 6)", r, rig.w, kAll, 3, 3);
            flags("small size", rig, false, false);
            expect(rig.read(rig.engine.latest()) == r.current, "small: latest() differs");
        }
    }

    if (wanted("crop")) {
        std::printf("1560x720 cropped out of a 1608x752 image\n");
        Rig rig(gpu, 1560, 720, 24, 16);
        rig.ingest(render(pan(world, 0, 0), 0, rig.w, rig.h));
        rig.generate();
        const Picture first = render(pan(world, 0, 0), 0, rig.w, rig.h);
        expect(rig.read(rig.engine.previous()) == first, "first frame: previous() is not the frame");
        expect(rig.read(rig.engine.generated()) == first, "first frame: generated() is not the frame");
        const Result r = run(rig, pan(world, 32, -12));
        judge("crop, pan (32, -12)", r, rig.w, kAll, 3, 3);
        expect(rig.read(rig.engine.latest()) == r.current, "crop: latest() differs from the picture");
        saveAll("crop", r, rig.w, rig.h);
    }

    gpu.destroy();
    expect(validationMessages == 0, "validation messages: " + std::to_string(validationMessages));
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("%.1f s\n", seconds);
    if (failures > 0) {
        std::printf("engine_test: %d FAILED\n", failures);
        return 1;
    }
    std::puts("engine_test: ok");
    return 0;
}
#endif
