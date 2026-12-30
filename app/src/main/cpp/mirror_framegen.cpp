// The frame generation path of Mirror, all on the render thread.
//
// Per captured frame the CPU waits for the GPU once, for the engine: only then are duplicates and
// scene cuts known. The draws are submitted before the engine's next submission, which overwrites
// the images they read (see framegen.h).
#include <algorithm>
#include <cstdlib>

#include "mirror.h"
#include "stats.h"
#include "vk_util.h"

namespace {

// A screen that stays the same is still presented this often, so slow fades are not lost.
constexpr int64_t kStillRefreshNs = 200'000'000;
// Locked: how long after the newest queued slot a next frame is waited for before the newest one,
// if not queued yet, is shown itself.
constexpr int64_t kTailNs = 50'000'000;
constexpr const char* kTooLate = "too_late";  // translated by the app
static_assert(kMaxLockGenerated <= FrameGen::kMaxGenerated);

}  // namespace

bool Mirror::initGenerator() {
    const VkCommandBufferAllocateInfo command{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commandPool_,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkAllocateCommandBuffers(vk_.device, &command, &engineCommand_) != VK_SUCCESS ||
        vkCreateFence(vk_.device, &fence, nullptr, &engineFence_) != VK_SUCCESS ||
        !engineTimer_.create(vk_.device)) {
        return false;
    }
    if (lockFps_ != 0) lockPacer_.setTarget(lockFps_);
    if (!vk_.displayTiming) stopGenerating("no_display_timing");
    return true;
}

void Mirror::destroyGenerator() {
    engine_.destroy();
    engineTimer_.destroy(vk_.device);
    vkDestroyFence(vk_.device, engineFence_, nullptr);
    engineFence_ = VK_NULL_HANDLE;
}

// Plain mirroring does the marker check, as long as it has a frame to draw it with.
bool Mirror::generating() const {
    return mode_ != Mode::Mirror && disabledReason_.empty() &&
           !(markerPending_ && held_.image != nullptr);
}

int64_t Mirror::generatorDue() const {
    if (dead_ || window_ == nullptr || !generating()) return 0;
    int64_t due = 0;
    if (!schedule_.empty()) due = std::max<int64_t>(1, pacer_.issueAt(schedule_.front().middle));
    // The dot changes colour with the phase even when the game shows a still picture.
    if (stats_.started()) {
        const int64_t next = stats_.nextSwitch(monotonicNs());
        if (next != 0 && (due == 0 || next < due)) due = next;
    }
    if (resting_ && (due == 0 || restRule_.until() < due)) due = restRule_.until();  // likewise
    return due;
}

void Mirror::resetPacing() {
    schedule_.clear();
    pacer_.reset();
    lockPacer_.reset();
    lateRule_.reset();
    restRule_.reset();
    resting_ = false;
    shownCapture_ = 0;
    latestSlot_ = 0;
    gameFps_.reset();
    shownFps_.reset();
    std::lock_guard lock(mutex_);
    stats_.pause();
}

void Mirror::runGenerator() {
    if (mode_ == Mode::Auto && stats_.started()) {
        const int64_t now = monotonicNs();
        const bool on = stats_.on(now);
        if (on != dotOn_) {
            dotOn_ = on;
            needRedraw_ = true;  // for the dot, should no new frame come
            lateRule_.settle(now);
        }
    }
    if (resting_ && !restRule_.resting(monotonicNs())) {
        resting_ = false;
        needRedraw_ = true;  // for the dot
        lateRule_.reset();   // settles anew
        LOGI("frame gen resumes");
    }
    if (held_.image != nullptr) processFrame();
    if (dead_ || !generating()) return;
    collectTimings();
    issueDue(false);
    // Not in front of or behind frames that wait for their time: those show the newest picture.
    // Until they have had their turn run() tries again every now and then.
    const int64_t wait = lockFps_ != 0 ? kTailNs : 0;
    if (!dead_ && needRedraw_ && hasFrame_ && schedule_.empty() &&
        latestSlot_ + wait <= monotonicNs()) {
        presentEngine(Shown::Redraw, engine_.latest(), 0, shownCapture_, 0);
    }
    if (!giveUp_.empty()) {
        // The comparison measures one thing, so there it stays off.
        if (mode_ == Mode::FrameGen) rest();
        else stopGenerating(giveUp_);
    }
    logProgress(false);
}

