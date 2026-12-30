#include "mirror.h"

#include <android/sync.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <utility>

#include "stats.h"
#include "vk_util.h"

namespace {

const uint32_t kVertexShader[] =
#include "fullscreen.vert.inc"
    ;
const uint32_t kFragmentShader[] =
#include "blit.frag.inc"
    ;

constexpr float kDoubledPanelHz = 120.0f;
constexpr uint64_t kAcquireTimeoutNs = 500'000'000;
// Locked: an image frees once a step (25 ms at 40 fps). A longer wait only delays the next frame.
constexpr uint64_t kLockAcquireTimeoutNs = 30'000'000;
constexpr int kImagesPerReader = 4;
constexpr size_t kMaxImports = 16;
constexpr int kReadbackSide = 64;
constexpr auto kRedrawInterval = std::chrono::milliseconds(33);
constexpr const char* kCapturedMessage = "whole_screen";  // translated by the app

struct Push {
    float rotation[4];
    float scale[2];
    float uvOffset[2];
    float uvScale[2];
};


// Replaces AImageReader_acquireLatestImageAsync: when that skips an image, it closes the returned
// fence descriptor twice and Android aborts the process.
// Returns nullptr when nothing is queued. The caller owns the image and the fence (-1: none).
AImage* acquireNewest(AImageReader* reader, int& fence, uint32_t& acquired, media_status_t& failure,
                      std::vector<int64_t>* timestamps = nullptr) {
    AImage* newest = nullptr;
    fence = -1;
    for (;;) {
        AImage* next = nullptr;
        int nextFence = -1;
        const media_status_t status = AImageReader_acquireNextImageAsync(reader, &next, &nextFence);
        if (status != AMEDIA_OK) {
            if (status != AMEDIA_IMGREADER_NO_BUFFER_AVAILABLE) failure = status;
            return newest;
        }
        ++acquired;
        if (newest != nullptr) AImage_deleteAsync(newest, fence);
        int64_t timestamp = 0;
        if (timestamps != nullptr && AImage_getTimestamp(next, &timestamp) == AMEDIA_OK) {
            timestamps->push_back(timestamp);
        }
        newest = next;
        fence = nextFence;
    }
}

// When a signalled fence was signalled, on the monotonic clock. 0: not known.
int64_t signalTime(int fence) {
    struct sync_file_info* info = sync_file_info(fence);
    if (info == nullptr) return 0;
    int64_t time = 0;
    const sync_fence_info* fences = sync_get_fence_info(info);
    for (uint32_t i = 0; i < info->num_fences; ++i) {
        time = std::max(time, static_cast<int64_t>(fences[i].timestamp_ns));
    }
    sync_file_info_free(info);
    return time;
}

// The dot that tells whether frames are generated, in pixels of the captured picture.
constexpr int kDotSize = 14;
constexpr int kDotInsetX = 36;  // clear of the rounded corners
constexpr int kDotInsetY = 24;
// The frame rates next to it: game/shown.
constexpr int kFpsHeight = 22;
constexpr int kFpsGap = 14;
constexpr int kFpsPadding = 5;
constexpr int64_t kFpsUpdateNs = 500'000'000;

}  // namespace

// Called on the caller's thread.

Mirror::Mirror(std::function<void(const std::string&)> onError, std::function<void()> onStall,
               std::function<void()> onThreadExit)
    : onError_(std::move(onError)),
      onStall_(std::move(onStall)),
      onThreadExit_(std::move(onThreadExit)) {}

Mirror::~Mirror() { stop(); }

void Mirror::onImageAvailable(void* context, AImageReader* reader) {
    auto* self = static_cast<Mirror*>(context);
    {
        std::lock_guard lock(self->mutex_);
        self->imagePending_ = true;
        self->arrived_ = monotonicNs();
        ++self->report_.framesCaptured;
        if (self->overlayUp_) {
            ++self->capturedVisible_;
            const auto found = self->announced_.find(reader);
            if (found != self->announced_.end()) ++found->second;
        }
    }
    self->wake_.notify_one();
}

Mirror::Reader Mirror::makeReader(int width, int height) {
    Reader reader{nullptr, width, height};
    media_status_t status = AImageReader_newWithUsage(
        width, height, AIMAGE_FORMAT_RGBA_8888, AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE,
        kImagesPerReader, &reader.handle);
    if (status == AMEDIA_OK) {
        {
            std::lock_guard lock(mutex_);
            announced_[reader.handle] = 0;  // before the listener can count
        }
        AImageReader_ImageListener listener{this, &Mirror::onImageAvailable};
        status = AImageReader_setImageListener(reader.handle, &listener);
    }
    if (status != AMEDIA_OK) {
        if (reader.handle != nullptr) AImageReader_delete(reader.handle);
        reader.handle = nullptr;
        std::lock_guard lock(mutex_);
        error_ = "ImageReader failed: " + std::to_string(status);
    }
    return reader;
}

ANativeWindow* Mirror::start(int width, int height, const LoadSettings& load, Mode mode, bool info,
                             int lockFps) {
    mode_ = mode;
    info_ = info;
    lockFps_ = mode == Mode::FrameGen ? lockFps : 0;
    load_ = mode == Mode::Mirror ? load : LoadSettings();
    {
        std::lock_guard lock(mutex_);
        report_.loadTargetMs = load_.targetMs;
        if (load_.iterations > 0) report_.loadIdleMs = load_.idleMs;
    }
    const Reader reader = makeReader(width, height);
    if (reader.handle == nullptr) return nullptr;
    ANativeWindow* window = nullptr;
    if (AImageReader_getWindow(reader.handle, &window) != AMEDIA_OK) {
        AImageReader_delete(reader.handle);
        std::lock_guard lock(mutex_);
        error_ = "ImageReader has no window.";
        return nullptr;
    }
    {
        std::lock_guard lock(mutex_);
        pendingReaders_.push_back(reader);
        report_.width = width;
        report_.height = height;
    }
    thread_ = std::thread([this] { run(); });
    std::unique_lock lock(mutex_);
    done_.wait(lock, [this] { return init_ != 0; });
    return init_ > 0 ? window : nullptr;
}

ANativeWindow* Mirror::resize(int width, int height) {
    const Reader reader = makeReader(width, height);
    if (reader.handle == nullptr) return nullptr;
    ANativeWindow* window = nullptr;
    if (AImageReader_getWindow(reader.handle, &window) != AMEDIA_OK) {
        AImageReader_delete(reader.handle);
        std::lock_guard lock(mutex_);
        error_ = "ImageReader has no window.";
        return nullptr;
    }
    {
        std::lock_guard lock(mutex_);
        pendingReaders_.push_back(reader);
        report_.width = width;
        report_.height = height;
    }
    wake_.notify_one();
    return window;
}

