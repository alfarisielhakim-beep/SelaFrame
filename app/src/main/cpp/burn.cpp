#include "burn.h"

#include <algorithm>

namespace {

const uint32_t kShader[] =
#include "burn.comp.inc"
    ;

constexpr uint32_t kGroups = 256;  // times local_size_x 64: one float each
constexpr VkDeviceSize kBufferSize = kGroups * 64 * sizeof(float);
constexpr uint64_t kTimeoutNs = 2'000'000'000;

}  // namespace

bool GpuTimer::create(VkDevice device) {
    const VkQueryPoolCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TIMESTAMP,
        .queryCount = 3,  // begin, end, split
    };
    return vkCreateQueryPool(device, &info, nullptr, &pool) == VK_SUCCESS;
}

void GpuTimer::destroy(VkDevice device) {
    vkDestroyQueryPool(device, pool, nullptr);
    pool = VK_NULL_HANDLE;
}

void GpuTimer::begin(VkCommandBuffer command) const {
    vkCmdResetQueryPool(command, pool, 0, 3);
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, pool, 0);
}

void GpuTimer::split(VkCommandBuffer command) const {
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, 2);
}

void GpuTimer::end(VkCommandBuffer command) const {
    vkCmdWriteTimestamp(command, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pool, 1);
}

bool GpuTimer::read(const VkContext& vk, double& ms) const {
    if (vk.timestampValidBits == 0) return false;
    uint64_t ticks[2] = {};
    if (vkGetQueryPoolResults(vk.device, pool, 0, 2, sizeof ticks, ticks, sizeof ticks[0],
                              VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return false;
    }
    const uint64_t mask = vk.timestampValidBits >= 64 ? ~0ull : (1ull << vk.timestampValidBits) - 1;
    ms = static_cast<double>((ticks[1] - ticks[0]) & mask) * vk.timestampPeriod / 1e6;
    return true;
}

bool GpuTimer::readSplit(const VkContext& vk, double& beforeMs, double& afterMs) const {
    if (vk.timestampValidBits == 0) return false;
    uint64_t ticks[3] = {};
    if (vkGetQueryPoolResults(vk.device, pool, 0, 3, sizeof ticks, ticks, sizeof ticks[0],
                              VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return false;
    }
    const uint64_t mask = vk.timestampValidBits >= 64 ? ~0ull : (1ull << vk.timestampValidBits) - 1;
    beforeMs = static_cast<double>((ticks[2] - ticks[0]) & mask) * vk.timestampPeriod / 1e6;
    afterMs = static_cast<double>((ticks[1] - ticks[2]) & mask) * vk.timestampPeriod / 1e6;
    return true;
}

bool Burn::init(const VkContext& vk, std::string& error) {
    device_ = vk.device;
    error = "Vulkan: could not set up the GPU load.";
    if (vk.timestampValidBits == 0) {
        error = "The GPU has no timestamps, so the load cannot be measured.";
        return false;
    }
    bool ok = true;
    const auto must = [&ok](VkResult r) { ok = ok && r == VK_SUCCESS; };

    const VkDescriptorSetLayoutBinding binding{
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    };
    const VkDescriptorSetLayoutCreateInfo setLayout{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    must(vkCreateDescriptorSetLayout(device_, &setLayout, nullptr, &setLayout_));
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t)};
    const VkPipelineLayoutCreateInfo layout{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &setLayout_,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    };
    must(vkCreatePipelineLayout(device_, &layout, nullptr, &layout_));
    if (!ok) return false;

    VkShaderModule module = VK_NULL_HANDLE;
    const VkShaderModuleCreateInfo code{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = sizeof kShader,
        .pCode = kShader,
    };
    must(vkCreateShaderModule(device_, &code, nullptr, &module));
    if (ok) {
        const VkComputePipelineCreateInfo pipeline{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                      .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                      .module = module,
                      .pName = "main"},
            .layout = layout_,
        };
        must(vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline, nullptr, &pipeline_));
    }
    vkDestroyShaderModule(device_, module, nullptr);

    const VkBufferCreateInfo buffer{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = kBufferSize,
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    must(vkCreateBuffer(device_, &buffer, nullptr, &buffer_));
    if (!ok) return false;
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device_, buffer_, &requirements);
    const VkMemoryAllocateInfo allocate{
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = vk.memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    must(vkAllocateMemory(device_, &allocate, nullptr, &memory_));
    if (ok) must(vkBindBufferMemory(device_, buffer_, memory_, 0));

    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    const VkDescriptorPoolCreateInfo pool{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &size,
    };
    must(vkCreateDescriptorPool(device_, &pool, nullptr, &descriptorPool_));
    const VkCommandPoolCreateInfo commandPool{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = vk.family,
    };
    must(vkCreateCommandPool(device_, &commandPool, nullptr, &commandPool_));
    const VkFenceCreateInfo fence{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    must(vkCreateFence(device_, &fence, nullptr, &fence_));
    ok = ok && timer_.create(device_);
    if (!ok) return false;

    const VkDescriptorSetAllocateInfo set{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = descriptorPool_,
        .descriptorSetCount = 1,
        .pSetLayouts = &setLayout_,
    };
    must(vkAllocateDescriptorSets(device_, &set, &set_));
    const VkCommandBufferAllocateInfo command{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commandPool_,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    must(vkAllocateCommandBuffers(device_, &command, &command_));
    if (!ok) return false;

    const VkDescriptorBufferInfo storage{buffer_, 0, VK_WHOLE_SIZE};
    const VkWriteDescriptorSet write{
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = set_,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &storage,
    };
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);

    // Start from zeros instead of whatever the memory holds.
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    must(vkBeginCommandBuffer(command_, &begin));
    if (!ok) return false;
    vkCmdFillBuffer(command_, buffer_, 0, VK_WHOLE_SIZE, 0);
    const VkMemoryBarrier filled{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
    };
    vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &filled, 0, nullptr, 0, nullptr);
    must(vkEndCommandBuffer(command_));
    return ok && submitAndWait(vk);
}

