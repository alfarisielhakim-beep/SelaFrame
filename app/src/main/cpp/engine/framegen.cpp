#include "framegen.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

namespace {

const uint32_t kIngestShader[] =
#include "fg_ingest.comp.inc"
    ;
const uint32_t kDownShader[] =
#include "fg_down.comp.inc"
    ;
const uint32_t kMatchShader[] =
#include "fg_match.comp.inc"
    ;
const uint32_t kMedianShader[] =
#include "fg_median.comp.inc"
    ;
const uint32_t kFieldShader[] =
#include "fg_field.comp.inc"
    ;
const uint32_t kFillShader[] =
#include "fg_fill.comp.inc"
    ;
const uint32_t kTilesShader[] =
#include "fg_tiles.comp.inc"
    ;
const uint32_t kWarpShader[] =
#include "fg_warp.comp.inc"
    ;

constexpr uint32_t kSamplers = 6;       // bindings 0..5
constexpr uint32_t kStorage = 6;        // bindings 6 and 7
constexpr uint32_t kStatsBinding = 8;
constexpr uint32_t kBindings = 9;
constexpr uint32_t kGroupSize = 8;      // local size both ways; matching uses one group per block
constexpr int kSearchRadius = 5;        // at the coarsest level: 80 full resolution pixels
constexpr int kRounds[] = {0, 1, 1, 2};  // of single steps in the matching, per level
constexpr uint32_t kSameFrame = 4;      // fewer changed pixels than this: a duplicate
constexpr float kCutShare = 0.45f;      // more unexplained cells than this: a scene cut

VkExtent2D halved(VkExtent2D size) { return {(size.width + 1) / 2, (size.height + 1) / 2}; }

VkExtent2D divided(VkExtent2D size, uint32_t by) {
    return {(size.width + by - 1) / by, (size.height + by - 1) / by};
}

void barrier(VkCommandBuffer cmd, VkPipelineStageFlags from, VkAccessFlags written,
             VkPipelineStageFlags to, VkAccessFlags read) {
    const VkMemoryBarrier memory{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = written,
        .dstAccessMask = read,
    };
    vkCmdPipelineBarrier(cmd, from, to, 0, 1, &memory, 0, nullptr, 0, nullptr);
}

// Between two compute passes.
void nextPass(VkCommandBuffer cmd) {
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

// Before the engine overwrites images that the caller's shaders may still be reading.
void beginWork(VkCommandBuffer cmd) {
    constexpr VkPipelineStageFlags kWork =
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    barrier(cmd, kWork | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, kWork,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT);
}

void endWork(VkCommandBuffer cmd) {
    barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                VK_PIPELINE_STAGE_HOST_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT);
}

}  // namespace

