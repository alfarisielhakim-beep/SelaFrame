#pragma once

#include <media/NdkImageReader.h>

#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "burn.h"
#include "engine/frame_stats.h"
#include "engine/framegen.h"
#include "engine/lock_pacer.h"
#include "engine/pacer.h"
#include "fps.h"
#include "geometry.h"
#include "marker.h"
#include "report.h"
#include "stall.h"
#include "vk_context.h"

// The calibrated artificial load; iterations 0 means none.
struct LoadSettings {
    int targetMs = 0;
    uint32_t iterations = 0;
    double idleMs = 0;
};

// The values are shared with the Kotlin side. Auto: frame generation on and off in turns.
enum class Mode { Mirror = 0, FrameGen = 1, Auto = 2 };

// Records into an AImageReader and draws the newest frame, or real and generated ones, onto the
// overlay window.
//
// The public functions are called from one thread. The render thread owns every Vulkan object, every
// acquired image and, after hand-over, every reader. mutex_ is never held while calling Vulkan,
// AImageReader functions or the callbacks.
class Mirror {
public:
    // The callbacks are called on the render thread; onError and onStall must not block. onStall:
    // the overlay shows nothing although frames arrive (see stall.h).
    Mirror(std::function<void(const std::string&)> onError, std::function<void()> onStall,
           std::function<void()> onThreadExit);
    ~Mirror();

    // Returns the window to record into, owned by the reader, or nullptr (see error()).
    // The load applies only to Mode::Mirror; lockFps only to Mode::FrameGen, 0: twice the game's.
    ANativeWindow* start(int width, int height, const LoadSettings& load, Mode mode, bool info,
                         int lockFps);
    ANativeWindow* resize(int width, int height);
    // Takes over one reference on window. With nullptr, returns only after the swapchain, the
    // surface and the previous window have been released.
    void setOverlay(ANativeWindow* window);
    std::string error();
    std::string summary();
    void stop();

private:
    struct Reader {
        AImageReader* handle = nullptr;
        int width = 0;
        int height = 0;
        uint32_t acquired = 0;  // images taken since the overlay went up, for the stall report
        media_status_t status = AMEDIA_OK;  // last failed acquire, other than an empty queue
    };
    struct Held {  // the newest acquired image, kept so it can be drawn again
        AImage* image = nullptr;
        AImageReader* reader = nullptr;
        int fence = -1;  // acquire fence not yet waited for
        int64_t timestamp = 0;
        int64_t arrived = 0;   // when the reader announced it
        int64_t finished = 0;  // when its picture was complete; set by waitForCapture()
        AImageCropRect crop{};
        bool fresh = false;  // arrived with an overlay up and not presented yet
        bool loaded = false;  // the artificial load has run for this frame
    };
    struct Import {
        AImageReader* reader = nullptr;
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    struct Picture {  // what one draw shows
        VkImageView view;
        VkImageLayout layout;
        float uv[4];  // offset, scale of the picture inside the image
        int width;    // the picture in pixels
        int height;
    };
    enum class Dot { None, On, Off, Failed };
    enum class Shown { Mirror, Real, Middle, Redraw };
    struct Awaited {  // a present display timing has not reported yet
        Shown kind;
        int64_t capture;
        int64_t slot;
        int64_t queued;  // when the present was queued
    };
    struct Scheduled {  // a frame of the engine to present
        bool middle;
        int64_t slot;
        int64_t capture;
        int64_t ready;  // when the engine was done with it
    };
    // Everything one draw needs until the GPU has finished it. Used in turn, so that the frame
    // generation path does not wait for its draws; a slot is waited for before it is used again.
    struct DrawSlot {
        VkCommandBuffer command = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
        GpuTimer timer;
        bool pending = false;  // submitted, and the fence not waited for yet
        bool timed = false;    // its GPU time counts
    };
    // A locked batch queues up to 8 draws (6 generated, 2 real); the other paths use only 3 slots.
    static constexpr size_t kDrawSlots = 8;
    struct EngineRun {  // one submission of the engine
        int64_t submitted = 0;
        int64_t finished = 0;
        double ingestMs = -1;  // GPU times, -1: not known
        double generateMs = -1;
    };