void Mirror::setOverlay(ANativeWindow* window) {
    const bool wait = window == nullptr && std::this_thread::get_id() != thread_.get_id();
    ANativeWindow* superseded = nullptr;
    std::unique_lock lock(mutex_);
    if (!thread_.joinable() || stop_ || exited_) {
        lock.unlock();
        if (window != nullptr) ANativeWindow_release(window);
        return;
    }
    if (overlayChanged_) superseded = pendingWindow_;
    pendingWindow_ = window;
    overlayChanged_ = true;
    const uint64_t request = ++overlayRequest_;
    wake_.notify_one();
    if (wait) done_.wait(lock, [&] { return overlayApplied_ >= request || exited_; });
    lock.unlock();
    if (superseded != nullptr) ANativeWindow_release(superseded);
}

std::string Mirror::error() {
    std::lock_guard lock(mutex_);
    return error_;
}

std::string Mirror::summary() {
    std::unique_lock lock(mutex_);
    Report report = report_;
    const bool timed = !timingSamples_.empty();
    const std::vector<double> samples = timed ? timingSamples_.values() : queueSamples_.values();
    report.latencySource = timed ? "display_timing" : "queue_present";
    report.invalidLatencySamples = timed ? timingInvalid_ : queueInvalid_;
    report.framesDropped = capturedVisible_ > report.framesPresented
                               ? capturedVisible_ - report.framesPresented
                               : 0;
    const std::vector<double> load = loadSamples_.values();
    const std::vector<double> draw = drawSamples_.values();
    const std::vector<double> interval = intervalSamples_.values();
    const FrameStats stats = mode_ != Mode::Mirror ? stats_ : FrameStats();
    lock.unlock();
    if (mode_ != Mode::Mirror) report.framegen = generatorReport(stats);
    report.loadMedianMs = percentile(load, 50);
    report.loadP95Ms = percentile(load, 95);
    report.drawGpuMedianMs = percentile(draw, 50);
    report.captureIntervalMedianMs = percentile(interval, 50);
    report.latencyMedianMs = percentile(samples, 50);
    report.latencyP95Ms = percentile(samples, 95);
    return toJson(report);
}

void Mirror::stop() {
    if (!thread_.joinable()) return;
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_one();
    thread_.join();
}

// Called on the render thread.

void Mirror::run() {
    std::string error;
    const bool ready = initVulkan(error) && (load_.iterations == 0 || prepareLoad(error));
    {
        std::lock_guard lock(mutex_);
        init_ = ready ? 1 : -1;
        if (!ready) error_ = error;
        report_.gpuName = vk_.gpuName;
        report_.apiVersion = vk_.apiVersion;
        report_.float16 = vk_.float16;
        report_.globalPriority = vk_.highPriority;
    }
    done_.notify_all();
    if (!ready) LOGE("%s", error.c_str());

    while (ready) {
        std::vector<Reader> readers;
        ANativeWindow* window = nullptr;
        bool overlay = false;
        bool image = false;
        bool stopping = false;
        uint64_t request = 0;
        // Only a retry, the marker or a planned present needs a timer.
        const bool retry = !dead_ && window_ != nullptr &&
                           (((needRedraw_ || markerPending_) && held_.image != nullptr) ||
                            (needRedraw_ && generating() && generatorCanRedraw()));
        const int64_t due = generatorDue();
        const int64_t stall = watch_.due();
        {
            std::unique_lock lock(mutex_);
            const auto pending = [this] {
                return stop_ || overlayChanged_ || imagePending_ || !pendingReaders_.empty();
            };
            std::chrono::nanoseconds timeout = kRedrawInterval;
            if (due != 0) {
                const std::chrono::nanoseconds left(std::max<int64_t>(0, due - monotonicNs()));
                timeout = retry ? std::min(timeout, left) : left;
            }
            if (stall != 0) {
                const std::chrono::nanoseconds left(std::max<int64_t>(0, stall - monotonicNs()));
                timeout = retry || due != 0 ? std::min(timeout, left) : left;
            }
            if (retry || due != 0 || stall != 0) {
                wake_.wait_for(lock, timeout, pending);
            } else {
                wake_.wait(lock, pending);
            }
            stopping = stop_;
            overlay = std::exchange(overlayChanged_, false);
            window = std::exchange(pendingWindow_, nullptr);
            request = overlayRequest_;
            readers.swap(pendingReaders_);
            image = std::exchange(imagePending_, false);
        }
        for (const Reader& reader : readers) adoptReader(reader);
        if (overlay) {
            applyOverlay(window);
            {
                std::lock_guard lock(mutex_);
                overlayApplied_ = request;
            }
            done_.notify_all();
        }
        if (stopping) break;
        if (image || !readers.empty()) drain();
        if (!dead_ && window_ != nullptr) {
            if (generating()) runGenerator();
            // Also right after the engine gave up on a frame it had not released.
            if (!dead_ && !generating() && held_.image != nullptr &&
                (held_.fresh || needRedraw_ || markerPending_)) {
                render();
            }
        }
        if (watch_.watching()) checkStall();  // after the frames of this round have had their turn
    }

    destroyVulkan();
    {
        // Anything handed over after the last wake-up.
        std::unique_lock lock(mutex_);
        std::vector<Reader> readers;
        readers.swap(pendingReaders_);
        ANativeWindow* window = std::exchange(pendingWindow_, nullptr);
        overlayChanged_ = false;
        lock.unlock();
        for (Reader& reader : readers) retireReader(reader);
        if (window != nullptr) ANativeWindow_release(window);
    }
    {
        std::lock_guard lock(mutex_);
        exited_ = true;
    }
    done_.notify_all();
    onThreadExit_();
}