void Burn::destroy(VkDevice device) {
    if (device == VK_NULL_HANDLE) return;
    timer_.destroy(device);
    vkDestroyFence(device, fence_, nullptr);
    vkDestroyCommandPool(device, commandPool_, nullptr);
    vkDestroyDescriptorPool(device, descriptorPool_, nullptr);
    vkDestroyBuffer(device, buffer_, nullptr);
    vkFreeMemory(device, memory_, nullptr);
    vkDestroyPipeline(device, pipeline_, nullptr);
    vkDestroyPipelineLayout(device, layout_, nullptr);
    vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    *this = Burn();
}

bool Burn::record(uint32_t iterations) {
    const VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (vkBeginCommandBuffer(command_, &begin) != VK_SUCCESS) return false;
    timer_.begin(command_);
    vkCmdBindPipeline(command_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(command_, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    const VkMemoryBarrier chain{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
    };
    for (uint32_t left = iterations; left > 0;) {
        const uint32_t count = std::min(left, kMaxIterationsPerDispatch);
        left -= count;
        // Each dispatch continues from the values the previous one stored.
        vkCmdPipelineBarrier(command_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &chain, 0, nullptr, 0, nullptr);
        vkCmdPushConstants(command_, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof count, &count);
        vkCmdDispatch(command_, kGroups, 1, 1);
    }
    timer_.end(command_);
    return vkEndCommandBuffer(command_) == VK_SUCCESS;
}

bool Burn::submitAndWait(const VkContext& vk) {
    const VkSubmitInfo submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &command_,
    };
    if (vkQueueSubmit(vk.queue, 1, &submit, fence_) != VK_SUCCESS) return false;
    if (vkWaitForFences(vk.device, 1, &fence_, VK_TRUE, kTimeoutNs) != VK_SUCCESS) return false;
    return vkResetFences(vk.device, 1, &fence_) == VK_SUCCESS;
}

bool Burn::run(const VkContext& vk, uint32_t iterations, double& ms) {
    return record(iterations) && submitAndWait(vk) && readMs(vk, ms);
}
