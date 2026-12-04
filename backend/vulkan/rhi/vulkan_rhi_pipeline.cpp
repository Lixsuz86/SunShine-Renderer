#include "vulkan_rhi_pipeline.hpp"
#include "vulkan_rhi_shader.hpp"
#include "backend/vulkan/vulkan_context.hpp"
#include "sunshine/error.hpp"
#include <array>

namespace Sunshine::Vulkan {

VkFormat VulkanRHIPipeline::ConvertVertexFormat(RHI::VertexFormat format) {
    switch (format) {
        case RHI::VertexFormat::Float:  return VK_FORMAT_R32_SFLOAT;
        case RHI::VertexFormat::Float2: return VK_FORMAT_R32G32_SFLOAT;
        case RHI::VertexFormat::Float3: return VK_FORMAT_R32G32B32_SFLOAT;
        case RHI::VertexFormat::Float4: return VK_FORMAT_R32G32B32A32_SFLOAT;
        default: return VK_FORMAT_UNDEFINED;
    }
}

VkPrimitiveTopology VulkanRHIPipeline::ConvertTopology(RHI::PrimitiveTopology topology) {
    switch (topology) {
        case RHI::PrimitiveTopology::TriangleList:  return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        case RHI::PrimitiveTopology::TriangleStrip: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case RHI::PrimitiveTopology::LineList:       return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case RHI::PrimitiveTopology::PointList:      return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

VkCullModeFlags VulkanRHIPipeline::ConvertCullMode(RHI::CullMode mode) {
    switch (mode) {
        case RHI::CullMode::None:  return VK_CULL_MODE_NONE;
        case RHI::CullMode::Front: return VK_CULL_MODE_FRONT_BIT;
        case RHI::CullMode::Back:  return VK_CULL_MODE_BACK_BIT;
        default: return VK_CULL_MODE_NONE;
    }
}

VkFrontFace VulkanRHIPipeline::ConvertFrontFace(RHI::FrontFace face) {
    switch (face) {
        case RHI::FrontFace::CounterClockwise: return VK_FRONT_FACE_COUNTER_CLOCKWISE;
        case RHI::FrontFace::Clockwise:        return VK_FRONT_FACE_CLOCKWISE;
        default: return VK_FRONT_FACE_COUNTER_CLOCKWISE;
    }
}

VkPolygonMode VulkanRHIPipeline::ConvertPolygonMode(RHI::PolygonMode mode) {
    switch (mode) {
        case RHI::PolygonMode::Fill:  return VK_POLYGON_MODE_FILL;
        case RHI::PolygonMode::Line:  return VK_POLYGON_MODE_LINE;
        case RHI::PolygonMode::Point: return VK_POLYGON_MODE_POINT;
        default: return VK_POLYGON_MODE_FILL;
    }
}

VkCompareOp VulkanRHIPipeline::ConvertCompareOp(RHI::CompareOp op) {
    switch (op) {
        case RHI::CompareOp::Never:          return VK_COMPARE_OP_NEVER;
        case RHI::CompareOp::Less:           return VK_COMPARE_OP_LESS;
        case RHI::CompareOp::Equal:          return VK_COMPARE_OP_EQUAL;
        case RHI::CompareOp::LessOrEqual:    return VK_COMPARE_OP_LESS_OR_EQUAL;
        case RHI::CompareOp::Greater:        return VK_COMPARE_OP_GREATER;
        case RHI::CompareOp::NotEqual:       return VK_COMPARE_OP_NOT_EQUAL;
        case RHI::CompareOp::GreaterOrEqual: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        case RHI::CompareOp::Always:         return VK_COMPARE_OP_ALWAYS;
        default:                             return VK_COMPARE_OP_LESS;
    }
}

VulkanRHIPipeline::VulkanRHIPipeline(VulkanContext& context, VkRenderPass compatibleRenderPass, const RHI::PipelineDesc& desc)
    : m_context(context), m_desc(desc) 
{
    VkDevice device = m_context.GetDevice();

    // 1. Shader Stages
    std::vector<VkPipelineShaderStageCreateInfo> shaderStages;
    if (desc.vertexShader) {
        auto* vkVS = dynamic_cast<VulkanRHIShader*>(desc.vertexShader.get());
        if (!vkVS) throw GraphicsException("Invalid vertex shader passed to VulkanRHIPipeline!");

        VkPipelineShaderStageCreateInfo stageInfo{};
        stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stageInfo.stage = VK_SHADER_STAGE_VERTEX_BIT;
        stageInfo.module = vkVS->GetModule();
        stageInfo.pName = vkVS->GetEntryPoint().c_str();
        shaderStages.push_back(stageInfo);
    } else {
        throw GraphicsException("PipelineDesc requires a valid vertexShader!");
    }

    if (desc.fragmentShader) {
        auto* vkFS = dynamic_cast<VulkanRHIShader*>(desc.fragmentShader.get());
        if (!vkFS) throw GraphicsException("Invalid fragment shader passed to VulkanRHIPipeline!");

        VkPipelineShaderStageCreateInfo stageInfo{};
        stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stageInfo.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stageInfo.module = vkFS->GetModule();
        stageInfo.pName = vkFS->GetEntryPoint().c_str();
        shaderStages.push_back(stageInfo);
    }

    // 2. Vertex Input State
    std::vector<VkVertexInputBindingDescription> bindingDescriptions;
    if (!desc.vertexLayout.bindings.empty()) {
        bindingDescriptions.reserve(desc.vertexLayout.bindings.size());
        for (const auto& b : desc.vertexLayout.bindings) {
            VkVertexInputBindingDescription bd{};
            bd.binding = b.binding;
            bd.stride = b.stride;
            bd.inputRate = (b.inputRate == RHI::VertexInputRate::PerInstance) ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX;
            bindingDescriptions.push_back(bd);
        }
    } else if (desc.vertexLayout.stride > 0) {
        VkVertexInputBindingDescription bd{};
        bd.binding = 0;
        bd.stride = desc.vertexLayout.stride;
        bd.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        bindingDescriptions.push_back(bd);
    }

    std::vector<VkVertexInputAttributeDescription> attributeDescriptions;
    attributeDescriptions.reserve(desc.vertexLayout.attributes.size());

    for (const auto& attr : desc.vertexLayout.attributes) {
        VkVertexInputAttributeDescription attrDesc{};
        attrDesc.binding = attr.binding;
        attrDesc.location = attr.location;
        attrDesc.format = ConvertVertexFormat(attr.format);
        attrDesc.offset = attr.offset;
        attributeDescriptions.push_back(attrDesc);
    }

    VkPipelineVertexInputStateCreateInfo vertexInputInfo{};
    vertexInputInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInputInfo.vertexBindingDescriptionCount = static_cast<uint32_t>(bindingDescriptions.size());
    vertexInputInfo.pVertexBindingDescriptions = bindingDescriptions.empty() ? nullptr : bindingDescriptions.data();
    vertexInputInfo.vertexAttributeDescriptionCount = static_cast<uint32_t>(attributeDescriptions.size());
    vertexInputInfo.pVertexAttributeDescriptions = attributeDescriptions.empty() ? nullptr : attributeDescriptions.data();

    // 3. Input Assembly
    VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
    inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    inputAssembly.topology = ConvertTopology(desc.topology);
    inputAssembly.primitiveRestartEnable = VK_FALSE;

    // 4. Viewport State (dynamic)
    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount = 1;

    // 5. Dynamic States
    std::array<VkDynamicState, 2> dynamicStates = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR
    };

    VkPipelineDynamicStateCreateInfo dynamicStateInfo{};
    dynamicStateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicStateInfo.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
    dynamicStateInfo.pDynamicStates = dynamicStates.data();

    // 6. Rasterizer
    VkPipelineRasterizationStateCreateInfo rasterizer{};
    rasterizer.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rasterizer.depthClampEnable = VK_FALSE;
    rasterizer.rasterizerDiscardEnable = VK_FALSE;
    rasterizer.polygonMode = ConvertPolygonMode(desc.rasterizer.polygonMode);
    rasterizer.lineWidth = 1.0f;
    rasterizer.cullMode = ConvertCullMode(desc.rasterizer.cullMode);
    rasterizer.frontFace = ConvertFrontFace(desc.rasterizer.frontFace);
    rasterizer.depthBiasEnable = desc.rasterizer.depthBiasEnable ? VK_TRUE : VK_FALSE;
    rasterizer.depthBiasConstantFactor = desc.rasterizer.depthBiasConstantFactor;
    rasterizer.depthBiasClamp = desc.rasterizer.depthBiasClamp;
    rasterizer.depthBiasSlopeFactor = desc.rasterizer.depthBiasSlopeFactor;

    // 7. Multisampling
    VkPipelineMultisampleStateCreateInfo multisampling{};
    multisampling.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisampling.sampleShadingEnable = VK_FALSE;
    multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // 8. Depth & Stencil
    VkPipelineDepthStencilStateCreateInfo depthStencil{};
    depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depthStencil.depthTestEnable = desc.depthStencil.depthTestEnable ? VK_TRUE : VK_FALSE;
    depthStencil.depthWriteEnable = desc.depthStencil.depthWriteEnable ? VK_TRUE : VK_FALSE;
    depthStencil.depthCompareOp = ConvertCompareOp(desc.depthStencil.depthCompareOp);
    depthStencil.depthBoundsTestEnable = VK_FALSE;
    depthStencil.stencilTestEnable = VK_FALSE;

    // 9. Color Blending
    VkPipelineColorBlendAttachmentState colorBlendAttachment{};
    colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    colorBlendAttachment.blendEnable = desc.blend.blendEnable ? VK_TRUE : VK_FALSE;
    if (desc.blend.blendEnable) {
        colorBlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        colorBlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        colorBlendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
        colorBlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        colorBlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        colorBlendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }

    VkPipelineColorBlendStateCreateInfo colorBlending{};
    colorBlending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlending.logicOpEnable = VK_FALSE;
    if (desc.colorAttachmentCount == 0) {
        colorBlending.attachmentCount = 0;
        colorBlending.pAttachments = nullptr;
    } else {
        colorBlending.attachmentCount = 1;
        colorBlending.pAttachments = &colorBlendAttachment;
    }

    // 10. Descriptor Set Layout & Pool
    if (!desc.descriptorBindings.empty()) {
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        bindings.reserve(desc.descriptorBindings.size());
        std::vector<VkDescriptorBindingFlags> bindingFlags;
        bindingFlags.reserve(desc.descriptorBindings.size());
        bool hasArrayBinding = false;

        uint32_t totalUBO = 0;
        uint32_t totalSampler = 0;
        uint32_t totalSSBO = 0;
        uint32_t maxBindingIdx = 0;

        for (const auto& b : desc.descriptorBindings) {
            maxBindingIdx = std::max(maxBindingIdx, b.binding);
            VkDescriptorSetLayoutBinding binding{};
            binding.binding = b.binding;
            uint32_t descCount = b.count > 0 ? b.count : 1;
            binding.descriptorCount = descCount;

            VkDescriptorBindingFlags flags = 0;
            if (descCount > 1) {
                flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
                hasArrayBinding = true;
            }
            bindingFlags.push_back(flags);

            if (b.type == RHI::DescriptorType::UniformBuffer) {
                binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
                totalUBO += descCount;
            } else if (b.type == RHI::DescriptorType::StorageBuffer) {
                binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                totalSSBO += descCount;
            } else {
                binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                totalSampler += descCount;
            }
            binding.stageFlags = 0;
            if (b.stageFlags & RHI::ShaderStage::Vertex)   binding.stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;
            if (b.stageFlags & RHI::ShaderStage::Fragment) binding.stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
            if (b.stageFlags & RHI::ShaderStage::Compute)  binding.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
            binding.pImmutableSamplers = nullptr;
            bindings.push_back(binding);
        }

        VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{};
        flagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        flagsInfo.bindingCount = static_cast<uint32_t>(bindingFlags.size());
        flagsInfo.pBindingFlags = bindingFlags.data();

        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        layoutInfo.pBindings = bindings.data();
        if (hasArrayBinding) {
            layoutInfo.pNext = &flagsInfo;
        }

        VK_CHECK(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_descriptorSetLayout));

        constexpr uint32_t TOTAL_POOL_SETS = MAX_FRAMES * SETS_PER_FRAME;
        std::array<VkDescriptorPoolSize, 3> poolSizes{};
        poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        poolSizes[0].descriptorCount = TOTAL_POOL_SETS * std::max(1u, totalUBO);
        poolSizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        poolSizes[1].descriptorCount = TOTAL_POOL_SETS * std::max(1u, totalSampler);
        poolSizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        poolSizes[2].descriptorCount = TOTAL_POOL_SETS * std::max(1u, totalSSBO);

        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
        poolInfo.pPoolSizes = poolSizes.data();
        poolInfo.maxSets = TOTAL_POOL_SETS;

        VK_CHECK(vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool));

        std::vector<VkDescriptorSetLayout> layouts(TOTAL_POOL_SETS, m_descriptorSetLayout);
        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = TOTAL_POOL_SETS;
        allocInfo.pSetLayouts = layouts.data();

        std::vector<VkDescriptorSet> allSets(TOTAL_POOL_SETS);
        VK_CHECK(vkAllocateDescriptorSets(device, &allocInfo, allSets.data()));

        for (uint32_t f = 0; f < MAX_FRAMES; ++f) {
            m_frameStates[f].sets.assign(
                allSets.begin() + f * SETS_PER_FRAME,
                allSets.begin() + (f + 1) * SETS_PER_FRAME
            );
            m_frameStates[f].cachedBindings.resize(maxBindingIdx + 1);
        }
    }