bool Mirror::initVulkan(std::string& error) {
    // Only frame generation needs the priority; plain mirroring stays comparable to earlier runs.
    if (!vk_.init(error, mode_ != Mode::Mirror)) return false;
    const VkDevice device = vk_.device;
    bool ok = true;
    const auto must = [&ok](VkResult r) { ok = ok && r == VK_SUCCESS; };

    const VkSamplerCreateInfo sampler{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    must(vkCreateSampler(device, &sampler, nullptr, &sampler_));

    const VkDescriptorSetLayoutBinding binding{
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    const VkDescriptorSetLayoutCreateInfo setLayout{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    must(vkCreateDescriptorSetLayout(device, &setLayout, nullptr, &setLayout_));
    const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Push)};
    const VkPipelineLayoutCreateInfo pipelineLayout{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &setLayout_,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    };
    must(vkCreatePipelineLayout(device, &pipelineLayout, nullptr, &pipelineLayout_));
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kDrawSlots};
    const VkDescriptorPoolCreateInfo pool{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = kDrawSlots,
        .poolSizeCount = 1,
        .pPoolSizes = &size,
    };
    must(vkCreateDescriptorPool(device, &pool, nullptr, &descriptorPool_));

    const VkCommandPoolCreateInfo commandPool{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = vk_.family,
    };
    must(vkCreateCommandPool(device, &commandPool, nullptr, &commandPool_));
    for (DrawSlot& slot : draws_) {
        if (!ok) break;
        const VkDescriptorSetAllocateInfo set{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = descriptorPool_,
            .descriptorSetCount = 1,
            .pSetLayouts = &setLayout_,
        };
        must(vkAllocateDescriptorSets(device, &set, &slot.set));
        const VkCommandBufferAllocateInfo command{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = commandPool_,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        must(vkAllocateCommandBuffers(device, &command, &slot.command));
        const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        must(vkCreateFence(device, &fence, nullptr, &slot.fence));
        const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        must(vkCreateSemaphore(device, &semaphore, nullptr, &slot.acquired));
        ok = ok && slot.timer.create(device);
    }

    const VkBufferCreateInfo buffer{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = kReadbackSide * kReadbackSide * 4,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    must(vkCreateBuffer(device, &buffer, nullptr, &readback_));
    if (ok) {
        VkMemoryRequirements requirements;
        vkGetBufferMemoryRequirements(device, readback_, &requirements);
        const VkMemoryAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = requirements.size,
            .memoryTypeIndex = vk_.memoryType(
                requirements.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
        };
        must(vkAllocateMemory(device, &allocate, nullptr, &readbackMemory_));
        if (ok) must(vkBindBufferMemory(device, readback_, readbackMemory_, 0));
        if (ok) must(vkMapMemory(device, readbackMemory_, 0, VK_WHOLE_SIZE, 0, &readbackData_));
    }
    ok = ok && (mode_ == Mode::Mirror || initGenerator());
    if (!ok) {
        error = "Vulkan: could not create the render objects.";  // run() cleans up
    }
    return ok;
}

// Retires both readers too. Also cleans up a partly initialised renderer.
void Mirror::destroyVulkan() {
    const VkDevice device = vk_.device;
    destroyOverlay();
    if (device != VK_NULL_HANDLE) waitIdle();  // what follows looks at hung_
    releaseHeld();
    retireReader(previous_);
    retireReader(current_);
    for (auto& [id, import] : imports_) destroyImport(import);
    imports_.clear();
    if (hung_) return;  // the device too: destroying it would wait for the GPU
    burn_.destroy(device);
    if (device != VK_NULL_HANDLE) {
        destroyGenerator();
        for (DrawSlot& slot : draws_) {
            slot.timer.destroy(device);
            vkDestroySemaphore(device, slot.acquired, nullptr);
            vkDestroyFence(device, slot.fence, nullptr);
            slot = DrawSlot();
        }
        vkDestroyBuffer(device, readback_, nullptr);
        vkFreeMemory(device, readbackMemory_, nullptr);
        vkDestroyCommandPool(device, commandPool_, nullptr);
        vkDestroyDescriptorPool(device, descriptorPool_, nullptr);
        vkDestroyPipelineLayout(device, pipelineLayout_, nullptr);
        vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
        vkDestroySampler(device, sampler_, nullptr);
    }
    vk_.destroy();
}

bool Mirror::prepareLoad(std::string& error) {
    return burn_.init(vk_, error) && burn_.record(load_.iterations);
}

// The render thread stays alive afterwards to drain images and to release the overlay.
void Mirror::fatal(const std::string& message) {
    if (dead_) return;
    dead_ = true;
    LOGE("%s", message.c_str());
    {
        std::lock_guard lock(mutex_);
        error_ = message;
    }
    onError_(message);  // no lock held
}

bool Mirror::check(VkResult result, const char* what) {
    if (result == VK_SUCCESS) return true;
    fatal(std::string("Vulkan failed: ") + what + " (" + std::to_string(result) + ")");
    return false;
}

void Mirror::applyOverlay(ANativeWindow* window) {
    if (window != nullptr && window == window_) {
        ANativeWindow_release(window);  // we already hold a reference
        VkSurfaceCapabilitiesKHR caps;
        if (swapchain_ != VK_NULL_HANDLE &&
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk_.physical, surface_, &caps) == VK_SUCCESS &&
            (caps.currentExtent.width != logical_.width ||
             caps.currentExtent.height != logical_.height)) {
            destroySwapchain();
        }
        needRedraw_ = true;
        return;
    }
    destroyOverlay();
    if (window == nullptr) return;
    window_ = window;
    if (dead_) return;
    const VkAndroidSurfaceCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = window,
    };
    if (!check(vkCreateAndroidSurfaceKHR(vk_.instance, &info, nullptr, &surface_), "surface")) return;
    // At 60 Hz there is no room to double a 60 fps game, and 40 cannot be shown evenly.
    if (mode_ != Mode::Mirror && (lockFps_ == 0 || 60 % lockFps_ != 0)) {
        ANativeWindow_setFrameRate(window, lockFps_ == 0 ? kDoubledPanelHz : static_cast<float>(lockFps_),
                                   ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
    }
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(vk_.physical, vk_.family, surface_, &supported);
    if (!supported) {
        fatal("Vulkan: the queue cannot present to the overlay.");
        return;
    }
    needRedraw_ = true;
    if (!markerConclusive_) {
        marker_.reset();
        markerPending_ = true;
        markerStart_ = 0;
    }
    watch_.overlayUp(monotonicNs());
    previous_.acquired = current_.acquired = 0;
    previous_.status = current_.status = AMEDIA_OK;
    std::lock_guard lock(mutex_);
    overlayUp_ = true;
    visibleAtUp_ = capturedVisible_;
    for (auto& [reader, count] : announced_) count = 0;
}

void Mirror::destroyOverlay() {
    destroySwapchain();
    if (surface_ != VK_NULL_HANDLE && !hung_) vkDestroySurfaceKHR(vk_.instance, surface_, nullptr);
    surface_ = VK_NULL_HANDLE;
    if (window_ != nullptr) ANativeWindow_release(window_);
    window_ = nullptr;
    needRedraw_ = false;
    markerPending_ = false;
    held_.fresh = false;
    resetPacing();
    watch_.overlayDown();
    logical_ = {};  // so that a stall report shows only what this overlay's surface said
    std::lock_guard lock(mutex_);
    overlayUp_ = false;
}

bool Mirror::createSwapchain() {
    VkSurfaceCapabilitiesKHR caps;
    if (!check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk_.physical, surface_, &caps),
               "surface capabilities")) {
        return false;
    }
    logical_ = caps.currentExtent;
    if (logical_.width == 0 || logical_.height == 0 || logical_.width == UINT32_MAX) return false;

    VkSurfaceTransformFlagBitsKHR transform = caps.currentTransform;
    switch (transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: rotation_ = Rotation::R90; break;
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: rotation_ = Rotation::R180; break;
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: rotation_ = Rotation::R270; break;
        default:
            rotation_ = Rotation::R0;
            // Mirrored or inherited transforms: leave them to the compositor if it allows that.
            if (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {
                transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
            }
    }
    extent_ = logical_;
    if (rotation_ == Rotation::R90 || rotation_ == Rotation::R270) {
        std::swap(extent_.width, extent_.height);
    }

    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk_.physical, surface_, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk_.physical, surface_, &count, formats.data());
    VkSurfaceFormatKHR format{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (const VkFormat wanted : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM}) {
        for (const auto& f : formats) {
            if (f.format == wanted && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                format = f;
                break;
            }
        }
        if (format.format != VK_FORMAT_UNDEFINED) break;
    }
    if (format.format == VK_FORMAT_UNDEFINED) {
        fatal("Vulkan: no UNORM format for the overlay.");
        return false;
    }

    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    if (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) {
        alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    }
    uint32_t images = std::max(caps.minImageCount, 3u);
    // Getting an image must not wait for the queued frames: up to two middle and two real ones, or
    // with a lock every picture up to the longest delay.
    if (lockFps_ != 0) {
        const auto queued = static_cast<uint32_t>(kMaxLockDelayMs * lockFps_ / 1000);
        images = queued + caps.minImageCount;  // the display and compositor hold some
    } else if (mode_ != Mode::Mirror) {
        images += 2 * Pacer::kAhead - 1;
    }
    if (caps.maxImageCount != 0) images = std::min(images, caps.maxImageCount);

    const VkSwapchainCreateInfoKHR info{
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = surface_,
        .minImageCount = images,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent_,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = transform,
        .compositeAlpha = alpha,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .clipped = VK_TRUE,
    };
    if (!check(vkCreateSwapchainKHR(vk_.device, &info, nullptr, &swapchain_), "swapchain")) return false;
    if (!createPipeline(format.format)) return false;

    vkGetSwapchainImagesKHR(vk_.device, swapchain_, &count, nullptr);
    std::vector<VkImage> swapImages(count);
    vkGetSwapchainImagesKHR(vk_.device, swapchain_, &count, swapImages.data());
    if (lockFps_ != 0) lockPacer_.setQueue(std::max(1, static_cast<int>(count) - static_cast<int>(caps.minImageCount)));
    views_.assign(count, VK_NULL_HANDLE);
    framebuffers_.assign(count, VK_NULL_HANDLE);
    rendered_.assign(count, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < count; ++i) {
        const VkImageViewCreateInfo view{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = swapImages[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format.format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        if (!check(vkCreateImageView(vk_.device, &view, nullptr, &views_[i]), "image view")) return false;
        const VkFramebufferCreateInfo framebuffer{
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = renderPass_,
            .attachmentCount = 1,
            .pAttachments = &views_[i],
            .width = extent_.width,
            .height = extent_.height,
            .layers = 1,
        };
        if (!check(vkCreateFramebuffer(vk_.device, &framebuffer, nullptr, &framebuffers_[i]),
                   "framebuffer")) {
            return false;
        }
        const VkSemaphoreCreateInfo semaphore{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        if (!check(vkCreateSemaphore(vk_.device, &semaphore, nullptr, &rendered_[i]), "semaphore")) {
            return false;
        }
    }
    LOGI("swapchain %ux%u transform=%d images=%u", extent_.width, extent_.height,
         static_cast<int>(transform), count);
    return true;
}

bool Mirror::createPipeline(VkFormat format) {
    const VkAttachmentDescription attachment{
        .format = format,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,  // black bars
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
    };
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass{
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color,
    };
    const VkSubpassDependency dependency{
        .srcSubpass = VK_SUBPASS_EXTERNAL,
        .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    };
    const VkRenderPassCreateInfo pass{
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &attachment,
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = 1,
        .pDependencies = &dependency,
    };
    if (!check(vkCreateRenderPass(vk_.device, &pass, nullptr, &renderPass_), "render pass")) return false;

    VkShaderModule modules[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    const VkShaderModuleCreateInfo code[2] = {
        {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
         .codeSize = sizeof kVertexShader,
         .pCode = kVertexShader},
        {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
         .codeSize = sizeof kFragmentShader,
         .pCode = kFragmentShader},
    };
    VkResult result = vkCreateShaderModule(vk_.device, &code[0], nullptr, &modules[0]);
    if (result == VK_SUCCESS) result = vkCreateShaderModule(vk_.device, &code[1], nullptr, &modules[1]);
    if (result == VK_SUCCESS) {
        const VkPipelineShaderStageCreateInfo stages[2] = {
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
             .stage = VK_SHADER_STAGE_VERTEX_BIT,
             .module = modules[0],
             .pName = "main"},
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
             .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
             .module = modules[1],
             .pName = "main"},
        };
        const VkPipelineVertexInputStateCreateInfo vertexInput{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        };
        const VkPipelineInputAssemblyStateCreateInfo assembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
        };
        const VkPipelineViewportStateCreateInfo viewport{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .scissorCount = 1,
        };
        const VkPipelineRasterizationStateCreateInfo raster{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .lineWidth = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
        };
        const VkPipelineColorBlendAttachmentState blendAttachment{
            .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
        };
        const VkPipelineColorBlendStateCreateInfo blend{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &blendAttachment,
        };
        const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = 2,
            .pDynamicStates = dynamics,
        };
        const VkGraphicsPipelineCreateInfo pipeline{
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .stageCount = 2,
            .pStages = stages,
            .pVertexInputState = &vertexInput,
            .pInputAssemblyState = &assembly,
            .pViewportState = &viewport,
            .pRasterizationState = &raster,
            .pMultisampleState = &multisample,
            .pColorBlendState = &blend,
            .pDynamicState = &dynamic,
            .layout = pipelineLayout_,
            .renderPass = renderPass_,
        };
        result = vkCreateGraphicsPipelines(vk_.device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &pipeline_);
    }
    vkDestroyShaderModule(vk_.device, modules[0], nullptr);
    vkDestroyShaderModule(vk_.device, modules[1], nullptr);
    return check(result, "pipeline");
}

