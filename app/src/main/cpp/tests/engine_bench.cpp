// GPU time of every engine pass, for the phone (see engine_bench.ps1). The whole picture moves.
//   engine_bench [frames per second, 0: back to back] [frames to measure] [warm up seconds] [height]
//                [generated frames per captured one, 1..6]
#define ENGINE_TEST_NO_MAIN
#include <map>
#include <thread>

#include "engine_test.cpp"

int main(int argc, char** argv) {
    const int rate = argc > 1 ? std::atoi(argv[1]) : 0;
    const int frames = argc > 2 ? std::atoi(argv[2]) : 90;
    const double warm = argc > 3 ? std::atof(argv[3]) : 1.0;
    const int kHeight = argc > 4 ? std::atoi(argv[4]) : 720;
    const int kWidth = kHeight * 13 / 6;
    const int count = std::clamp(argc > 5 ? std::atoi(argv[5]) : 1, 1, FrameGen::kMaxGenerated);
    float phases[FrameGen::kMaxGenerated];  // evenly between the two frames; one: the middle
    for (int i = 0; i < count; ++i) phases[i] = static_cast<float>(i + 1) / static_cast<float>(count + 1);
    constexpr uint32_t kMarks = 24;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Gpu gpu;
    gpu.create();
    VkQueryPool marks = VK_NULL_HANDLE;
    const VkQueryPoolCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TIMESTAMP,
        .queryCount = 2 * kMarks,
    };
    VK(vkCreateQueryPool(gpu.device, &info, nullptr, &marks));

    const World world(1);
    // Both frames side by side in one source image, uploaded once.
    Rig rig(gpu, kWidth, kHeight, kWidth / 2, 0, count);
    {
        const Scene scene = pan(world, 24, 4);
        const Picture pictures[2] = {render(scene, 0, kWidth, kHeight),
                                     render(scene, 1, kWidth, kHeight)};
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
            .imageExtent = {static_cast<uint32_t>(rig.sw), static_cast<uint32_t>(kHeight), 1},
        };
        vkCmdCopyBufferToImage(gpu.cmd, rig.upload.buffer, rig.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        rig.imageBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        gpu.submit();
    }

    // Two frames in flight, so that the GPU does not idle (and clock down) while the CPU records.
    struct Slot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        uint32_t first = 0;
        std::vector<std::string> names;
        bool pending = false;
        bool warm = false;
    } slots[2];
    for (int i = 0; i < 2; ++i) {
        const VkCommandBufferAllocateInfo allocate{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = gpu.commandPool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VK(vkAllocateCommandBuffers(gpu.device, &allocate, &slots[i].cmd));
        const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(gpu.device, &fence, nullptr, &slots[i].fence));
        slots[i].first = i * kMarks;
    }
    Slot* slot = &slots[0];
    rig.engine.afterPass = [&](VkCommandBuffer cmd, const char* pass) {
        if (slot->names.size() >= kMarks) return;
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, marks,
                            slot->first + static_cast<uint32_t>(slot->names.size()));
        slot->names.push_back(pass);
    };

    std::map<std::string, std::vector<double>> samples;
    std::vector<std::string> order;
    int measured = 0;
    int frame = 0;
    const auto collect = [&](Slot& done) {
        VK(vkWaitForFences(gpu.device, 1, &done.fence, VK_TRUE, UINT64_MAX));
        VK(vkResetFences(gpu.device, 1, &done.fence));
        done.pending = false;
        if (!done.warm || measured >= frames) return;
        const uint32_t count = static_cast<uint32_t>(done.names.size());
        std::vector<uint64_t> ticks(count);
        VK(vkGetQueryPoolResults(gpu.device, marks, done.first, count, count * sizeof(uint64_t),
                                 ticks.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT));
        const auto ms = [&](uint32_t from, uint32_t to) {
            return static_cast<double>(ticks[to] - ticks[from]) * gpu.timestampPeriod / 1e6;
        };
        order.clear();
        double ingest = 0;
        for (uint32_t i = 1; i < count; ++i) {
            order.push_back(done.names[i]);
            samples[done.names[i]].push_back(ms(i - 1, i));
            if (done.names[i] == "pyramid") ingest = ms(0, i);
        }
        samples["INGEST"].push_back(ingest);
        samples["GENERATE"].push_back(ms(0, count - 1) - ingest);
        samples["TOTAL"].push_back(ms(0, count - 1));
        ++measured;
    };
    const auto start = std::chrono::steady_clock::now();
    auto next = start;
    while (measured < frames) {
        slot = &slots[frame % 2];
        if (slot->pending) collect(*slot);
        if (rate > 0) {
            next += std::chrono::nanoseconds(1'000'000'000 / rate);
            std::this_thread::sleep_until(next);
        }
        const std::chrono::duration<double> running = std::chrono::steady_clock::now() - start;
        slot->warm = running.count() >= warm;
        const float uv[4] = {frame % 2 ? 0.5f : 0.0f, 0, 0.5f, 1};
        ++frame;
        slot->names.clear();
        const VkCommandBufferBeginInfo begin{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        };
        VK(vkBeginCommandBuffer(slot->cmd, &begin));
        // The frame before may still be running in the other command buffer.
        const VkMemoryBarrier after{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                             VK_ACCESS_TRANSFER_WRITE_BIT,
        };
        vkCmdPipelineBarrier(slot->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
        vkCmdResetQueryPool(slot->cmd, marks, slot->first, kMarks);
        vkCmdWriteTimestamp(slot->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, marks, slot->first);
        slot->names.push_back("start");
        rig.engine.recordIngest(slot->cmd, rig.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, uv);
        rig.engine.recordGenerate(slot->cmd, phases, count);
        VK(vkEndCommandBuffer(slot->cmd));
        const VkSubmitInfo submit{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .commandBufferCount = 1,
            .pCommandBuffers = &slot->cmd,
        };
        VK(vkQueueSubmit(gpu.queue, 1, &submit, slot->fence));
        slot->pending = true;
        if (rate > 0) collect(*slot);  // one frame at a time, like the app
    }
    VK(vkDeviceWaitIdle(gpu.device));
    for (Slot& each : slots) vkDestroyFence(gpu.device, each.fence, nullptr);
    for (const char* name : {"INGEST", "GENERATE", "TOTAL"}) order.push_back(name);
    std::printf("%s, %d frames, %d generated each: median / p95 ms\n",
                rate > 0 ? (std::to_string(rate) + " fps").c_str() : "back to back", frames, count);
    for (const std::string& name : order) {
        std::vector<double>& s = samples[name];
        std::sort(s.begin(), s.end());
        std::printf("  %-10s %6.2f / %6.2f\n", name.c_str(), s[s.size() / 2], s[s.size() * 95 / 100]);
    }
    vkDestroyQueryPool(gpu.device, marks, nullptr);
    return 0;
}
