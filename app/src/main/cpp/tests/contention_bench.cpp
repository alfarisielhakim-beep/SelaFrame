// What our per-frame GPU work costs in wall time while a game renders, for the phone (built by
// engine_bench.ps1). One process imitates the game, a second one does our work at 30 fps in one
// of several ways, which take turns:
//   A  ingest, generate, draw middle, draw real: a submit and a wait each
//   B  ingest + generate in one submit; every submit waited for
//   C  ingest + generate, wait, then both draws without a wait in between
//   D  everything submitted at once, one wait at the end
//   contention_bench <high|medium> [game GPU ms, 0: no game] [seconds a turn] [rounds] [game submits]
#define ENGINE_TEST_NO_MAIN
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <thread>

#include "engine_test.cpp"

namespace {

const uint32_t kVertex[] =
#include "fullscreen.vert.inc"
    ;
const uint32_t kBlit[] =
#include "blit.frag.inc"
    ;
const uint32_t kLoad[] =
#include "bench_load.frag.inc"
    ;

constexpr int kWidth = 1560, kHeight = 720;
constexpr int kMaxFrames = 4000;
constexpr VkExtent2D kPanel{720, 1560};

int64_t nowNs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1'000'000'000ll + t.tv_nsec;
}

void sleepUntil(int64_t ns) {
    const timespec t{static_cast<time_t>(ns / 1'000'000'000), static_cast<long>(ns % 1'000'000'000)};
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr);
}

double median(std::vector<double> v, double p = 50) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<size_t>(v.size() * p / 100))];
}

struct GameFrame {
    int64_t start;  // submitted
    int64_t end;    // fence signalled
};
struct Shared {  // between the two processes
    std::atomic<int> ready;
    std::atomic<int> count;
    std::atomic<int> stop;
    double calibratedMs;
    GameFrame frames[kMaxFrames];
};

struct Push {
    float rotation[4] = {1, 0, 0, 1};
    float scale[2] = {1, 1};
    float uvOffset[2] = {0, 0};
    float uvScale[2] = {1, 1};
    float unused[2] = {};
    int32_t iterations = 0;
};

// An offscreen colour target with its render pass and pipeline.
struct Target {
    VkExtent2D size{};
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;

    void create(const Gpu& gpu, VkExtent2D extent, VkPipelineLayout layout, const uint32_t* code,
                size_t codeSize) {
        size = extent;
        const VkImageCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .extent = {size.width, size.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        };
        VK(vkCreateImage(gpu.device, &info, nullptr, &image));
        VkMemoryRequirements need;
        vkGetImageMemoryRequirements(gpu.device, image, &need);
        const VkMemoryAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = need.size,
            .memoryTypeIndex = gpu.memoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };
        VK(vkAllocateMemory(gpu.device, &allocate, nullptr, &memory));
        VK(vkBindImageMemory(gpu.device, image, memory, 0));
        const VkImageViewCreateInfo viewInfo{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = image,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
        VK(vkCreateImageView(gpu.device, &viewInfo, nullptr, &view));
        const VkAttachmentDescription attachment{
            .format = VK_FORMAT_R8G8B8A8_UNORM,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        const VkSubpassDescription subpass{
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .colorAttachmentCount = 1,
            .pColorAttachments = &color,
        };
        // A game's passes read each other's results, so they run one after the other.
        const VkSubpassDependency dependencies[2] = {
            {VK_SUBPASS_EXTERNAL, 0,
             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
             VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, 0},
            {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
             VK_ACCESS_SHADER_READ_BIT, 0},
        };
        const VkRenderPassCreateInfo passInfo{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &attachment,
            .subpassCount = 1,
            .pSubpasses = &subpass,
            .dependencyCount = 2,
            .pDependencies = dependencies,
        };
        VK(vkCreateRenderPass(gpu.device, &passInfo, nullptr, &pass));
        const VkFramebufferCreateInfo framebufferInfo{
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = pass,
            .attachmentCount = 1,
            .pAttachments = &view,
            .width = size.width,
            .height = size.height,
            .layers = 1,
        };
        VK(vkCreateFramebuffer(gpu.device, &framebufferInfo, nullptr, &framebuffer));

        VkShaderModule modules[2];
        const VkShaderModuleCreateInfo codes[2] = {
            {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
             .codeSize = sizeof kVertex,
             .pCode = kVertex},
            {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = codeSize, .pCode = code},
        };
        for (int i = 0; i < 2; ++i) VK(vkCreateShaderModule(gpu.device, &codes[i], nullptr, &modules[i]));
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
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo assembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
        const VkViewport viewport{0, 0, static_cast<float>(size.width), static_cast<float>(size.height), 0, 1};
        const VkRect2D scissor{{0, 0}, size};
        const VkPipelineViewportStateCreateInfo viewportState{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .viewportCount = 1,
            .pViewports = &viewport,
            .scissorCount = 1,
            .pScissors = &scissor};
        const VkPipelineRasterizationStateCreateInfo raster{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .lineWidth = 1};
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        const VkPipelineColorBlendAttachmentState blendAttachment{.colorWriteMask = 15};
        const VkPipelineColorBlendStateCreateInfo blend{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = 1,
            .pAttachments = &blendAttachment};
        const VkGraphicsPipelineCreateInfo pipelineInfo{
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .stageCount = 2,
            .pStages = stages,
            .pVertexInputState = &vertexInput,
            .pInputAssemblyState = &assembly,
            .pViewportState = &viewportState,
            .pRasterizationState = &raster,
            .pMultisampleState = &multisample,
            .pColorBlendState = &blend,
            .layout = layout,
            .renderPass = pass,
        };
        VK(vkCreateGraphicsPipelines(gpu.device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline));
        for (const VkShaderModule m : modules) vkDestroyShaderModule(gpu.device, m, nullptr);
    }

    void draw(VkCommandBuffer cmd, VkPipelineLayout layout, VkDescriptorSet set, int iterations) const {
        const VkClearValue clear{};
        const VkRenderPassBeginInfo begin{
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
            .renderPass = pass,
            .framebuffer = framebuffer,
            .renderArea = {{0, 0}, size},
            .clearValueCount = 1,
            .pClearValues = &clear,
        };
        Push push;
        push.iterations = iterations;
        vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        if (set != VK_NULL_HANDLE) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        }
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                           sizeof push, &push);
        vkCmdDraw(cmd, 4, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
    }
};