// Also cleans up a partly created swapchain. Valid after device loss.
void Mirror::destroySwapchain() {
    if (vk_.device == VK_NULL_HANDLE) return;
    if (swapchain_ == VK_NULL_HANDLE && renderPass_ == VK_NULL_HANDLE) return;
    if (waitIdle()) {
        collectTimings();
        for (const VkSemaphore s : rendered_) vkDestroySemaphore(vk_.device, s, nullptr);
        for (const VkFramebuffer f : framebuffers_) vkDestroyFramebuffer(vk_.device, f, nullptr);
        for (const VkImageView v : views_) vkDestroyImageView(vk_.device, v, nullptr);
        vkDestroyPipeline(vk_.device, pipeline_, nullptr);
        vkDestroyRenderPass(vk_.device, renderPass_, nullptr);
        vkDestroySwapchainKHR(vk_.device, swapchain_, nullptr);
    }
    awaitingTiming_.clear();
    rendered_.clear();
    framebuffers_.clear();
    views_.clear();
    // The queued pictures went with it, so the next one need not wait for their slots.
    latestSlot_ = 0;
    lockPacer_.restart();
    pipeline_ = VK_NULL_HANDLE;
    renderPass_ = VK_NULL_HANDLE;
    swapchain_ = VK_NULL_HANDLE;
}