    // 11. Pipeline Layout
    VkPipelineLayoutCreateInfo pipelineLayoutInfo{};
    pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    if (m_descriptorSetLayout != VK_NULL_HANDLE) {
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &m_descriptorSetLayout;
    } else {
        pipelineLayoutInfo.setLayoutCount = 0;
        pipelineLayoutInfo.pSetLayouts = nullptr;
    }
    VK_CHECK(vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_pipelineLayout));

    // 12. Create Graphics Pipeline
    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.stageCount = static_cast<uint32_t>(shaderStages.size());
    pipelineInfo.pStages = shaderStages.data();
    pipelineInfo.pVertexInputState = &vertexInputInfo;
    pipelineInfo.pInputAssemblyState = &inputAssembly;
    pipelineInfo.pViewportState = &viewportState;
    pipelineInfo.pRasterizationState = &rasterizer;
    pipelineInfo.pMultisampleState = &multisampling;
    pipelineInfo.pDepthStencilState = &depthStencil;
    pipelineInfo.pColorBlendState = &colorBlending;
    pipelineInfo.pDynamicState = &dynamicStateInfo;
    pipelineInfo.layout = m_pipelineLayout;
    pipelineInfo.renderPass = compatibleRenderPass;
    pipelineInfo.subpass = 0;

    VK_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_pipeline));
}

