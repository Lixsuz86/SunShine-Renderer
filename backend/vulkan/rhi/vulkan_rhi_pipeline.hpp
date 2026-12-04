#pragma once

#include "sunshine/rhi/rhi_pipeline.hpp"
#include "backend/vulkan/vulkan_common.hpp"
#include <array>
#include <mutex>

namespace Sunshine::Vulkan {

class VulkanContext;

class VulkanRHIPipeline : public RHI::IRHIPipeline {
public:
    VulkanRHIPipeline(VulkanContext& context, VkRenderPass compatibleRenderPass, const RHI::PipelineDesc& desc);
    ~VulkanRHIPipeline() override;

    VulkanRHIPipeline(const VulkanRHIPipeline&) = delete;
    VulkanRHIPipeline& operator=(const VulkanRHIPipeline&) = delete;

    const RHI::PipelineDesc& GetDesc() const noexcept override { return m_desc; }

    VkPipeline GetPipeline() const noexcept { return m_pipeline; }
    VkPipelineLayout GetPipelineLayout() const noexcept { return m_pipelineLayout; }
    VkDescriptorSetLayout GetDescriptorSetLayout() const noexcept { return m_descriptorSetLayout; }

    bool HasDescriptorSet() const noexcept { return m_descriptorSetLayout != VK_NULL_HANDLE; }
    VkDescriptorSet AcquireDescriptorSet(uint32_t frameIndex, uint64_t frameGeneration);

    void UpdateUniformBuffer(uint32_t binding, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range, uint32_t frameIndex);
    void UpdateStorageBuffer(uint32_t binding, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range, uint32_t frameIndex);
    void UpdateTexture(uint32_t binding, VkImageView imageView, VkSampler sampler, uint32_t frameIndex);
    void UpdateTextureArray(uint32_t binding, const std::vector<VkImageView>& imageViews, VkSampler sampler, uint32_t frameIndex);

private:
    static constexpr uint32_t MAX_FRAMES = 2;
    static constexpr uint32_t SETS_PER_FRAME = 64;

    struct CachedBinding {
        bool valid{false};
        VkDescriptorType type{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER};
        VkDescriptorBufferInfo bufferInfo{};
        std::vector<VkDescriptorImageInfo> imageInfos;
    };

    struct FrameDescriptorState {
        std::vector<VkDescriptorSet> sets;
        std::vector<CachedBinding> cachedBindings;
        uint32_t cursor{0};
        uint64_t lastFrameGen{0};
        bool dirty{true};
        bool usedCurrentSet{false};
    };

    void EnsureFrameReset(FrameDescriptorState& state, uint64_t frameGeneration);

    static VkFormat ConvertVertexFormat(RHI::VertexFormat format);
    static VkPrimitiveTopology ConvertTopology(RHI::PrimitiveTopology topology);
    static VkCullModeFlags ConvertCullMode(RHI::CullMode mode);
    static VkFrontFace ConvertFrontFace(RHI::FrontFace face);
    static VkPolygonMode ConvertPolygonMode(RHI::PolygonMode mode);
    static VkCompareOp ConvertCompareOp(RHI::CompareOp op);

    VulkanContext& m_context;
    RHI::PipelineDesc m_desc;
    VkDescriptorSetLayout m_descriptorSetLayout{VK_NULL_HANDLE};
    VkDescriptorPool m_descriptorPool{VK_NULL_HANDLE};
    std::array<FrameDescriptorState, MAX_FRAMES> m_frameStates;
    mutable std::mutex m_descriptorMutex;
    VkPipelineLayout m_pipelineLayout{VK_NULL_HANDLE};
    VkPipeline m_pipeline{VK_NULL_HANDLE};
};

} // namespace Sunshine::Vulkan