// resize() handed over a new reader. The old one stays until the new one delivers a frame. A
// reader that never delivered gives way instead, so that the one with pictures is kept.
void Mirror::adoptReader(const Reader& reader) {
    if (currentDelivered_ || previous_.handle == nullptr) {
        retireReader(previous_);
        previous_ = current_;
    } else {
        retireReader(current_);
    }
    current_ = reader;
    currentDelivered_ = false;
    watch_.readerChanged();
}

void Mirror::retireReader(Reader& reader) {
    if (reader.handle == nullptr) return;
    if (held_.reader == reader.handle) releaseHeld();
    for (auto it = imports_.begin(); it != imports_.end();) {
        if (it->second.reader == reader.handle) {
            destroyImport(it->second);  // not in use: every submit that reads one is waited for
            it = imports_.erase(it);
        } else {
            ++it;
        }
    }
    AImageReader_setImageListener(reader.handle, nullptr);
    {
        std::lock_guard lock(mutex_);
        announced_.erase(reader.handle);
    }
    AImageReader_delete(reader.handle);
    reader = Reader();
}

// Takes the newest frame of current_. Until that one delivers, the frames of previous_ are
// dropped, unless the overlay would otherwise stay black.
void Mirror::drain() {
    if (current_.handle == nullptr) return;
    int fence = -1;
    std::vector<int64_t> timestamps;
    AImage* image = acquireNewest(current_.handle, fence, current_.acquired, current_.status,
                                  &timestamps);
    if (image != nullptr) {
        currentDelivered_ = true;
        fallback_ = false;
        watch_.taken();
    }
    AImageReader* source = current_.handle;
    if (previous_.handle != nullptr) {
        int oldFence = -1;
        AImage* old = acquireNewest(previous_.handle, oldFence, previous_.acquired, previous_.status);
        if (old != nullptr && !currentDelivered_ && !dead_ &&
            (fallback_ || watch_.blank(monotonicNs()))) {
            fallback_ = true;
            image = old;
            fence = oldFence;
            source = previous_.handle;
        } else if (old != nullptr) {
            AImage_deleteAsync(old, oldFence);
        }
    }
    if (image == nullptr) return;
    int64_t arrived = 0;
    {
        std::lock_guard lock(mutex_);
        arrived = arrived_;
        for (const int64_t t : timestamps) {
            // Gaps of a second or more are pauses (app hidden), not frame intervals.
            const int64_t delta = t - lastCapture_;
            if (lastCapture_ != 0 && delta > 0 && delta < 1'000'000'000) {
                intervalSamples_.add(static_cast<double>(delta) / 1e6);
            }
            lastCapture_ = t;
            if (overlayUp_) gameFps_.add(t);
            if (overlayUp_ && stats_.started() && disabledReason_.empty()) stats_.captured(t);
        }
    }
    if (dead_) {
        // Keep the producer going, but leave the held image: the GPU may never have finished with it.
        AImage_deleteAsync(image, fence);
        return;
    }
    releaseHeld();
    held_.image = image;
    held_.reader = source;
    held_.fence = fence;
    held_.fresh = window_ != nullptr;
    held_.arrived = held_.finished = arrived;
    AImage_getTimestamp(image, &held_.timestamp);
    if (AImage_getCropRect(image, &held_.crop) != AMEDIA_OK) held_.crop = {};
    if (source == current_.handle) retireReader(previous_);  // the VirtualDisplay has moved on
}

// Logs what tells apart the ways an overlay can stay black, and asks for a restart if frames
// arrive.
void Mirror::checkStall() {
    uint64_t visible = 0;
    uint32_t announcedPrevious = 0;
    uint32_t announcedCurrent = 0;
    {
        std::lock_guard lock(mutex_);
        visible = capturedVisible_ - visibleAtUp_;
        if (const auto found = announced_.find(previous_.handle); found != announced_.end()) {
            announcedPrevious = found->second;
        }
        if (const auto found = announced_.find(current_.handle); found != announced_.end()) {
            announcedCurrent = found->second;
        }
    }
    const StallWatch::Result result = watch_.check(monotonicNs(), visible > 0 || !currentDelivered_);
    if (result == StallWatch::Result::None) return;
    LOGE("overlay shows no current frame: announced=%llu previous=%dx%d announced=%u acquired=%u "
         "status=%d current=%dx%d announced=%u acquired=%u status=%d held=%d fallback=%d "
         "extent=%ux%u swapchain=%d needRedraw=%d marker=%d dead=%d",
         static_cast<unsigned long long>(visible), previous_.width, previous_.height,
         announcedPrevious, previous_.acquired, static_cast<int>(previous_.status), current_.width,
         current_.height, announcedCurrent, current_.acquired, static_cast<int>(current_.status),
         held_.image != nullptr, fallback_, logical_.width, logical_.height,
         swapchain_ != VK_NULL_HANDLE, needRedraw_, markerPending_, dead_);
    if (result == StallWatch::Result::Stalled && !dead_) onStall_();  // no lock held
}

// Only called when the GPU is not using the image.
void Mirror::releaseHeld() {
    if (held_.image != nullptr) AImage_deleteAsync(held_.image, held_.fence);  // takes the fd
    held_ = Held();
}

void Mirror::destroyImport(Import& import) {
    if (hung_) return;
    vkDestroyImageView(vk_.device, import.view, nullptr);
    vkDestroyImage(vk_.device, import.image, nullptr);
    vkFreeMemory(vk_.device, import.memory, nullptr);
}