// Takes the held frame into the engine, generates, releases the held frame, then plans the presents
// (locked: queues them).
void Mirror::processFrame() {
    if (swapchain_ == VK_NULL_HANDLE && !createSwapchain()) {
        needRedraw_ = true;  // zero-sized window: try again later
        return;
    }
    const Import* import = importHeld();
    if (import == nullptr) return;
    const Rect crop = cropOf(*import);
    // The engine is about to overwrite what the planned frames show.
    issueDue(true);
    if (dead_ || !prepareEngine(static_cast<uint32_t>(crop.w), static_cast<uint32_t>(crop.h))) return;
    if (!waitForCapture()) return;

    const Held frame = held_;  // for its times
    const int64_t capture = frame.timestamp;
    const bool locked = lockFps_ != 0;
    // Ahead of the plan: the locked slots lie on this grid.
    VkRefreshCycleDurationGOOGLE cycle{};
    if (swapchain_ != VK_NULL_HANDLE &&
        vk_.getRefreshCycle(vk_.device, swapchain_, &cycle) == VK_SUCCESS) {
        pacer_.setRefresh(static_cast<int64_t>(cycle.refreshDuration));
        lockPacer_.setRefresh(static_cast<int64_t>(cycle.refreshDuration));
    }
    bool possible = false;
    if (frame.fresh) {
        const int64_t now = monotonicNs();
        if (!stats_.started()) {
            std::lock_guard lock(mutex_);
            stats_.start(capture, mode_ == Mode::Auto);
        }
        // Capture times are on the monotonic clock; should one not be, pace by arrival instead.
        const int64_t time = std::llabs(now - capture) < kPauseNs ? capture : now;
        if (locked) {
            lockPacer_.frame(time);
            possible = lockPacer_.paired();
        } else {
            possible = pacer_.frame(time);
        }
    }
    // A rest does what the off phase does, so that the delay stays and nothing jumps.
    const bool wanted = frame.fresh && stats_.on(capture) && !resting_;
    const bool generate = wanted && possible;

    float phases[FrameGen::kMaxGenerated] = {0.5f};
    int count = generate ? 1 : 0;
    LockPacer::Plan slots;
    if (locked && frame.fresh) {
        // Planned before the engine runs, so that slots it is bound to miss are not generated.
        slots = lockPacer_.plan(monotonicNs() + engineNs_ + lockPacer_.minLead(), generate);
        count = 0;
        for (const LockPacer::Item& item : slots.items) {
            if (item.generated()) phases[count++] = item.phase;
        }
    }

    const float uv[4] = {
        static_cast<float>(crop.x) / import->width, static_cast<float>(crop.y) / import->height,
        static_cast<float>(crop.w) / import->width, static_cast<float>(crop.h) / import->height};
    EngineRun run;
    if (!runEngine(*import, uv, phases, count, run)) return;
    releaseHeld();
    hasFrame_ = true;
    {
        std::lock_guard lock(mutex_);
        if (run.ingestMs >= 0) ingestSamples_.add(lastIngestMs_ = run.ingestMs);
        if (run.generateMs >= 0) generateSamples_.add(lastGenerateMs_ = run.generateMs);
    }
    if (!frame.fresh) {  // arrived without an overlay, or the marker check has shown it already
        needRedraw_ = true;
        shownCapture_ = capture;
        return;
    }
    if (engine_.duplicate()) {
        if (locked) lockPacer_.dropFrame();  // takes the plan back too
        else pacer_.dropFrame();
        repeated_ = true;
        gameFps_.remove(capture);
        {
            std::lock_guard lock(mutex_);
            stats_.skipped(Skip::Duplicate, capture);
        }
        if (capture - shownCapture_ > kStillRefreshNs) {
            needRedraw_ = true;
            shownCapture_ = capture;
        }
        return;
    }

    // Without a middle frame the delay stays as if one had been made, for a fair comparison.
    const int64_t took = run.finished - run.submitted;
    int64_t assumed = 0;
    // Locked runs with nothing to generate count too, or a high estimate that leaves no slot to
    // generate for could never come down.
    if (generate) {
        engineNs_ = engineNs_ == 0 ? took : engineNs_ + (took - engineNs_) / 8;
    } else {
        assumed = std::max<int64_t>(0, engineNs_ - took);
    }
    const bool cut = generate && engine_.sceneCut();
    {
        std::lock_guard lock(mutex_);
        stats_.stage(Stage::Arrive, capture, capture, frame.arrived);
        stats_.stage(Stage::Fence, capture, frame.arrived, frame.finished);
        stats_.stage(Stage::Start, capture, frame.finished, run.submitted);
        stats_.stage(Stage::Engine, capture, run.submitted, run.finished);
        if (wanted && !possible) stats_.skipped(Skip::Rate, capture);
        if (cut) {
            ++sceneCuts_;
            stats_.skipped(Skip::SceneCut, capture);
        }
    }

    if (locked) {
        presentSlots(slots, cut, capture, run.finished, assumed);
    } else {
        const int64_t now = monotonicNs();
        const Pacer::Plan plan = pacer_.ready(now, generate && !cut, assumed);
        if (plan.middle != 0) schedule_.push_back({true, plan.middle, capture, run.finished});
        if (plan.middleLate) {
            countLate(capture);
            noteMiddle(now, true);
        }
        schedule_.push_back({false, plan.real, capture, run.finished});
    }
    shownCapture_ = capture;
    std::lock_guard lock(mutex_);
    delayMs_ = locked ? lockPacer_.delayMs() : pacer_.delayMs();
    refreshMs_ = static_cast<double>(pacer_.refresh()) / 1e6;
}