uint32_t FrameGen::memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const {
    for (uint32_t i = 0; i < memoryProperties_.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (memoryProperties_.memoryTypes[i].propertyFlags & flags) == flags) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool FrameGen::createImage(Image& image, VkFormat format, VkExtent2D size) {
    image.size = size;
    const VkImageCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {size.width, size.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (vkCreateImage(device_, &info, nullptr, &image.image) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device_, image.image, &requirements);
    const VkMemoryAllocateInfo allocate{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (allocate.memoryTypeIndex == UINT32_MAX) return false;
    if (vkAllocateMemory(device_, &allocate, nullptr, &image.memory) != VK_SUCCESS) return false;
    if (vkBindImageMemory(device_, image.image, image.memory, 0) != VK_SUCCESS) return false;
    const VkImageViewCreateInfo view{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image.image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    };
    return vkCreateImageView(device_, &view, nullptr, &image.view) == VK_SUCCESS;
}

void FrameGen::destroyImage(Image& image) {
    vkDestroyImageView(device_, image.view, nullptr);
    vkDestroyImage(device_, image.image, nullptr);
    vkFreeMemory(device_, image.memory, nullptr);
    image = Image();
}

bool FrameGen::init(const GpuDevice& gpu, uint32_t width, uint32_t height, std::string& error,
                    int generated) {
    device_ = gpu.device;
    memoryProperties_ = gpu.memory;
    maxGenerated_ = std::clamp(generated, 1, kMaxGenerated);
    error = "Vulkan: could not set up the frame gen engine.";
    if (device_ == VK_NULL_HANDLE || width < 16 || height < 16) {
        error = "Invalid size or device for the frame gen engine.";
        return false;
    }
    bool ok = true;
    const auto must = [&ok](VkResult r) { ok = ok && r == VK_SUCCESS; };

    full_ = {width, height};
    for (int l = 0; l < kLevels; ++l) {
        level_[l] = halved(l == 0 ? full_ : level_[l - 1]);
        blocks_[l] = divided(level_[l], 8);
    }
    cells_ = divided(level_[0], 4);
    tileCount_ = {cells_.width + 1, cells_.height + 1};

    for (int i = 0; i < 2; ++i) {
        ok = ok && createImage(history_[i], VK_FORMAT_R8G8B8A8_UNORM, full_);
        for (int l = 0; l < kLevels; ++l) {
            ok = ok && createImage(luma_[i][l], VK_FORMAT_R8G8B8A8_UNORM, level_[l]);
        }
        ok = ok && createImage(median_[i], VK_FORMAT_R16G16B16A16_SFLOAT, blocks_[kFinest]);
        for (int l = kFinest; l < kLevels; ++l) {
            ok = ok && createImage(motion_[l][i], VK_FORMAT_R16G16B16A16_SFLOAT, blocks_[l]);
        }
    }
    ok = ok && createImage(found_, VK_FORMAT_R16G16B16A16_SFLOAT, cells_);
    ok = ok && createImage(field_, VK_FORMAT_R16G16B16A16_SFLOAT, cells_);
    ok = ok && createImage(tiles_, VK_FORMAT_R8G8B8A8_UNORM, tileCount_);
    for (int i = 0; i < maxGenerated_; ++i) {
        ok = ok && createImage(generated_[i], VK_FORMAT_R8G8B8A8_UNORM, full_);
    }
    if (!ok) return false;

    const VkBufferCreateInfo buffer{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = sizeof(Stats),
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    must(vkCreateBuffer(device_, &buffer, nullptr, &statsBuffer_));
    if (!ok) return false;
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device_, statsBuffer_, &requirements);
    const VkMemoryAllocateInfo allocate{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = memoryType(
            requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
    };
    if (allocate.memoryTypeIndex == UINT32_MAX) return false;
    must(vkAllocateMemory(device_, &allocate, nullptr, &statsMemory_));
    if (ok) must(vkBindBufferMemory(device_, statsBuffer_, statsMemory_, 0));
    void* mapped = nullptr;
    if (ok) must(vkMapMemory(device_, statsMemory_, 0, VK_WHOLE_SIZE, 0, &mapped));
    if (!ok) return false;
    *static_cast<Stats*>(mapped) = {};
    stats_ = static_cast<const Stats*>(mapped);

    VkSamplerCreateInfo sampler{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    must(vkCreateSampler(device_, &sampler, nullptr, &nearest_));
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    must(vkCreateSampler(device_, &sampler, nullptr, &linear_));

    VkDescriptorSetLayoutBinding bindings[kBindings];
    for (uint32_t i = 0; i < kBindings; ++i) {
        bindings[i] = {
            .binding = i,
            .descriptorType = i < kSamplers     ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                              : i < kStatsBinding ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                  : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    const VkDescriptorSetLayoutCreateInfo setLayout{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = kBindings,
        .pBindings = bindings,
    };
    must(vkCreateDescriptorSetLayout(device_, &setLayout, nullptr, &setLayout_));
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
    const VkPipelineLayoutCreateInfo layout{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &setLayout_,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    };
    must(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_));
    if (!ok) return false;

    const struct {
        const uint32_t* code;
        size_t size;
    } shaders[kPasses] = {
        {kIngestShader, sizeof kIngestShader}, {kDownShader, sizeof kDownShader},
        {kMatchShader, sizeof kMatchShader},   {kMatchShader, sizeof kMatchShader},
        {kMedianShader, sizeof kMedianShader}, {kFieldShader, sizeof kFieldShader},
        {kFillShader, sizeof kFillShader},     {kTilesShader, sizeof kTilesShader},
        {kWarpShader, sizeof kWarpShader},
    };
    const int32_t sparse = 1;  // constant 0 of the matching shader
    const VkSpecializationMapEntry entry{0, 0, sizeof sparse};
    const VkSpecializationInfo sparseMatch{1, &entry, sizeof sparse, &sparse};
    for (int i = 0; i < kPasses && ok; ++i) {
        VkShaderModule module = VK_NULL_HANDLE;
        const VkShaderModuleCreateInfo code{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = shaders[i].size,
            .pCode = shaders[i].code,
        };
        must(vkCreateShaderModule(device_, &code, nullptr, &module));
        if (ok) {
            const VkComputePipelineCreateInfo pipeline{
                .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                          .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                          .module = module,
                          .pName = "main",
                          .pSpecializationInfo = i == kMatchFinest ? &sparseMatch : nullptr},
                .layout = layout_,
            };
            must(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr,
                                          &pipelines_[i]));
        }
        vkDestroyShaderModule(device_, module, nullptr);
    }

    // Per history slot: the pyramid, matching both ways, then median, field and one warp per
    // generated image; fill, tiles.
    const uint32_t kSets = kIngestSets + 2 * (kLevels - 1) + 2 * (kLevels - kFinest) * 2 + 2 + 2 +
                           2 * static_cast<uint32_t>(maxGenerated_) + 1 + 1;
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSets * kSamplers},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSets * (kStatsBinding - kStorage)},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSets},
    };
    const VkDescriptorPoolCreateInfo pool{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = kSets,
        .poolSizeCount = static_cast<uint32_t>(std::size(sizes)),
        .pPoolSizes = sizes,
    };
    must(vkCreateDescriptorPool(device_, &pool, nullptr, &pool_));
    if (!ok) return false;

    const auto allocateSet = [&](VkDescriptorSet& set) {
        const VkDescriptorSetAllocateInfo info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = pool_,
            .descriptorSetCount = 1,
            .pSetLayouts = &setLayout_,
        };
        must(vkAllocateDescriptorSets(device_, &info, &set));
    };
    for (auto& set : ingestSets_) allocateSet(set);
    allocateSet(fillSet_);
    allocateSet(tileSet_);
    for (int s = 0; s < 2; ++s) {
        for (auto& set : downSets_[s]) allocateSet(set);
        for (int l = kFinest; l < kLevels; ++l) {
            for (auto& set : matchSets_[s][l]) allocateSet(set);
        }
        allocateSet(medianSets_[s]);
        allocateSet(fieldSets_[s]);
        for (int i = 0; i < maxGenerated_; ++i) allocateSet(warpSets_[s][i]);
    }
    if (!ok) return false;
    writeSets();
    error.clear();
    return true;
}