const Mirror::Import* Mirror::importHeld() {
    AHardwareBuffer* buffer = nullptr;
    uint64_t id = 0;
    if (AImage_getHardwareBuffer(held_.image, &buffer) != AMEDIA_OK ||
        AHardwareBuffer_getId(buffer, &id) != 0) {
        fatal("The captured frame has no AHardwareBuffer.");
        return nullptr;
    }
    if (const auto found = imports_.find(id); found != imports_.end()) return &found->second;
    if (imports_.size() >= kMaxImports) {
        for (auto& [key, import] : imports_) destroyImport(import);
        imports_.clear();
    }

    AHardwareBuffer_Desc desc{};
    AHardwareBuffer_describe(buffer, &desc);
    VkAndroidHardwareBufferFormatPropertiesANDROID format{
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID,
    };
    VkAndroidHardwareBufferPropertiesANDROID properties{
        .sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID,
        .pNext = &format,
    };
    if (!check(vk_.getAhbProperties(vk_.device, buffer, &properties), "buffer properties")) return nullptr;
    if (format.format == VK_FORMAT_UNDEFINED) {
        fatal("Unsupported capture format (" + std::to_string(format.externalFormat) + ").");
        return nullptr;
    }
    {
        std::lock_guard lock(mutex_);
        report_.ahbFormat = format.format == VK_FORMAT_R8G8B8A8_UNORM
                                ? "R8G8B8A8_UNORM"
                                : "VkFormat " + std::to_string(format.format);
    }

    Import import;
    import.reader = held_.reader;
    import.width = desc.width;
    import.height = desc.height;
    const VkExternalMemoryImageCreateInfo external{
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID,
    };
    const VkImageCreateInfo image{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &external,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format.format,
        .extent = {desc.width, desc.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkResult result = vkCreateImage(vk_.device, &image, nullptr, &import.image);
    if (result == VK_SUCCESS) {
        const VkImportAndroidHardwareBufferInfoANDROID source{
            .sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
            .buffer = buffer,
        };
        const VkMemoryDedicatedAllocateInfo dedicated{
            .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
            .pNext = &source,
            .image = import.image,
        };
        const VkMemoryAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .pNext = &dedicated,
            .allocationSize = properties.allocationSize,
            .memoryTypeIndex = vk_.memoryType(properties.memoryTypeBits, 0),
        };
        result = vkAllocateMemory(vk_.device, &allocate, nullptr, &import.memory);
    }
    if (result == VK_SUCCESS) result = vkBindImageMemory(vk_.device, import.image, import.memory, 0);
    if (result == VK_SUCCESS) {
        const VkImageViewCreateInfo view{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = import.image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format.format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        result = vkCreateImageView(vk_.device, &view, nullptr, &import.view);
    }
    if (result != VK_SUCCESS) {
        destroyImport(import);
        check(result, "import buffer");
        return nullptr;
    }
    return &imports_.emplace(id, import).first->second;
}

// The captured frame is usually finished by now, so a CPU wait costs little and needs no semaphore.
bool Mirror::waitForCapture() {
    if (held_.fence < 0) return true;
    pollfd wait{held_.fence, POLLIN, 0};
    int ready;
    do {
        ready = poll(&wait, 1, 1000);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0) {
        fatal("The capture fence never signalled.");
        return false;
    }
    if (mode_ != Mode::Mirror) {
        // The fence knows when it was signalled, however late this thread got here.
        held_.finished = std::clamp(signalTime(held_.fence), held_.arrived,
                                    std::max(held_.arrived, monotonicNs()));
    }
    close(held_.fence);
    held_.fence = -1;
    return true;
}

Rect Mirror::cropOf(const Import& import) const {
    // Crop rectangle of the captured frame, in buffer pixels.
    Rect crop{held_.crop.left, held_.crop.top, held_.crop.right - held_.crop.left,
              held_.crop.bottom - held_.crop.top};
    if (crop.w <= 0 || crop.h <= 0 || crop.x + crop.w > static_cast<int>(import.width) ||
        crop.y + crop.h > static_cast<int>(import.height)) {
        crop = {0, 0, static_cast<int>(import.width), static_cast<int>(import.height)};
    }
    return crop;
}

// The plain mirror: draws the held frame and presents it at once.
void Mirror::render() {
    needRedraw_ = false;
    if (swapchain_ == VK_NULL_HANDLE) {
        if (!createSwapchain()) {
            needRedraw_ = true;  // zero-sized window: try again later
            return;
        }
    }
    const Import* import = importHeld();
    if (import == nullptr) return;
    if (!waitForCapture()) return;

    uint32_t index = 0;
    bool rebuild = false;
    if (!acquireImage(index, rebuild)) return;

    const int64_t start = monotonicNs();
    // The marker check waits for the current reader: an old frame may have the wrong size, which
    // would put the sample in the wrong place.
    const bool marking = markerPending_ && !fallback_;
    const bool drawMarker =
        marking && (markerStart_ == 0 || start - markerStart_ < kMarkerDurationNs);

    const Rect crop = cropOf(*import);
    Rect sample{};
    const bool readBack = marking && markerStart_ != 0 && held_.fresh;
    if (readBack) {
        sample = markerSampleRect(static_cast<int>(logical_.width), static_cast<int>(logical_.height),
                                  crop.w, crop.h);
        sample.w = std::min(sample.w, kReadbackSide);
        sample.h = std::min(sample.h, kReadbackSide);
    }

    const Picture picture{
        import->view,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        {static_cast<float>(crop.x) / import->width, static_cast<float>(crop.y) / import->height,
         static_cast<float>(crop.w) / import->width, static_cast<float>(crop.h) / import->height},
        crop.w,
        crop.h,
    };
    if (!beginDraw(picture)) return;

    // Take the frame over from the producer. GENERAL keeps its contents.
    const VkCommandBuffer command = draw().command;
    constexpr VkPipelineStageFlags kReadStages =
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    const VkImageLayout firstLayout = readBack ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                                               : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier(command, kReadStages, kReadStages,
            imageBarrier(import->image, 0, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
                         VK_IMAGE_LAYOUT_GENERAL, firstLayout, vk_.foreignFamily, vk_.family));
    if (readBack) {
        const VkBufferImageCopy copy{
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageOffset = {crop.x + sample.x, crop.y + sample.y, 0},
            .imageExtent = {static_cast<uint32_t>(sample.w), static_cast<uint32_t>(sample.h), 1},
        };
        vkCmdCopyImageToBuffer(command, import->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               readback_, 1, &copy);
        const VkMemoryBarrier toHost{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        };
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                             1, &toHost, 0, nullptr, 0, nullptr);
        barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                imageBarrier(import->image, 0, VK_ACCESS_SHADER_READ_BIT,
                             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                             VK_QUEUE_FAMILY_IGNORED));
    }

    // Plain mirroring after frame generation gave up shows a red dot.
    const Dot dot = mode_ != Mode::Mirror && !disabledReason_.empty() ? Dot::Failed : Dot::None;
    const int marker =
        drawMarker ? markerIsMagenta(markerStart_ == 0 ? 0 : start - markerStart_) : -1;
    recordPass(index, picture, dot, marker);
    barrier(command, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            imageBarrier(import->image, 0, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_LAYOUT_GENERAL, vk_.family, vk_.foreignFamily));

    // The load runs once per captured frame, never for a redraw, and ahead of the draw.
    const bool load = load_.iterations > 0 && held_.fresh && !held_.loaded;
    held_.loaded = held_.loaded || load;
    const uint32_t id = ++presentId_;
    int64_t presented = 0;
    if (!endDraw(index, load, held_.fresh, true, 0, id, presented, rebuild)) return;
    watch_.presented();

    if (marking && markerStart_ == 0) markerStart_ = presented;
    if (held_.fresh) {
        held_.fresh = false;
        if (vk_.displayTiming) awaitingTiming_[id] = {Shown::Mirror, held_.timestamp, 0, presented};
        else shownFps_.add(presented);
        std::lock_guard lock(mutex_);
        ++report_.framesPresented;
        double ms = 0;
        if (latencySampleMs(presented, held_.timestamp, ms)) queueSamples_.add(ms);
        else ++queueInvalid_;
    }
    if (readBack) {
        marker_.add(classify(static_cast<const uint8_t*>(readbackData_),
                             static_cast<size_t>(sample.w) * sample.h));
        if (marker_.overlayCaptured()) {
            markerPending_ = false;
            fatal(kCapturedMessage);
            return;
        }
    }
    if (marking && presented - markerStart_ > kMarkerEvaluateNs) {
        markerPending_ = false;
        markerConclusive_ = marker_.samples() >= 10;
        LOGI("marker check: %d samples, overlay not captured", marker_.samples());
    }
    finishDraw(rebuild);
}

