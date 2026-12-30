#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <string>

// Makes frames between two captured frames with compute shaders. Plain Vulkan, no Android types.
// It only records commands; submitting and waiting are the caller's job.
//
// - A submission with recordIngest, and the recordGenerate of that frame, must have finished before
//   the next recordIngest is recorded. All recorded buffers go to one queue, in recording order.
// - latest() and previous() swap after every ingest, so descriptors must be updated.
// - Readers of the images must be submitted before the next ingest, to the same queue, but need not
//   have finished: every ingest and generate waits for them on the GPU.

struct GpuDevice {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};
};

class FrameGen {
public:
    // Most frames one recordGenerate can make: a gap of 100 ms at 60 a second.
    static constexpr int kMaxGenerated = 6;

    // width and height: the size of the frames. generated: how many frames one recordGenerate may
    // make, 1..kMaxGenerated. Allocates every image.
    bool init(const GpuDevice& gpu, uint32_t width, uint32_t height, std::string& error,
              int generated = 1);
    void destroy();  // the GPU must be idle; safe after a failed init

    // src must be visible to compute shader reads; uv is the offset and scale of the picture in it.
    // The first frame is stored as both latest() and previous().
    void recordIngest(VkCommandBuffer cmd, VkImageView src, VkImageLayout layout, const float uv[4]);
    // Estimates the motion between the last two frames, once, and fills generated(i) with the frame
    // at phases[i], between 0 (previous()) and 1 (latest()). count is cut to what init() was told.
    void recordGenerate(VkCommandBuffer cmd, const float* phases, int count);
    // The one frame halfway.
    void recordGenerate(VkCommandBuffer cmd) {
        const float middle = 0.5f;
        recordGenerate(cmd, &middle, 1);
    }
    // For measuring: called once a pass and its barrier are recorded. Forgotten by destroy().
    std::function<void(VkCommandBuffer, const char* pass)> afterPass;

    VkImageView latest() const { return history_[newest_].view; }
    VkImageView previous() const { return history_[newest_ ^ 1].view; }
    VkImageView generated(int i = 0) const { return generated_[i].view; }

    // Neither waits. duplicate() is valid from the end of the submission with the latest ingest
    // until the next ingest is submitted.
    bool duplicate() const;
    // The motion search could not explain the latest frame: do not show generated(). Valid once the
    // submission with its recordGenerate has finished; false if there was none.
    bool sceneCut() const;

private:
    static constexpr int kLevels = 4;
    static constexpr int kIngestSets = 2;  // used in turn; two are needed for the first frame

    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkExtent2D size{};
    };
    struct Stats {
        uint32_t changed;  // half resolution pixels that differ from the frame before
        uint32_t bad;      // motion cells the search could not explain
    };
    struct Push {
        float uv[4];
        int32_t option[4];
    };
    // Motion is matched down to this level (quarter resolution); the field pass refines it.
    static constexpr int kFinest = 1;
    // kMatchFinest is the matching shader again, built to read half as much.
    enum Pass { kIngest, kDown, kMatch, kMatchFinest, kMedian, kField, kFill, kTiles, kWarp, kPasses };

    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
    bool createImage(Image& image, VkFormat format, VkExtent2D size);
    void destroyImage(Image& image);
    void writeImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler,
                    VkImageLayout layout) const;
    void writeSampled(VkDescriptorSet set, uint32_t binding, const Image& image, bool linear) const;
    void writeStorage(VkDescriptorSet set, uint32_t binding, const Image& image) const;
    void writeSets();
    void dispatch(VkCommandBuffer cmd, Pass pass, VkDescriptorSet set, VkExtent2D groups,
                  const Push& push) const;
    void ingestInto(VkCommandBuffer cmd, int slot, VkImageView src, VkImageLayout layout,
                    const float uv[4]);
    void passDone(VkCommandBuffer cmd, const char* pass) const {
        if (afterPass) afterPass(cmd, pass);
    }

    VkDevice device_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memoryProperties_{};
    VkExtent2D full_{};
    VkExtent2D level_[kLevels]{};   // luma, level 0 is half resolution
    VkExtent2D blocks_[kLevels]{};  // 8x8 blocks of each level
    VkExtent2D tileCount_{};        // the squares between the centres of the cells
    VkExtent2D cells_{};            // 4x4 pixels of level 0

    Image history_[2];
    Image luma_[2][kLevels];  // [slot][level]
    Image motion_[kLevels][2];  // [level][0: previous to current, 1: back]
    Image median_[2];
    Image found_;  // the middle field as searched
    Image field_;  // the middle field with hidden background filled in
    Image tiles_;  // where the warp can blend the field
    Image generated_[kMaxGenerated];
    int maxGenerated_ = 1;  // how many of them exist

    VkBuffer statsBuffer_ = VK_NULL_HANDLE;
    VkDeviceMemory statsMemory_ = VK_NULL_HANDLE;
    const Stats* stats_ = nullptr;

    VkSampler nearest_ = VK_NULL_HANDLE;
    VkSampler linear_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipelines_[kPasses]{};
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    // The index named slot is the history slot that holds the newest frame.
    VkDescriptorSet ingestSets_[kIngestSets]{};
    VkDescriptorSet downSets_[2][kLevels - 1]{};      // [slot][target level - 1]
    VkDescriptorSet matchSets_[2][kLevels][2]{};      // [slot][level][direction]
    VkDescriptorSet medianSets_[2]{};                 // [direction]
    VkDescriptorSet fieldSets_[2]{};                  // [slot]
    VkDescriptorSet fillSet_ = VK_NULL_HANDLE;
    VkDescriptorSet tileSet_ = VK_NULL_HANDLE;
    VkDescriptorSet warpSets_[2][kMaxGenerated]{};    // [slot][generated image]

    int newest_ = 0;
    int ingestSet_ = 0;
    uint64_t frames_ = 0;
    bool generatedForLatest_ = false;
};