// Queues every picture of the plan at once, in slot order. None is left for later, so all draws are
// submitted before the next ingest, as framegen.h asks.
void Mirror::presentSlots(LockPacer::Plan& plan, bool cut, int64_t capture, int64_t ready,
                          int64_t assumedNs) {
    const int64_t before = lockCapture_;  // of the picture in previous()
    lockCapture_ = capture;
    const int64_t now = monotonicNs();
    lockPacer_.ready(now + assumedNs);  // so a rest does not shrink the delay
    if (cut) lockPacer_.cut(plan);
    for (int i = 0; i < plan.lateGenerated; ++i) {
        countLate(capture);
        noteMiddle(now, true);
    }
    int made = 0;  // the engine's images are in the order of the generated items
    bool newest = false;
    bool full = false;  // no swapchain image: the pictures after it would only block as well
    for (const LockPacer::Item& item : plan.items) {
        const bool between = item.generated();
        const VkImageView view = between           ? engine_.generated(made++)
                                 : item.phase == 0 ? engine_.previous()
                                                   : engine_.latest();
        bool shown = false;
        if (!dead_ && !full && lockPacer_.due(item.slot, monotonicNs())) {
            shown = presentEngine(between ? Shown::Middle : Shown::Real, view, item.slot,
                                  item.phase == 0 ? before : capture, ready);
            full = !shown;
        }
        if (between) {
            if (!shown) countLate(capture);
            noteMiddle(now, !shown);
        }
        newest = shown && item.phase == 1;
    }
    // A still game sends nothing more: without this it would stay on an older picture.
    if (!newest) needRedraw_ = true;
}

// The engine's images, made again when the captured size changes.
bool Mirror::prepareEngine(uint32_t width, uint32_t height) {
    if (engineWidth_ == width && engineHeight_ == height) return true;
    if (!waitIdle()) return false;  // draws may still read the old images
    engine_.destroy();
    hasFrame_ = false;
    engineWidth_ = engineHeight_ = 0;
    std::string error;
    const int generated = lockFps_ != 0 ? FrameGen::kMaxGenerated : 1;
    if (!engine_.init({vk_.device, vk_.memory}, width, height, error, generated)) {
        engine_.destroy();
        stopGenerating("engine_failed: " + error);
        return false;
    }
    engineWidth_ = width;
    engineHeight_ = height;
    engineNs_ = 0;
    pacer_.reset();
    lockPacer_.reset();
    LOGI("engine %ux%u", width, height);
    return true;
}