// False when there is no image to draw into now; needRedraw_ asks for another try.
bool Mirror::acquireImage(uint32_t& index, bool& rebuild) {
    // The next slot in turn. Its last draw is done before the semaphore, the descriptor set and
    // the command buffer are used again.
    drawIndex_ = (drawIndex_ + 1) % (lockFps_ != 0 ? kDrawSlots : 3);
    if (!check(collectDraw(draw()), "wait for GPU")) return false;
    const uint64_t timeout = lockFps_ != 0 ? kLockAcquireTimeoutNs : kAcquireTimeoutNs;
    const VkResult result = vkAcquireNextImageKHR(vk_.device, swapchain_, timeout, draw().acquired,
                                                  VK_NULL_HANDLE, &index);
    if (result == VK_TIMEOUT || result == VK_NOT_READY || result == VK_ERROR_OUT_OF_DATE_KHR) {
        if (result == VK_ERROR_OUT_OF_DATE_KHR) destroySwapchain();
        needRedraw_ = true;
        return false;
    }
    rebuild = result == VK_SUBOPTIMAL_KHR;
    return rebuild || check(result, "acquire swapchain image");
}

VkResult Mirror::waitFence(VkFence fence) {
    const VkResult result = vkWaitForFences(vk_.device, 1, &fence, VK_TRUE, kFenceTimeoutNs);
    if (result == VK_TIMEOUT) hung_ = true;
    return result;
}

VkResult Mirror::collectDraw(DrawSlot& slot) {
    if (!slot.pending) return VK_SUCCESS;
    const VkResult result = waitFence(slot.fence);
    if (result != VK_SUCCESS) return result;  // still pending
    slot.pending = false;
    double ms = 0;
    if (slot.timed && slot.timer.read(vk_, ms)) {
        std::lock_guard lock(mutex_);
        drawSamples_.add(ms);
    }
    return vkResetFences(vk_.device, 1, &slot.fence);
}

// The fences come first because waiting for them is bounded, unlike vkDeviceWaitIdle(). The main
// thread may be waiting for this, so it gives up at the first timeout.
bool Mirror::waitIdle() {
    for (DrawSlot& slot : draws_) {
        if (!hung_) check(collectDraw(slot), "wait for GPU");
    }
    if (!hung_) vkDeviceWaitIdle(vk_.device);
    return !hung_;
}

// Only after acquireImage(), which made the slot free.
bool Mirror::beginDraw(const Picture& picture) {
    const VkCommandBuffer command = draw().command;
    const VkDescriptorImageInfo texture{sampler_, picture.view, picture.layout};
    const VkWriteDescriptorSet write{
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = draw().set,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &texture,
    };
    vkUpdateDescriptorSets(vk_.device, 1, &write, 0, nullptr);

    const VkCommandBufferBeginInfo begin{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (!check(vkBeginCommandBuffer(command, &begin), "record commands")) return false;
    if (mode_ == Mode::Mirror) {
        // Wait for the load submitted just before, so that the two are timed separately.
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 0,
                             nullptr);
    }
    draw().timer.begin(command);
    return true;
}

// The picture with its black bars, then the marker (-1: none, 1: magenta, 0: green) and, unless
// they are switched off, the dot and the frame rates.
void Mirror::recordPass(uint32_t index, const Picture& picture, Dot dot, int marker) {
    const VkCommandBuffer command = draw().command;
    const VkClearValue black{.color = {{0.0f, 0.0f, 0.0f, 1.0f}}};
    const VkRenderPassBeginInfo pass{
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = renderPass_,
        .framebuffer = framebuffers_[index],
        .renderArea = {{0, 0}, extent_},
        .clearValueCount = 1,
        .pClearValues = &black,
    };
    vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_);
    const VkViewport viewport{0, 0, static_cast<float>(extent_.width),
                              static_cast<float>(extent_.height), 0, 1};
    const VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetViewport(command, 0, 1, &viewport);
    vkCmdSetScissor(command, 0, 1, &scissor);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 1,
                            &draw().set, 0, nullptr);
    const int width = static_cast<int>(logical_.width);
    const int height = static_cast<int>(logical_.height);
    const Rect fit = fitRect(picture.width, picture.height, width, height);
    const auto matrix = clipMatrix(rotation_);
    const Push push{
        {matrix[0], matrix[1], matrix[2], matrix[3]},
        {static_cast<float>(fit.w) / logical_.width, static_cast<float>(fit.h) / logical_.height},
        {picture.uv[0], picture.uv[1]},
        {picture.uv[2], picture.uv[3]},
    };
    vkCmdPushConstants(command, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof push, &push);
    vkCmdDraw(command, 4, 1, 0, 0);

    const auto fill = [&](Rect upright, float r, float g, float b) {
        const VkClearAttachment color{
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .colorAttachment = 0,
            .clearValue = {.color = {{r, g, b, 1.0f}}},
        };
        const Rect target = toFramebuffer(upright, rotation_, width, height);
        const VkClearRect area{
            {{target.x, target.y},
             {static_cast<uint32_t>(target.w), static_cast<uint32_t>(target.h)}},
            0,
            1,
        };
        vkCmdClearAttachments(command, 1, &color, 1, &area);
    };
    if (marker >= 0) {
        fill({0, 0, std::min(kMarkerSize, width), std::min(kMarkerSize, height)},
             marker != 0 ? 1.0f : 0.0f, marker != 0 ? 0.0f : 1.0f, marker != 0 ? 1.0f : 0.0f);
    }
    if (info_ && dot != Dot::None && picture.width > 0) {
        const float scale = static_cast<float>(fit.w) / picture.width;
        const int size = std::max(4, static_cast<int>(kDotSize * scale));
        const int x = fit.x + static_cast<int>(kDotInsetX * scale);
        const int y = fit.y + static_cast<int>(kDotInsetY * scale);
        const int corner = size / 4;
        if (x + size <= width && y + size <= height) {
            const float r = dot == Dot::On ? 0.0f : dot == Dot::Off ? 0.55f : 1.0f;
            const float g = dot == Dot::On ? 1.0f : dot == Dot::Off ? 0.55f : 0.0f;
            const float b = dot == Dot::Off ? 0.55f : 0.0f;
            // Two crossed rectangles, to look round.
            fill({x + corner, y, size - 2 * corner, size}, r, g, b);
            fill({x, y + corner, size, size - 2 * corner}, r, g, b);
        }
    }
    // Not during the marker check, which reads this corner.
    if (info_ && !markerPending_ && picture.width > 0) {
        updateFps();
        const float scale = static_cast<float>(fit.w) / picture.width;
        const int digits = std::max(10, static_cast<int>(kFpsHeight * scale));
        const int padding = std::max(2, static_cast<int>(kFpsPadding * scale));
        const int x = fit.x + static_cast<int>((kDotInsetX + kDotSize + kFpsGap) * scale);
        const int y = fit.y + static_cast<int>((kDotInsetY + kDotSize / 2) * scale) - digits / 2;
        const std::string all = gameFpsText_ + "/" + shownFpsText_;
        const Rect box{x - padding, y - padding, textWidth(all, digits) + 2 * padding,
                       digits + 2 * padding};
        if (box.x >= 0 && box.y >= 0 && box.x + box.w <= width && box.y + box.h <= height) {
            fill(box, 0.06f, 0.06f, 0.06f);
            const int second = static_cast<int>(gameFpsText_.size()) * digitAdvance(digits);
            for (const Rect& r : textRects(gameFpsText_ + "/", x, y, digits)) fill(r, 1.0f, 1.0f, 1.0f);
            for (const Rect& r : textRects(shownFpsText_, x + second + digitAdvance(digits), y, digits)) {
                fill(r, 0.3f, 1.0f, 0.4f);
            }
        }
    }
    vkCmdEndRenderPass(command);
}