void FrameGen::destroy() {
    if (device_ == VK_NULL_HANDLE) return;
    vkDestroyDescriptorPool(device_, pool_, nullptr);
    for (const VkPipeline pipeline : pipelines_) vkDestroyPipeline(device_, pipeline, nullptr);
    vkDestroyPipelineLayout(device_, layout_, nullptr);
    vkDestroyDescriptorSetLayout(device_, setLayout_, nullptr);
    vkDestroySampler(device_, nearest_, nullptr);
    vkDestroySampler(device_, linear_, nullptr);
    vkDestroyBuffer(device_, statsBuffer_, nullptr);
    vkFreeMemory(device_, statsMemory_, nullptr);  // unmaps it
    for (int i = 0; i < 2; ++i) {
        destroyImage(history_[i]);
        destroyImage(median_[i]);
        for (int l = 0; l < kLevels; ++l) {
            destroyImage(luma_[i][l]);
            destroyImage(motion_[l][i]);
        }
    }
    destroyImage(found_);
    destroyImage(field_);
    destroyImage(tiles_);
    for (Image& image : generated_) destroyImage(image);
    *this = FrameGen();
}

void FrameGen::writeImage(VkDescriptorSet set, uint32_t binding, VkImageView view, VkSampler sampler,
                          VkImageLayout layout) const {
    const VkDescriptorImageInfo image{sampler, view, layout};
    const VkWriteDescriptorSet write{
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = set,
        .dstBinding = binding,
        .descriptorCount = 1,
        .descriptorType = binding < kSamplers ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                              : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        .pImageInfo = &image,
    };
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
}