// One submission, waited for. False after a Vulkan failure, which ends the session: a command
// buffer the GPU never finished cannot be used again.
bool Mirror::runEngine(const Import& import, const float uv[4], const float* phases, int count,
                       EngineRun& run) {
    const VkCommandBufferBeginInfo begin{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (!check(vkBeginCommandBuffer(engineCommand_, &begin), "record engine")) return false;
    engineTimer_.begin(engineCommand_);
    // Take the frame over from the producer, for compute, and give it back.
    barrier(engineCommand_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            imageBarrier(import.image, 0, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, vk_.foreignFamily, vk_.family));
    engine_.recordIngest(engineCommand_, import.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, uv);
    barrier(engineCommand_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            imageBarrier(import.image, 0, 0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                         VK_IMAGE_LAYOUT_GENERAL, vk_.family, vk_.foreignFamily));
    if (count > 0) {
        engineTimer_.split(engineCommand_);
        engine_.recordGenerate(engineCommand_, phases, count);
    }
    engineTimer_.end(engineCommand_);
    if (!check(vkEndCommandBuffer(engineCommand_), "record engine")) return false;
    const VkSubmitInfo submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &engineCommand_,
    };
    run.submitted = monotonicNs();
    if (!check(vkQueueSubmit(vk_.queue, 1, &submit, engineFence_), "submit engine") ||
        !check(waitFence(engineFence_), "wait for engine")) {
        return false;
    }
    run.finished = monotonicNs();
    vkResetFences(vk_.device, 1, &engineFence_);
    double first = 0;
    double second = 0;
    if (count > 0) {
        if (engineTimer_.readSplit(vk_, first, second)) {
            run.ingestMs = first;
            run.generateMs = second;
        }
    } else if (engineTimer_.read(vk_, first)) {
        run.ingestMs = first;
    }
    return true;
}

// Presents the planned frames, as long as the one of the same kind before them has been shown, or
// all of them. Display timing holds each back until its slot.
void Mirror::issueDue(bool all) {
    while (!dead_ && !schedule_.empty()) {
        const Scheduled next = schedule_.front();
        const int64_t now = monotonicNs();
        const bool ahead = now < pacer_.issueAt(next.middle);
        if (ahead && !all) return;
        schedule_.pop_front();
        if (!next.middle) {
            presentEngine(Shown::Real, engine_.latest(), next.slot, next.capture, next.ready);
            continue;
        }
        // None at all if a queue would build up or it is too late for its refresh.
        const bool late =
            ahead || !pacer_.middleDue(next.slot, now) ||
            !presentEngine(Shown::Middle, engine_.generated(), next.slot, next.capture, next.ready);
        if (late) countLate(next.capture);
        noteMiddle(now, late);
    }
}

// slot 0: as soon as possible. False if nothing was presented.
bool Mirror::presentEngine(Shown kind, VkImageView view, int64_t slot, int64_t capture,
                           int64_t ready) {
    // This is the newest picture, unless something below asks for another try.
    if (kind != Shown::Middle) needRedraw_ = false;
    if (swapchain_ == VK_NULL_HANDLE && !createSwapchain()) {
        needRedraw_ = true;
        return false;
    }
    uint32_t index = 0;
    bool rebuild = false;
    if (!acquireImage(index, rebuild)) return false;
    const Picture picture{view,
                          VK_IMAGE_LAYOUT_GENERAL,
                          {0, 0, 1, 1},
                          static_cast<int>(engineWidth_),
                          static_cast<int>(engineHeight_)};
    const int64_t at = kind == Shown::Redraw ? monotonicNs() : capture;
    const bool on = !resting_ && (!stats_.started() || stats_.on(at));
    const Dot dot = on ? Dot::On : Dot::Off;
    if (!beginDraw(picture)) return false;
    recordPass(index, picture, dot, -1);
    const uint32_t id = ++presentId_;
    int64_t presented = 0;
    // A locked redraw goes on the grid too. Asked for only now that there is an image to fill it.
    if (kind == Shown::Redraw && lockFps_ != 0) slot = lockPacer_.flush(monotonicNs());
    const int64_t desired = slot != 0 ? pacer_.desiredTime(slot) : 0;
    if (!endDraw(index, false, true, false, desired, id, presented, rebuild)) return false;
    watch_.presented();
    awaitingTiming_[id] = {kind, capture, slot, presented};
    int passed = 0;
    if (slot != 0) {
        latestSlot_ = slot;
        if (lockFps_ != 0) {
            passed = lockPacer_.issued(slot);
            if (repeated_) passed = 0;  // a still game leaves slots empty by itself
            repeated_ = false;
        } else {
            pacer_.issued(kind == Shown::Middle, slot);
        }
    }
    {
        std::lock_guard lock(mutex_);
        heldSlots_ += passed;
        if (kind == Shown::Middle) stats_.middle(capture);
        if (kind == Shown::Real) {
            stats_.real(capture);
            stats_.stage(Stage::Queue, capture, ready, presented);
            ++report_.framesPresented;
            double ms = 0;
            if (latencySampleMs(std::max(presented, slot), capture, ms)) queueSamples_.add(ms);
            else ++queueInvalid_;
        }
    }
    finishDraw(rebuild);
    return true;
}