bool Mirror::endDraw(uint32_t index, bool load, bool timed, bool wait, int64_t desiredNs, uint32_t id,
                     int64_t& presented, bool& rebuild) {
    DrawSlot& slot = draw();
    slot.timer.end(slot.command);
    if (!check(vkEndCommandBuffer(slot.command), "record commands")) return false;

    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkCommandBuffer loadCommand = burn_.commands();
    VkSubmitInfo submits[2]{};
    submits[0] = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &loadCommand,
    };
    submits[1] = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &slot.acquired,
        .pWaitDstStageMask = &waitStage,
        .commandBufferCount = 1,
        .pCommandBuffers = &slot.command,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &rendered_[index],
    };
    if (!check(vkQueueSubmit(vk_.queue, load ? 2 : 1, load ? submits : submits + 1, slot.fence),
               "submit")) {
        return false;
    }
    slot.pending = true;
    slot.timed = timed;

    const VkPresentTimeGOOGLE time{id, static_cast<uint64_t>(desiredNs)};
    const VkPresentTimesInfoGOOGLE times{
        .sType = VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE,
        .swapchainCount = 1,
        .pTimes = &time,
    };
    const VkPresentInfoKHR present{
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .pNext = vk_.displayTiming ? &times : nullptr,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &rendered_[index],
        .swapchainCount = 1,
        .pSwapchains = &swapchain_,
        .pImageIndices = &index,
    };
    const VkResult result = vkQueuePresentKHR(vk_.queue, &present);
    presented = monotonicNs();

    if (wait) {
        if (!check(collectDraw(slot), "wait for GPU")) return false;
        double loadGpuMs = 0;
        if (load && burn_.readMs(vk_, loadGpuMs)) {
            std::lock_guard lock(mutex_);
            loadSamples_.add(loadGpuMs);
        }
    }

    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
        destroySwapchain();
        needRedraw_ = true;
        return false;
    }
    if (result == VK_SUBOPTIMAL_KHR) rebuild = true;
    else if (!check(result, "present")) return false;
    return true;
}

// Twice a second, so that the numbers can be read.
void Mirror::updateFps() {
    const int64_t now = monotonicNs();
    if (!gameFpsText_.empty() && now - fpsUpdated_ < kFpsUpdateNs) return;
    fpsUpdated_ = now;
    gameFpsText_ = std::to_string(gameFps_.rate(now));
    shownFpsText_ = std::to_string(shownFps_.rate(now));
}

void Mirror::finishDraw(bool rebuild) {
    collectTimings();
    if (rebuild) {
        destroySwapchain();
        needRedraw_ = true;
    }
}

void Mirror::collectTimings() {
    if (!vk_.displayTiming || swapchain_ == VK_NULL_HANDLE) return;
    uint32_t count = 0;
    if (vk_.getPastTiming(vk_.device, swapchain_, &count, nullptr) != VK_SUCCESS || count == 0) return;
    std::vector<VkPastPresentationTimingGOOGLE> timings(count);
    if (vk_.getPastTiming(vk_.device, swapchain_, &count, timings.data()) < 0) return;
    timings.resize(count);
    {
        std::lock_guard lock(mutex_);
        for (const auto& t : timings) {
            const auto found = awaitingTiming_.find(t.presentID);
            if (found == awaitingTiming_.end()) continue;
            const Awaited frame = found->second;
            awaitingTiming_.erase(found);
            ++timingsSeen_;
            const auto actual = static_cast<int64_t>(t.actualPresentTime);
            pacer_.anchor(actual);  // a refresh, whatever was shown at it
            lockPacer_.anchor(actual);
            if (frame.kind != Shown::Redraw) shownFps_.add(actual);
            if (frame.kind != Shown::Mirror) {
                pacer_.presented(frame.slot, actual);
                lockPacer_.presented(frame.slot, actual);
                stats_.shown(frame.kind == Shown::Real, frame.capture, actual);
                if (frame.kind == Shown::Real) {
                    stats_.stage(Stage::Display, frame.capture, frame.queued, actual);
                }
                if (frame.kind == Shown::Middle && actual > frame.slot + pacer_.refresh() / 2) {
                    ++middleShownLate_;
                }
            }
            if (frame.kind != Shown::Mirror && frame.kind != Shown::Real) continue;
            double ms = 0;
            if (latencySampleMs(actual, frame.capture, ms)) {
                timingSamples_.add(ms);
            } else {
                ++timingInvalid_;
            }
        }
    }
    // Entries the driver never reports must not pile up.
    while (awaitingTiming_.size() > 64) awaitingTiming_.erase(awaitingTiming_.begin());
}