void FrameGen::writeSampled(VkDescriptorSet set, uint32_t binding, const Image& image,
                            bool linear) const {
    writeImage(set, binding, image.view, linear ? linear_ : nearest_, VK_IMAGE_LAYOUT_GENERAL);
}

void FrameGen::writeStorage(VkDescriptorSet set, uint32_t binding, const Image& image) const {
    writeImage(set, binding, image.view, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL);
}

// Everything except the source image, which is only known when an ingest is recorded.
void FrameGen::writeSets() {
    const auto writeStats = [this](VkDescriptorSet set) {
        const VkDescriptorBufferInfo buffer{statsBuffer_, 0, VK_WHOLE_SIZE};
        const VkWriteDescriptorSet write{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = set,
            .dstBinding = kStatsBinding,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &buffer,
        };
        vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
    };
    for (const VkDescriptorSet set : ingestSets_) writeStats(set);
    writeSampled(fillSet_, 0, found_, false);
    writeStorage(fillSet_, kStorage, field_);
    writeSampled(tileSet_, 0, field_, false);
    writeStorage(tileSet_, kStorage, tiles_);
    for (int d = 0; d < 2; ++d) {
        writeSampled(medianSets_[d], 0, motion_[kFinest][d], false);
        writeStorage(medianSets_[d], kStorage, median_[d]);
    }
    for (int now = 0; now < 2; ++now) {
        const int before = now ^ 1;
        for (int l = 1; l < kLevels; ++l) {
            writeSampled(downSets_[now][l - 1], 0, luma_[now][l - 1], true);
            writeStorage(downSets_[now][l - 1], kStorage, luma_[now][l]);
        }
        for (int l = kFinest; l < kLevels; ++l) {
            for (int d = 0; d < 2; ++d) {
                const VkDescriptorSet set = matchSets_[now][l][d];
                writeSampled(set, 0, luma_[d == 0 ? before : now][l], false);
                writeSampled(set, 1, luma_[d == 0 ? now : before][l], false);
                // The coarsest level has nothing above it; the binding only has to be valid.
                writeSampled(set, 2, motion_[std::min(l + 1, kLevels - 1)][d ^ (l == kLevels - 1)], false);
                writeStorage(set, kStorage, motion_[l][d]);
            }
        }
        const VkDescriptorSet field = fieldSets_[now];
        writeSampled(field, 0, luma_[before][0], true);
        writeSampled(field, 1, luma_[now][0], true);
        writeSampled(field, 2, motion_[kFinest][0], false);
        writeSampled(field, 3, motion_[kFinest][1], false);
        writeSampled(field, 4, median_[0], false);
        writeSampled(field, 5, median_[1], false);
        writeStorage(field, kStorage, found_);
        writeStats(field);

        for (int i = 0; i < maxGenerated_; ++i) {
            const VkDescriptorSet warp = warpSets_[now][i];
            writeSampled(warp, 0, history_[before], true);
            writeSampled(warp, 1, history_[now], true);
            writeSampled(warp, 2, field_, true);
            writeSampled(warp, 3, tiles_, false);
            writeStorage(warp, kStorage, generated_[i]);
        }
    }
}

void FrameGen::dispatch(VkCommandBuffer cmd, Pass pass, VkDescriptorSet set, VkExtent2D groups,
                        const Push& push) const {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines_[pass]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
    vkCmdDispatch(cmd, groups.width, groups.height, 1);
}

void FrameGen::ingestInto(VkCommandBuffer cmd, int slot, VkImageView src, VkImageLayout layout,
                          const float uv[4]) {
    const VkDescriptorSet set = ingestSets_[ingestSet_];
    ingestSet_ = (ingestSet_ + 1) % kIngestSets;
    writeImage(set, 0, src, linear_, layout);
    writeSampled(set, 1, luma_[slot ^ 1][0], false);
    writeStorage(set, kStorage, history_[slot]);
    writeStorage(set, kStorage + 1, luma_[slot][0]);

    const Push push{{uv[0], uv[1], uv[2], uv[3]}, {}};
    dispatch(cmd, kIngest, set, divided(level_[0], kGroupSize), push);
    nextPass(cmd);
    passDone(cmd, "ingest");
    for (int l = 1; l < kLevels; ++l) {
        dispatch(cmd, kDown, downSets_[slot][l - 1], divided(level_[l], kGroupSize), {});
        nextPass(cmd);
    }
    passDone(cmd, "pyramid");
}