    static void onImageAvailable(void* context, AImageReader* reader);
    Reader makeReader(int width, int height);

    void run();
    bool initVulkan(std::string& error);
    void destroyVulkan();
    bool prepareLoad(std::string& error);
    void fatal(const std::string& message);
    bool check(VkResult result, const char* what);

    void applyOverlay(ANativeWindow* window);
    void destroyOverlay();
    bool createSwapchain();
    bool createPipeline(VkFormat format);
    void destroySwapchain();

    void adoptReader(const Reader& reader);
    void retireReader(Reader& reader);
    void drain();
    void checkStall();
    void releaseHeld();
    const Import* importHeld();
    void destroyImport(Import& import);

    bool waitForCapture();
    Rect cropOf(const Import& import) const;
    void render();
    bool acquireImage(uint32_t& index, bool& rebuild);
    bool beginDraw(const Picture& picture);
    void recordPass(uint32_t index, const Picture& picture, Dot dot, int marker);
    // Submits the draw and presents it. presented: when the present was queued. wait: until the GPU
    // is done, needed when the draw reads the held image, a buffer or runs the load.
    bool endDraw(uint32_t index, bool load, bool timed, bool wait, int64_t desiredNs, uint32_t id,
                 int64_t& presented, bool& rebuild);
    void finishDraw(bool rebuild);
    DrawSlot& draw() { return draws_[drawIndex_]; }  // the one being recorded
    VkResult collectDraw(DrawSlot& slot);  // waits for it, if it is pending
    VkResult waitFence(VkFence fence);  // a timeout sets hung_
    bool waitIdle();  // for every draw, then for the device; false if the GPU hangs
    void updateFps();
    void collectTimings();

    // mirror_framegen.cpp
    bool initGenerator();
    void destroyGenerator();  // the GPU must be idle
    bool generating() const;  // the engine path handles the frames now
    int64_t generatorDue() const;  // when the render thread has to wake, 0: no timer
    bool generatorCanRedraw() const { return hasFrame_; }
    void resetPacing();
    void runGenerator();
    void processFrame();
    bool prepareEngine(uint32_t width, uint32_t height);
    bool runEngine(const Import& import, const float uv[4], const float* phases, int count,
                   EngineRun& run);
    void presentSlots(LockPacer::Plan& plan, bool cut, int64_t capture, int64_t ready,
                      int64_t assumedNs);
    void issueDue(bool all);
    bool presentEngine(Shown kind, VkImageView view, int64_t slot, int64_t capture, int64_t ready);
    void countLate(int64_t captureNs);
    void noteMiddle(int64_t nowNs, bool late);
    void rest();  // too many late middle frames: none for a while
    void stopGenerating(const std::string& reason);
    void logProgress(bool now);  // now: even if no line is due
    FrameGenReport generatorReport(const FrameStats& stats);  // call without mutex_

    const std::function<void(const std::string&)> onError_;
    const std::function<void()> onStall_;
    const std::function<void()> onThreadExit_;
    std::thread thread_;
    LoadSettings load_;  // set before the thread starts
    Mode mode_ = Mode::Mirror;  // likewise
    bool info_ = true;           // likewise
    int lockFps_ = 0;            // likewise; 0 unless mode_ is FrameGen