VkPipelineLayout makeLayout(const Gpu& gpu, VkDescriptorSetLayout setLayout) {
    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
    const VkPipelineLayoutCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = setLayout != VK_NULL_HANDLE ? 1u : 0u,
        .pSetLayouts = &setLayout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range,
    };
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(gpu.device, &info, nullptr, &layout));
    return layout;
}

struct Job {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    int64_t submitted = 0;

    void create(const Gpu& gpu) {
        const VkCommandBufferAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = gpu.commandPool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VK(vkAllocateCommandBuffers(gpu.device, &allocate, &cmd));
        const VkFenceCreateInfo info{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(gpu.device, &info, nullptr, &fence));
    }
    void begin() const {
        const VkCommandBufferBeginInfo info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        VK(vkBeginCommandBuffer(cmd, &info));
    }
    void submit(const Gpu& gpu) {
        VK(vkEndCommandBuffer(cmd));
        const VkSubmitInfo info{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
        submitted = nowNs();
        VK(vkQueueSubmit(gpu.queue, 1, &info, fence));
    }
    void wait(const Gpu& gpu) const {
        VK(vkWaitForFences(gpu.device, 1, &fence, VK_TRUE, 5'000'000'000ull));
        VK(vkResetFences(gpu.device, 1, &fence));
    }
};

// The game

int runGame(Shared& shared, double targetMs, int submits) {
    Gpu gpu;
    gpu.create();
    const VkPipelineLayout layout = makeLayout(gpu, VK_NULL_HANDLE);
    // Shadows, the scene, transparency, half size effects, the final picture.
    const struct {
        VkExtent2D size;
        double share;
    } plan[] = {{{1024, 1024}, 0.12},
                {{kWidth, kHeight}, 0.45},
                {{kWidth, kHeight}, 0.18},
                {{kWidth / 2, kHeight / 2}, 0.10},
                {{kWidth, kHeight}, 0.15}};
    constexpr int kPasses = 5;
    Target targets[kPasses];
    for (int i = 0; i < kPasses; ++i) targets[i].create(gpu, plan[i].size, layout, kLoad, sizeof kLoad);
    struct InFlight {
        std::vector<Job> jobs;
        int64_t start = 0;
        bool pending = false;
    } flight[2];
    for (auto& f : flight) {
        f.jobs.resize(submits);
        for (Job& job : f.jobs) job.create(gpu);
    }
    double work = 60;  // iterations of a full size pass, for the whole frame
    int frame = 0;
    int64_t lastEnd = 0;
    std::vector<double> took;
    const auto finish = [&](InFlight& f, bool log) {
        if (!f.pending) return;
        for (const Job& job : f.jobs) job.wait(gpu);
        f.pending = false;
        const int64_t end = nowNs();
        took.push_back((end - std::max(lastEnd, f.start)) / 1e6);
        lastEnd = end;
        const int at = shared.count.load();
        if (log && at < kMaxFrames) {
            shared.frames[at] = {f.start, end};
            shared.count.store(at + 1);
        }
    };
    const auto render = [&](InFlight& f) {
        f.start = nowNs();
        for (int s = 0; s < submits; ++s) {
            f.jobs[s].begin();
            for (int i = kPasses * s / submits; i < kPasses * (s + 1) / submits; ++i) {
                const double pixels = static_cast<double>(plan[i].size.width) * plan[i].size.height;
                const double scale = kWidth * kHeight / pixels;
                targets[i].draw(f.jobs[s].cmd, layout, VK_NULL_HANDLE,
                                std::max(1, static_cast<int>(work * plan[i].share * scale)));
            }
            f.jobs[s].submit(gpu);
        }
        f.pending = true;
        ++frame;
    };
    // Back to back until the clock has settled and a frame takes targetMs.
    const int64_t calibrate = nowNs();
    while (nowNs() - calibrate < 1'800'000'000) {
        for (int i = 0; i < 8; ++i) {
            finish(flight[frame % 2], false);
            render(flight[frame % 2]);
        }
        const double ms = median(took);
        took.clear();
        work *= std::clamp(targetMs / ms, 0.3, 3.0);
        shared.calibratedMs = ms;
    }
    finish(flight[0], false);
    finish(flight[1], false);
    shared.ready.store(1);
    int64_t next = nowNs();
    while (shared.stop.load() == 0) {
        InFlight& f = flight[frame % 2];
        finish(f, true);  // two frames in flight at most, like a game
        next = std::max(next + 33'333'333, nowNs() - 33'333'333);
        // Collect the frame before as soon as it is done, for honest end times.
        InFlight& other = flight[(frame + 1) % 2];
        if (other.pending) finish(other, true);
        sleepUntil(next);
        render(f);
    }
    vkDeviceWaitIdle(gpu.device);
    return 0;
}

// Our work

struct Step {  // one submit, all times on the monotonic clock
    int64_t submitted, gpuStart, gpuEnd, seen;
};
struct Sample {
    int variant;
    int64_t start, middle, end;
    std::vector<Step> steps;
};

int64_t gpuClockMhz() {
    FILE* file = std::fopen("/sys/kernel/gpu/gpu_clock", "r");
    long khz = 0;
    if (file != nullptr) {
        if (std::fscanf(file, "%ld", &khz) != 1) khz = 0;
        std::fclose(file);
    }
    return khz / 1000;
}

int runOurs(Shared& shared, bool high, bool game, double turnSeconds, int rounds) {
    Gpu gpu;
    const VkDeviceQueueGlobalPriorityCreateInfoKHR priority{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
        .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR,
    };
    gpu.deviceExtensions.push_back("VK_EXT_calibrated_timestamps");
    if (high) {
        gpu.queueNext = &priority;
        gpu.deviceExtensions.push_back("VK_KHR_global_priority");
    }
    gpu.create();
    const auto getTimes = reinterpret_cast<PFN_vkGetCalibratedTimestampsEXT>(
        vkGetDeviceProcAddr(gpu.device, "vkGetCalibratedTimestampsEXT"));

    Rig rig(gpu, kWidth, kHeight, kWidth / 2, 0);
    {
        const World world(1);
        const Scene scene = pan(world, 24, 4);
        const Picture pictures[2] = {render(scene, 0, kWidth, kHeight), render(scene, 1, kWidth, kHeight)};
        for (int y = 0; y < kHeight; ++y) {
            for (int side = 0; side < 2; ++side) {
                std::memcpy(rig.upload.data + static_cast<size_t>(y) * rig.sw + side * kWidth,
                            pictures[side].data() + static_cast<size_t>(y) * kWidth, kWidth * 4);
            }
        }
        gpu.begin();
        rig.imageBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        const VkBufferImageCopy copy{
            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .imageExtent = {static_cast<uint32_t>(rig.sw), kHeight, 1},
        };
        vkCmdCopyBufferToImage(gpu.cmd, rig.upload.buffer, rig.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        rig.imageBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        gpu.submit();
    }
    VkSampler sampler;
    const VkSamplerCreateInfo samplerInfo{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                          .magFilter = VK_FILTER_LINEAR,
                                          .minFilter = VK_FILTER_LINEAR};
    VK(vkCreateSampler(gpu.device, &samplerInfo, nullptr, &sampler));
    VkDescriptorSetLayout setLayout;
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                               VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorSetLayoutCreateInfo setInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &binding};
    VK(vkCreateDescriptorSetLayout(gpu.device, &setInfo, nullptr, &setLayout));
    const VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2};
    const VkDescriptorPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                              .maxSets = 2,
                                              .poolSizeCount = 1,
                                              .pPoolSizes = &poolSize};
    VkDescriptorPool pool;
    VK(vkCreateDescriptorPool(gpu.device, &poolInfo, nullptr, &pool));
    VkDescriptorSet sets[2];
    for (VkDescriptorSet& set : sets) {
        const VkDescriptorSetAllocateInfo info{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                               .descriptorPool = pool,
                                               .descriptorSetCount = 1,
                                               .pSetLayouts = &setLayout};
        VK(vkAllocateDescriptorSets(gpu.device, &info, &set));
    }
    const VkPipelineLayout layout = makeLayout(gpu, setLayout);
    Target targets[2];
    for (Target& t : targets) t.create(gpu, kPanel, layout, kBlit, sizeof kBlit);
    VkQueryPool marks;
    const VkQueryPoolCreateInfo queryInfo{.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                          .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                          .queryCount = 8};
    VK(vkCreateQueryPool(gpu.device, &queryInfo, nullptr, &marks));
    Job jobs[4];
    for (Job& job : jobs) job.create(gpu);

    while (game && shared.ready.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(20));

    std::vector<Sample> samples;
    std::vector<double> clocks[4];
    int64_t turns[4][2][16]{};
    const int64_t begin = nowNs();
    const auto turnNs = static_cast<int64_t>(turnSeconds * 1e9);
    // A little slower than the game, so that its frame and ours meet at every offset.
    constexpr int64_t kStepNs = 34'400'000;
    int64_t next = begin;
    int frame = 0;
    for (;;) {
        next = std::max(next + kStepNs, nowNs());
        sleepUntil(next);
        const int turn = static_cast<int>((next - begin) / turnNs);
        if (turn >= 4 * rounds) break;
        Sample sample{turn % 4, nowNs(), 0, 0, {}};
        const int v = sample.variant;
        int64_t& first = turns[v][0][turn / 4];
        if (first == 0) first = sample.start;
        turns[v][1][turn / 4] = sample.start;
        const float uv[4] = {frame++ % 2 ? 0.5f : 0.0f, 0, 0.5f, 1};
        int used = 0;
        int waited = 0;
        const auto submit = [&](const std::function<void(VkCommandBuffer)>& record) {
            const Job& job = jobs[used];
            job.begin();
            vkCmdResetQueryPool(job.cmd, marks, used * 2, 2);
            vkCmdWriteTimestamp(job.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, marks, used * 2);
            record(job.cmd);
            vkCmdWriteTimestamp(job.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, marks, used * 2 + 1);
            jobs[used].submit(gpu);
            sample.steps.push_back({jobs[used].submitted, 0, 0, 0});
            ++used;
        };
        const auto wait = [&] {
            for (; waited < used; ++waited) {
                jobs[waited].wait(gpu);
                sample.steps[waited].seen = nowNs();
            }
        };
        const auto ingest = [&](VkCommandBuffer cmd) {
            rig.engine.recordIngest(cmd, rig.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, uv);
        };
        const auto generate = [&](VkCommandBuffer cmd) { rig.engine.recordGenerate(cmd); };
        const auto draw = [&](int which) {
            const VkDescriptorImageInfo image{sampler, which == 0 ? rig.engine.generated() : rig.engine.latest(),
                                              VK_IMAGE_LAYOUT_GENERAL};
            const VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                             .dstSet = sets[which],
                                             .descriptorCount = 1,
                                             .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                             .pImageInfo = &image};
            vkUpdateDescriptorSets(gpu.device, 1, &write, 0, nullptr);
            submit([&](VkCommandBuffer cmd) { targets[which].draw(cmd, layout, sets[which], 0); });
        };
        if (v == 0) {
            submit(ingest);
            wait();
            submit(generate);
        } else {
            submit([&](VkCommandBuffer cmd) {
                ingest(cmd);
                generate(cmd);
            });
        }
        if (v != 3) wait();
        draw(0);
        if (v < 2) wait();
        const int middle = used - 1;
        draw(1);
        wait();
        sample.end = nowNs();
        sample.middle = sample.steps[middle].seen;

        uint64_t ticks[8];
        VK(vkGetQueryPoolResults(gpu.device, marks, 0, used * 2, sizeof ticks, ticks, sizeof ticks[0],
                                 VK_QUERY_RESULT_64_BIT));
        const VkCalibratedTimestampInfoEXT domains[2] = {
            {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_DEVICE_EXT},
            {VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, nullptr, VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT}};
        uint64_t both[2], deviation;
        VK(getTimes(gpu.device, 2, domains, both, &deviation));
        const auto mono = [&](uint64_t t) {
            return static_cast<int64_t>(both[1]) +
                   static_cast<int64_t>(static_cast<double>(static_cast<int64_t>(t - both[0])) * gpu.timestampPeriod);
        };
        for (int i = 0; i < used; ++i) {
            sample.steps[i].gpuStart = mono(ticks[i * 2]);
            sample.steps[i].gpuEnd = mono(ticks[i * 2 + 1]);
        }
        samples.push_back(sample);
        if (frame % 8 == 0) clocks[v].push_back(static_cast<double>(gpuClockMhz()));
    }
    VK(vkDeviceWaitIdle(gpu.device));
    shared.stop.store(1);