void FrameGen::recordIngest(VkCommandBuffer cmd, VkImageView src, VkImageLayout layout,
                            const float uv[4]) {
    if (frames_ == 0) {
        // Every image starts in GENERAL and stays there.
        VkImageMemoryBarrier barriers[32];  // 21 and the generated images, so up to 27
        uint32_t count = 0;
        const auto add = [&](const Image& image) {
            barriers[count++] = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image.image,
                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
            };
        };
        for (int i = 0; i < 2; ++i) {
            add(history_[i]);
            add(median_[i]);
            for (int l = 0; l < kLevels; ++l) add(luma_[i][l]);
            for (int l = kFinest; l < kLevels; ++l) add(motion_[l][i]);
        }
        add(found_);
        add(field_);
        add(tiles_);
        for (int i = 0; i < maxGenerated_; ++i) add(generated_[i]);
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, count, barriers);
    }
    beginWork(cmd);
    vkCmdFillBuffer(cmd, statsBuffer_, 0, sizeof(Stats), 0);
    barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

    const int slot = frames_ == 0 ? 0 : newest_ ^ 1;
    // There is no frame before the first one, so it is stored twice.
    if (frames_ == 0) ingestInto(cmd, 1, src, layout, uv);
    ingestInto(cmd, slot, src, layout, uv);
    endWork(cmd);

    newest_ = slot;
    ++frames_;
    generatedForLatest_ = false;
}

void FrameGen::recordGenerate(VkCommandBuffer cmd, const float* phases, int count) {
    count = std::min(count, maxGenerated_);
    if (frames_ == 0 || count <= 0) return;
    beginWork(cmd);
    vkCmdFillBuffer(cmd, statsBuffer_, offsetof(Stats, bad), sizeof(uint32_t), 0);
    barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);

    for (int l = kLevels - 1; l >= kFinest; --l) {
        const bool coarsest = l == kLevels - 1;
        const Pass pass = l == kFinest ? kMatchFinest : kMatch;
        const Push push{{}, {!coarsest, coarsest ? kSearchRadius : 0, kRounds[l], l == kFinest}};
        for (int d = 0; d < 2; ++d) dispatch(cmd, pass, matchSets_[newest_][l][d], blocks_[l], push);
        nextPass(cmd);
        const char* names[] = {"match0", "match1", "match2", "match3"};
        passDone(cmd, names[l]);
    }
    for (int d = 0; d < 2; ++d) {
        dispatch(cmd, kMedian, medianSets_[d], divided(blocks_[kFinest], kGroupSize), {});
    }
    nextPass(cmd);
    passDone(cmd, "median");
    dispatch(cmd, kField, fieldSets_[newest_], divided(cells_, kGroupSize), {});
    nextPass(cmd);
    passDone(cmd, "field");
    dispatch(cmd, kFill, fillSet_, divided(cells_, kGroupSize), {});
    nextPass(cmd);
    passDone(cmd, "fill");
    dispatch(cmd, kTiles, tileSet_, divided(tileCount_, kGroupSize), {});
    nextPass(cmd);
    passDone(cmd, "tiles");
    // The warps read the same images and write their own, so nothing lies between them.
    for (int i = 0; i < count; ++i) {
        const Push push{{phases[i]}, {}};
        dispatch(cmd, kWarp, warpSets_[newest_][i], divided(full_, kGroupSize), push);
    }
    endWork(cmd);
    passDone(cmd, "warp");
    generatedForLatest_ = true;
}

bool FrameGen::duplicate() const {
    return stats_ != nullptr && frames_ >= 2 && stats_->changed < kSameFrame;
}

bool FrameGen::sceneCut() const {
    return stats_ != nullptr && frames_ >= 2 && generatedForLatest_ && !duplicate() &&
           static_cast<float>(stats_->bad) >
               kCutShare * static_cast<float>(cells_.width * cells_.height);
}