    std::mutex mutex_;  // guards the block below
    std::condition_variable wake_;  // for the render thread
    std::condition_variable done_;  // for the caller
    bool stop_ = false;
    int init_ = 0;  // 0 pending, 1 ready, -1 failed
    bool exited_ = false;
    bool overlayChanged_ = false;
    ANativeWindow* pendingWindow_ = nullptr;
    uint64_t overlayRequest_ = 0;
    uint64_t overlayApplied_ = 0;
    std::vector<Reader> pendingReaders_;
    bool imagePending_ = false;
    int64_t arrived_ = 0;  // when the reader last announced an image
    bool overlayUp_ = false;
    uint64_t capturedVisible_ = 0;
    std::map<AImageReader*, uint32_t> announced_;  // per live reader, since the overlay went up
    std::string error_;
    Report report_;
    SampleRing queueSamples_;
    SampleRing timingSamples_;
    uint64_t queueInvalid_ = 0;
    uint64_t timingInvalid_ = 0;
    SampleRing loadSamples_;
    SampleRing drawSamples_;
    SampleRing intervalSamples_;
    // Written by the render thread, which also reads them without the lock.
    FrameStats stats_;
    std::string disabledReason_;
    double delayMs_ = 0;
    double refreshMs_ = 0;
    uint64_t sceneCuts_ = 0;
    uint64_t rests_ = 0;
    uint64_t middleShownLate_ = 0;
    uint64_t timingsSeen_ = 0;  // presents Android told the display time of; it forgets some
    uint64_t heldSlots_ = 0;  // locked slots that passed without a picture
    SampleRing ingestSamples_;
    SampleRing generateSamples_;

    // Render thread only.
    VkContext vk_;
    bool dead_ = false;
    bool hung_ = false;  // the GPU did not finish in time: what it may still use is never destroyed
    Reader current_;
    Reader previous_;
    bool currentDelivered_ = false;  // current_ has given an image
    bool fallback_ = false;  // held_ is from previous_, drawn because current_ gives nothing
    StallWatch watch_;
    uint64_t visibleAtUp_ = 0;  // capturedVisible_ when the overlay went up
    Held held_;
    std::unordered_map<uint64_t, Import> imports_;
    bool needRedraw_ = false;
    int64_t lastCapture_ = 0;
    Burn burn_;

    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;
    DrawSlot draws_[kDrawSlots];
    size_t drawIndex_ = 0;
    VkBuffer readback_ = VK_NULL_HANDLE;
    VkDeviceMemory readbackMemory_ = VK_NULL_HANDLE;
    void* readbackData_ = nullptr;

    ANativeWindow* window_ = nullptr;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D extent_{};   // framebuffer, pre-rotated
    VkExtent2D logical_{};  // as the user sees it
    Rotation rotation_ = Rotation::R0;
    VkRenderPass renderPass_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;
    std::vector<VkSemaphore> rendered_;  // one per swapchain image

    uint32_t presentId_ = 0;
    std::map<uint32_t, Awaited> awaitingTiming_;  // by presentID

    FpsMeter gameFps_;   // new frames captured
    FpsMeter shownFps_;  // frames that reached the display, generated ones included
    std::string gameFpsText_;
    std::string shownFpsText_;
    int64_t fpsUpdated_ = 0;

    FrameGen engine_;
    uint32_t engineWidth_ = 0;
    uint32_t engineHeight_ = 0;
    bool hasFrame_ = false;  // the engine holds a frame of this size
    Pacer pacer_;
    LockPacer lockPacer_;      // used instead of pacer_ when lockFps_ != 0
    int64_t lockCapture_ = 0;  // capture time of the newest frame lockPacer_ kept
    bool repeated_ = false;    // the game sent the same picture again since the last locked slot
    LateRule lateRule_;
    RestRule restRule_;
    bool resting_ = false;  // a rest is on: real frames only
    std::deque<Scheduled> schedule_;  // at most one middle and one real frame, in slot order
    int64_t latestSlot_ = 0;  // the slot of the newest present
    VkCommandBuffer engineCommand_ = VK_NULL_HANDLE;
    VkFence engineFence_ = VK_NULL_HANDLE;
    GpuTimer engineTimer_;
    int64_t engineNs_ = 0;      // what a submission with a middle frame takes, averaged
    int64_t shownCapture_ = 0;  // capture time of the newest frame to be shown
    bool dotOn_ = true;
    int64_t lastLog_ = 0;
    std::string giveUp_;  // reason to rest or stop generating, acted on between frames
    double lastIngestMs_ = 0;
    double lastGenerateMs_ = 0;

    MarkerDetector marker_;
    bool markerPending_ = false;
    bool markerConclusive_ = false;
    int64_t markerStart_ = 0;  // 0 until the first present
};