    std::printf("ours: %s priority, %d frames; game frame alone %.1f ms back to back\n",
                high ? "HIGH" : "MEDIUM", static_cast<int>(samples.size()), game ? shared.calibratedMs : 0.0);
    std::printf("     | until middle drawn | until all drawn  | game submit to done | game fps | MHz\n");
    const char* names[4] = {"A 4 waits", "B 3 waits", "C 2 waits", "D 1 wait "};
    const char* steps[4][4] = {{"ingest", "generate", "middle", "real"},
                               {"both", "middle", "real", ""},
                               {"both", "middle", "real", ""},
                               {"both", "middle", "real", ""}};
    for (int v = 0; v < 4; ++v) {
        std::vector<double> middle, end, gameMs;
        double span = 0;
        int gameFrames = 0;
        for (const Sample& s : samples) {
            if (s.variant != v) continue;
            middle.push_back((s.middle - s.start) / 1e6);
            end.push_back((s.end - s.start) / 1e6);
        }
        for (int r = 0; r < rounds; ++r) {
            span += (turns[v][1][r] - turns[v][0][r]) / 1e9;
            for (int i = 0; i < shared.count.load(); ++i) {
                const GameFrame& f = shared.frames[i];
                if (f.end < turns[v][0][r] || f.end >= turns[v][1][r]) continue;
                gameMs.push_back((f.end - f.start) / 1e6);
                ++gameFrames;
            }
        }
        std::printf("%s | %6.1f / %6.1f    | %6.1f / %6.1f  | %6.1f / %6.1f     | %5.1f    | %.0f\n", names[v],
                    median(middle), median(middle, 95), median(end), median(end, 95), median(gameMs),
                    median(gameMs, 95), span > 0 ? gameFrames / span : 0.0, median(clocks[v]));
    }
    std::printf("per submit, median / p95 ms: waiting for the GPU, on the GPU, until the CPU knows\n");
    for (int v = 0; v < 4; ++v) {
        for (int i = 0; i < (v == 0 ? 4 : 3); ++i) {
            std::vector<double> queue, run, seen;
            for (const Sample& s : samples) {
                if (s.variant != v) continue;
                const Step& step = s.steps[i];
                queue.push_back((step.gpuStart - step.submitted) / 1e6);
                run.push_back((step.gpuEnd - step.gpuStart) / 1e6);
                seen.push_back((step.seen - step.gpuEnd) / 1e6);
            }
            std::printf("  %c %-8s  %5.1f / %5.1f   %5.1f / %5.1f   %5.1f / %5.1f\n", 'A' + v, steps[v][i],
                        median(queue), median(queue, 95), median(run), median(run, 95), median(seen),
                        median(seen, 95));
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const bool high = argc > 1 && std::string(argv[1]) == "high";
    const double gameMs = argc > 2 ? std::atof(argv[2]) : 22;
    const double turn = argc > 3 ? std::atof(argv[3]) : 1.8;
    const int rounds = std::clamp(argc > 4 ? std::atoi(argv[4]) : 2, 1, 16);
    const int submits = std::clamp(argc > 5 ? std::atoi(argv[5]) : 2, 1, 5);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    alarm(19);  // whatever happens, nothing keeps running on the phone
    void* memory = mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return 1;
    Shared& shared = *new (memory) Shared();
    pid_t child = -1;
    if (gameMs > 0) {
        child = fork();
        if (child == 0) {
            prctl(PR_SET_PDEATHSIG, SIGKILL);
            alarm(19);
            std::freopen("/dev/null", "w", stdout);
            _exit(runGame(shared, gameMs, submits));
        }
    }
    const int result = runOurs(shared, high, child > 0, turn, rounds);
    shared.stop.store(1);
    if (child > 0) waitpid(child, nullptr, 0);
    return result;
}