void Mirror::countLate(int64_t captureNs) {
    std::lock_guard lock(mutex_);
    stats_.skipped(Skip::Late, captureNs);
}

void Mirror::noteMiddle(int64_t nowNs, bool late) {
    if (resting_) return;  // planned before the rest began
    if (lateRule_.add(nowNs, late)) giveUp_ = kTooLate;
}

// Real frames only until restRule_ says otherwise; the engine keeps taking every frame in.
void Mirror::rest() {
    const int64_t now = monotonicNs();
    giveUp_.clear();
    lateRule_.reset();
    restRule_.broke(now);
    resting_ = true;
    needRedraw_ = true;  // for the dot
    LOGI("frame gen rests %llds: over half of the middle frames late for 10 s",
         static_cast<long long>(restRule_.length() / 1'000'000'000));
    std::lock_guard lock(mutex_);
    ++rests_;
}

// Back to plain mirroring for the rest of the session. The reason ends up in the summary.
void Mirror::stopGenerating(const std::string& reason) {
    if (!disabledReason_.empty()) return;
    logProgress(true);  // the numbers that led here
    LOGE("frame gen off: %s", reason.c_str());
    schedule_.clear();
    if (engineWidth_ != 0) {
        if (!waitIdle()) return;
        engine_.destroy();
        engineWidth_ = engineHeight_ = 0;
        hasFrame_ = false;
    }
    needRedraw_ = window_ != nullptr;
    std::lock_guard lock(mutex_);
    disabledReason_ = reason;
}

// So that a crash still leaves numbers behind. The stages are those since the line before.
void Mirror::logProgress(bool now) {
    const int64_t time = monotonicNs();
    if (!stats_.started() || (!now && !progressDue(stats_.startTime(), lastLog_, time))) return;
    lastLog_ = time;
    std::string stages;
    {
        std::lock_guard lock(mutex_);
        stages = stats_.takeStages();
    }
    const SideReport& total = stats_.counts();
    const bool locked = lockFps_ != 0;
    std::string lockText;
    if (locked) {
        lockText = " lock=" + std::to_string(lockFps_) + " held=" + std::to_string(heldSlots_) +
                   " timed=" + std::to_string(timingsSeen_) + "/" + std::to_string(presentId_);
    }
    LOGI("fg phase=%s middle=%llu late=%llu cut=%llu dup=%llu rate=%llu ingest=%.2f generate=%.2f "
         "D=%.1f period=%.1f fps=%d/%d%s stages(median/p95 ms) %s",
         resting_ ? "rest" : stats_.on(time) ? "on" : "off",
         static_cast<unsigned long long>(total.middle),
         static_cast<unsigned long long>(total.skippedLate),
         static_cast<unsigned long long>(total.skippedSceneCut),
         static_cast<unsigned long long>(total.skippedDuplicate),
         static_cast<unsigned long long>(total.skippedRate), lastIngestMs_, lastGenerateMs_,
         locked ? lockPacer_.delayMs() : pacer_.delayMs(),
         static_cast<double>(locked ? lockPacer_.period() : pacer_.period()) / 1e6,
         gameFps_.rate(time), shownFps_.rate(time), lockText.c_str(), stages.c_str());
}

FrameGenReport Mirror::generatorReport(const FrameStats& stats) {
    FrameGenReport r;
    std::vector<double> ingest;
    std::vector<double> generate;
    {
        std::lock_guard lock(mutex_);
        r.disabledReason = disabledReason_;
        if (delayMs_ > 0) r.delayMs = delayMs_;
        if (refreshMs_ > 0) r.refreshMs = refreshMs_;
        r.sceneCuts = sceneCuts_;
        r.rests = rests_;
        r.middleShownLate = middleShownLate_;
        r.lockFps = lockFps_;
        r.held = heldSlots_;
        ingest = ingestSamples_.values();
        generate = generateSamples_.values();
    }
    r.mode = mode_ == Mode::Auto ? "auto" : "framegen";
    stats.fill(r);
    r.ingestMedianMs = percentile(ingest, 50);
    r.ingestP95Ms = percentile(ingest, 95);
    r.generateMedianMs = percentile(generate, 50);
    r.generateP95Ms = percentile(generate, 95);
    return r;
}