VulkanRHIPipeline::~VulkanRHIPipeline() {
    VkDevice device = m_context.GetDevice();
    if (m_pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, m_pipeline, nullptr);
        m_pipeline = VK_NULL_HANDLE;
    }
    if (m_pipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
    }
    if (m_descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
    }
    if (m_descriptorSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, m_descriptorSetLayout, nullptr);
        m_descriptorSetLayout = VK_NULL_HANDLE;
    }
}

void VulkanRHIPipeline::EnsureFrameReset(FrameDescriptorState& state, uint64_t frameGeneration) {
    if (frameGeneration != 0 && state.lastFrameGen != frameGeneration) {
        state.lastFrameGen = frameGeneration;
        state.cursor = 0;
        state.usedCurrentSet = false;
        state.dirty = true;
    }
}

VkDescriptorSet VulkanRHIPipeline::AcquireDescriptorSet(uint32_t frameIndex, uint64_t frameGeneration) {
    if (m_descriptorSetLayout == VK_NULL_HANDLE) return VK_NULL_HANDLE;

    std::lock_guard<std::mutex> lock(m_descriptorMutex);
    auto& state = m_frameStates[frameIndex % MAX_FRAMES];
    if (state.sets.empty()) return VK_NULL_HANDLE;

    EnsureFrameReset(state, frameGeneration);

    if (state.dirty) {
        if (state.usedCurrentSet && state.cursor + 1 < state.sets.size()) {
            state.cursor++;
        }

        VkDescriptorSet ds = state.sets[state.cursor];
        std::vector<VkWriteDescriptorSet> writes;
        writes.reserve(state.cachedBindings.size());

        for (uint32_t b = 0; b < static_cast<uint32_t>(state.cachedBindings.size()); ++b) {
            const auto& cb = state.cachedBindings[b];
            if (!cb.valid) continue;

            VkWriteDescriptorSet w{};
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = ds;
            w.dstBinding = b;
            w.dstArrayElement = 0;
            w.descriptorType = cb.type;

            if (cb.type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || cb.type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) {
                w.descriptorCount = 1;
                w.pBufferInfo = &cb.bufferInfo;
            } else {
                w.descriptorCount = static_cast<uint32_t>(cb.imageInfos.size());
                w.pImageInfo = cb.imageInfos.data();
            }
            writes.push_back(w);
        }

        if (!writes.empty()) {
            vkUpdateDescriptorSets(m_context.GetDevice(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
        }

        state.dirty = false;
        state.usedCurrentSet = true;
        return ds;
    }

    return state.sets[state.cursor];
}

void VulkanRHIPipeline::UpdateUniformBuffer(uint32_t binding, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range, uint32_t frameIndex) {
    std::lock_guard<std::mutex> lock(m_descriptorMutex);
    auto& state = m_frameStates[frameIndex % MAX_FRAMES];
    if (binding >= state.cachedBindings.size()) return;

    auto& cb = state.cachedBindings[binding];
    cb.valid = true;
    cb.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    cb.bufferInfo.buffer = buffer;
    cb.bufferInfo.offset = offset;
    cb.bufferInfo.range = range;
    state.dirty = true;
}

void VulkanRHIPipeline::UpdateStorageBuffer(uint32_t binding, VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range, uint32_t frameIndex) {
    std::lock_guard<std::mutex> lock(m_descriptorMutex);
    auto& state = m_frameStates[frameIndex % MAX_FRAMES];
    if (binding >= state.cachedBindings.size()) return;

    auto& cb = state.cachedBindings[binding];
    cb.valid = true;
    cb.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    cb.bufferInfo.buffer = buffer;
    cb.bufferInfo.offset = offset;
    cb.bufferInfo.range = range;
    state.dirty = true;
}

void VulkanRHIPipeline::UpdateTexture(uint32_t binding, VkImageView imageView, VkSampler sampler, uint32_t frameIndex) {
    std::lock_guard<std::mutex> lock(m_descriptorMutex);
    auto& state = m_frameStates[frameIndex % MAX_FRAMES];
    if (binding >= state.cachedBindings.size()) return;

    auto& cb = state.cachedBindings[binding];
    cb.valid = true;
    cb.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    cb.imageInfos.resize(1);
    cb.imageInfos[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    cb.imageInfos[0].imageView = imageView;
    cb.imageInfos[0].sampler = sampler;
    state.dirty = true;
}

void VulkanRHIPipeline::UpdateTextureArray(uint32_t binding, const std::vector<VkImageView>& imageViews, VkSampler sampler, uint32_t frameIndex) {
    if (imageViews.empty()) return;
    std::lock_guard<std::mutex> lock(m_descriptorMutex);
    auto& state = m_frameStates[frameIndex % MAX_FRAMES];
    if (binding >= state.cachedBindings.size()) return;

    auto& cb = state.cachedBindings[binding];
    cb.valid = true;
    cb.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    cb.imageInfos.resize(imageViews.size());
    for (size_t i = 0; i < imageViews.size(); ++i) {
        cb.imageInfos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        cb.imageInfos[i].imageView = imageViews[i];
        cb.imageInfos[i].sampler = sampler;
    }
    state.dirty = true;
}

} // namespace Sunshine::Vulkan
