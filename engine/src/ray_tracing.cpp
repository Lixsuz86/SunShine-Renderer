#include "sunshine/ray_tracing.hpp"
#include "sunshine/device.hpp"
#include "sunshine/error.hpp"
#include "internal_types.hpp"
#include "backend/vulkan/rhi/vulkan_rhi_buffer.hpp"
#include "backend/vulkan/rhi/vulkan_rhi_texture.hpp"
#include "backend/vulkan/rhi/vulkan_rhi_sampler.hpp"

#include <glm/gtc/matrix_inverse.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <limits>
#include <vector>

namespace Sunshine {

namespace Internal {

struct alignas(16) RTBLASDesc {
    uint32_t vertexOffset{0};
    uint32_t indexOffset{0};
    uint32_t triangleCount{0};
    uint32_t pad{0};
    glm::vec4 aabbMin{0.0f};
    glm::vec4 aabbMax{0.0f};
};

struct alignas(16) RTInstanceGPU {
    glm::mat4 transform{1.0f};
    glm::mat4 invTransform{1.0f};
    RTMaterial material{};
    uint32_t blasIndex{0};
    uint32_t instanceId{0};
    uint32_t pad0{0};
    uint32_t pad1{0};
};

struct MeshEntry {
    std::vector<RTVertex> vertices;
    std::vector<uint32_t> indices;
    glm::vec3 aabbMin{0.0f};
    glm::vec3 aabbMax{0.0f};
    uint32_t vertexOffset{0};
    uint32_t indexOffset{0};
    uint32_t triangleCount{0};

    // Hardware BLAS resources
    VkAccelerationStructureKHR blas{VK_NULL_HANDLE};
    std::shared_ptr<RHI::IRHIBuffer> blasBuffer;
    uint64_t blasDeviceAddress{0};
};

struct InstanceEntry {
    glm::mat4 transform{1.0f};
    RTMaterial material{};
    uint32_t meshId{0};
};

static inline uint32_t AlignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

struct RayTracingSceneImpl {
    Device& device;
    Vulkan::VulkanContext& context;
    Vulkan::VulkanRHIDevice& rhiDevice;

    uint32_t width{1280};
    uint32_t height{720};
    bool hardwareRT{false};
    bool staticBuilt{false};
    bool outputLayoutInitialized{false};

    RayTracingShaderSet shaders;

    std::vector<MeshEntry> meshes;
    std::vector<InstanceEntry> instances;

    // Shared GPU buffers (both Hardware RT & Compute Fallback)
    std::shared_ptr<RHI::IRHIBuffer> allVerticesBuffer;
    std::shared_ptr<RHI::IRHIBuffer> allIndicesBuffer;
    std::shared_ptr<RHI::IRHIBuffer> blasDescsBuffer;

    std::array<std::shared_ptr<RHI::IRHIBuffer>, MAX_FRAMES_IN_FLIGHT> instanceGPUBuffers;
    std::array<UniformBuffer<RTFrameParams>, MAX_FRAMES_IN_FLIGHT> paramsUBOs;

    // Output Storage Image & Sampler
    Texture outputTexture;
    Sampler sampler;

    // Compute Fallback Pipeline
    ComputePipeline computePipeline;

    // Hardware Ray Tracing Objects
    VkDescriptorSetLayout rtDescriptorSetLayout{VK_NULL_HANDLE};
    VkDescriptorPool rtDescriptorPool{VK_NULL_HANDLE};
    std::array<VkDescriptorSet, MAX_FRAMES_IN_FLIGHT> rtDescriptorSets{};
    VkPipelineLayout rtPipelineLayout{VK_NULL_HANDLE};
    VkPipeline rtPipeline{VK_NULL_HANDLE};

    std::array<VkShaderModule, 5> rtShaderModules{};
    std::shared_ptr<RHI::IRHIBuffer> sbtBuffer;
    VkStridedDeviceAddressRegionKHR raygenRegion{};
    VkStridedDeviceAddressRegionKHR missRegion{};
    VkStridedDeviceAddressRegionKHR hitRegion{};
    VkStridedDeviceAddressRegionKHR callableRegion{};

    std::array<VkAccelerationStructureKHR, MAX_FRAMES_IN_FLIGHT> tlasHandles{};
    std::array<std::shared_ptr<RHI::IRHIBuffer>, MAX_FRAMES_IN_FLIGHT> tlasBuffers;
    std::array<std::shared_ptr<RHI::IRHIBuffer>, MAX_FRAMES_IN_FLIGHT> tlasScratchBuffers;
    std::array<std::shared_ptr<RHI::IRHIBuffer>, MAX_FRAMES_IN_FLIGHT> tlasInstancesBuffers;

    RayTracingSceneImpl(Device& dev, uint32_t w, uint32_t h, const RayTracingShaderSet& shaderSet)
        : device(dev),
          context(*dev.GetImpl()->context),
          rhiDevice(*dev.GetImpl()->rhiDevice),
          width(std::max(1u, w)),
          height(std::max(1u, h)),
          hardwareRT(context.IsRayTracingSupported()),
          shaders(shaderSet)
    {
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
            paramsUBOs[i] = device.CreateUniformBuffer<RTFrameParams>();
        }

        RHI::SamplerDesc sDesc{};
        sDesc.minFilter = RHI::FilterMode::Linear;
        sDesc.magFilter = RHI::FilterMode::Linear;
        sDesc.addressModeU = RHI::AddressMode::ClampToEdge;
        sDesc.addressModeV = RHI::AddressMode::ClampToEdge;
        sDesc.addressModeW = RHI::AddressMode::ClampToEdge;
        sampler = device.CreateSampler(sDesc);

        CreateOutputTexture();

        if (hardwareRT &&
            !shaders.rayGenSpirv.empty() &&
            !shaders.missSpirv.empty() &&
            !shaders.shadowMissSpirv.empty() &&
            !shaders.closestHitSpirv.empty() &&
            !shaders.anyHitSpirv.empty()) {
            InitHardwareRTPipeline();
        } else {
            hardwareRT = false;
            InitComputeFallbackPipeline();
        }
    }

    ~RayTracingSceneImpl() {
        context.WaitIdle();
        VkDevice vkDev = context.GetDevice();

        for (auto& tlas : tlasHandles) {
            if (tlas != VK_NULL_HANDLE && vkDestroyAccelerationStructureKHR) {
                vkDestroyAccelerationStructureKHR(vkDev, tlas, nullptr);
                tlas = VK_NULL_HANDLE;
            }
        }
        for (auto& mesh : meshes) {
            if (mesh.blas != VK_NULL_HANDLE && vkDestroyAccelerationStructureKHR) {
                vkDestroyAccelerationStructureKHR(vkDev, mesh.blas, nullptr);
                mesh.blas = VK_NULL_HANDLE;
            }
        }

        if (rtPipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(vkDev, rtPipeline, nullptr);
            rtPipeline = VK_NULL_HANDLE;
        }
        if (rtPipelineLayout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(vkDev, rtPipelineLayout, nullptr);
            rtPipelineLayout = VK_NULL_HANDLE;
        }
        if (rtDescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(vkDev, rtDescriptorPool, nullptr);
            rtDescriptorPool = VK_NULL_HANDLE;
        }
        if (rtDescriptorSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(vkDev, rtDescriptorSetLayout, nullptr);
            rtDescriptorSetLayout = VK_NULL_HANDLE;
        }
        for (auto& mod : rtShaderModules) {
            if (mod != VK_NULL_HANDLE) {
                vkDestroyShaderModule(vkDev, mod, nullptr);
                mod = VK_NULL_HANDLE;
            }
        }
    }

    void CreateOutputTexture() {
        RHI::TextureDesc texDesc{};
        texDesc.width = width;
        texDesc.height = height;
        texDesc.format = RHI::TextureFormat::RGBA16_FLOAT;
        texDesc.type = RHI::TextureType::Texture2D;
        texDesc.isStorage = true;
        texDesc.debugName = "RayTracingOutput";
        outputTexture = device.CreateTexture(texDesc);
        outputLayoutInitialized = true;
    }

    VkShaderModule CreateVkShaderModule(std::span<const uint32_t> code) {
        VkShaderModuleCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        ci.codeSize = code.size_bytes();
        ci.pCode = code.data();
        VkShaderModule mod = VK_NULL_HANDLE;
        VK_CHECK(vkCreateShaderModule(context.GetDevice(), &ci, nullptr, &mod));
        return mod;
    }

    void InitComputeFallbackPipeline() {
        if (shaders.computeFallbackSpirv.empty()) {
            throw GraphicsException("RayTracingScene requires computeFallbackSpirv when hardware ray tracing is unavailable!");
        }

        auto cs = device.CreateShader({
            .stage = RHI::ShaderStage::Compute,
            .spirvCode = shaders.computeFallbackSpirv,
            .entryPoint = "main"
        });

        RHI::ComputePipelineDesc desc{
            .computeShader = cs,
            .descriptorBindings = {
                { .binding = 0, .type = RHI::DescriptorType::StorageImage,         .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 1, .type = RHI::DescriptorType::CombinedImageSampler, .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 2, .type = RHI::DescriptorType::CombinedImageSampler, .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 3, .type = RHI::DescriptorType::UniformBuffer,        .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 4, .type = RHI::DescriptorType::StorageBuffer,        .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 5, .type = RHI::DescriptorType::StorageBuffer,        .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 6, .type = RHI::DescriptorType::StorageBuffer,        .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 7, .type = RHI::DescriptorType::StorageBuffer,        .stageFlags = RHI::ShaderStage::Compute, .count = 1 }
            },
            .debugName = "RayTracingComputeFallbackPipeline"
        };
        computePipeline = device.CreateComputePipeline(desc);
    }

    void InitHardwareRTPipeline() {
        VkDevice vkDev = context.GetDevice();

        // 1. Descriptor Set Layout (TLAS + StorageImage + 2 G-Buffer Samplers + UBO + 4 Geometry/Instance SSBOs)
        std::array<VkDescriptorSetLayoutBinding, 9> bindings{};
        bindings[0] = { 0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, nullptr };
        bindings[1] = { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_RAYGEN_BIT_KHR, nullptr };
        bindings[2] = { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_RAYGEN_BIT_KHR, nullptr };
        bindings[3] = { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_RAYGEN_BIT_KHR, nullptr };
        bindings[4] = { 4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR, nullptr };
        bindings[5] = { 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR, nullptr };
        bindings[6] = { 6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR, nullptr };
        bindings[7] = { 7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR, nullptr };
        bindings[8] = { 8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR, nullptr };

        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = static_cast<uint32_t>(bindings.size());
        layoutInfo.pBindings = bindings.data();
        VK_CHECK(vkCreateDescriptorSetLayout(vkDev, &layoutInfo, nullptr, &rtDescriptorSetLayout));

        std::array<VkDescriptorPoolSize, 5> poolSizes{};
        poolSizes[0] = { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, MAX_FRAMES_IN_FLIGHT };
        poolSizes[1] = { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, MAX_FRAMES_IN_FLIGHT };
        poolSizes[2] = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, MAX_FRAMES_IN_FLIGHT * 2 };
        poolSizes[3] = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, MAX_FRAMES_IN_FLIGHT };
        poolSizes[4] = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, MAX_FRAMES_IN_FLIGHT * 4 };

        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
        poolInfo.pPoolSizes = poolSizes.data();
        poolInfo.maxSets = MAX_FRAMES_IN_FLIGHT;
        VK_CHECK(vkCreateDescriptorPool(vkDev, &poolInfo, nullptr, &rtDescriptorPool));

        std::array<VkDescriptorSetLayout, MAX_FRAMES_IN_FLIGHT> layouts = { rtDescriptorSetLayout, rtDescriptorSetLayout };
        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = rtDescriptorPool;
        allocInfo.descriptorSetCount = MAX_FRAMES_IN_FLIGHT;
        allocInfo.pSetLayouts = layouts.data();
        VK_CHECK(vkAllocateDescriptorSets(vkDev, &allocInfo, rtDescriptorSets.data()));

        VkPipelineLayoutCreateInfo plInfo{};
        plInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plInfo.setLayoutCount = 1;
        plInfo.pSetLayouts = &rtDescriptorSetLayout;
        VK_CHECK(vkCreatePipelineLayout(vkDev, &plInfo, nullptr, &rtPipelineLayout));

        // 2. Shader Modules & Groups
        rtShaderModules[0] = CreateVkShaderModule(shaders.rayGenSpirv);
        rtShaderModules[1] = CreateVkShaderModule(shaders.missSpirv);
        rtShaderModules[2] = CreateVkShaderModule(shaders.shadowMissSpirv);
        rtShaderModules[3] = CreateVkShaderModule(shaders.closestHitSpirv);
        rtShaderModules[4] = CreateVkShaderModule(shaders.anyHitSpirv);

        std::array<VkPipelineShaderStageCreateInfo, 5> stages{};
        stages[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_RAYGEN_BIT_KHR, rtShaderModules[0], "main", nullptr };
        stages[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_MISS_BIT_KHR, rtShaderModules[1], "main", nullptr };
        stages[2] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_MISS_BIT_KHR, rtShaderModules[2], "main", nullptr };
        stages[3] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR, rtShaderModules[3], "main", nullptr };
        stages[4] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_ANY_HIT_BIT_KHR, rtShaderModules[4], "main", nullptr };

        std::array<VkRayTracingShaderGroupCreateInfoKHR, 4> groups{};
        // Group 0: RayGen
        groups[0].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        groups[0].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        groups[0].generalShader = 0;
        groups[0].closestHitShader = VK_SHADER_UNUSED_KHR;
        groups[0].anyHitShader = VK_SHADER_UNUSED_KHR;
        groups[0].intersectionShader = VK_SHADER_UNUSED_KHR;
        // Group 1: Miss (Primary/Reflection)
        groups[1].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        groups[1].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        groups[1].generalShader = 1;
        groups[1].closestHitShader = VK_SHADER_UNUSED_KHR;
        groups[1].anyHitShader = VK_SHADER_UNUSED_KHR;
        groups[1].intersectionShader = VK_SHADER_UNUSED_KHR;
        // Group 2: Miss (Shadow)
        groups[2].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        groups[2].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR;
        groups[2].generalShader = 2;
        groups[2].closestHitShader = VK_SHADER_UNUSED_KHR;
        groups[2].anyHitShader = VK_SHADER_UNUSED_KHR;
        groups[2].intersectionShader = VK_SHADER_UNUSED_KHR;
        // Group 3: HitGroup (ClosestHit + AnyHit)
        groups[3].sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR;
        groups[3].type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR;
        groups[3].generalShader = VK_SHADER_UNUSED_KHR;
        groups[3].closestHitShader = 3;
        groups[3].anyHitShader = 4;
        groups[3].intersectionShader = VK_SHADER_UNUSED_KHR;

        VkRayTracingPipelineCreateInfoKHR rtPipeInfo{};
        rtPipeInfo.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR;
        rtPipeInfo.stageCount = static_cast<uint32_t>(stages.size());
        rtPipeInfo.pStages = stages.data();
        rtPipeInfo.groupCount = static_cast<uint32_t>(groups.size());
        rtPipeInfo.pGroups = groups.data();
        rtPipeInfo.maxPipelineRayRecursionDepth = 2;
        rtPipeInfo.layout = rtPipelineLayout;

        VK_CHECK(vkCreateRayTracingPipelinesKHR(vkDev, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &rtPipeInfo, nullptr, &rtPipeline));

        // 3. Create Shader Binding Table (SBT)
        const auto& rtProps = context.GetRayTracingPipelineProperties();
        uint32_t handleSize = rtProps.shaderGroupHandleSize;
        uint32_t handleAlignment = rtProps.shaderGroupHandleAlignment;
        uint32_t baseAlignment = rtProps.shaderGroupBaseAlignment;

        uint32_t handleSizeAligned = AlignUp(handleSize, handleAlignment);
        uint32_t groupCount = static_cast<uint32_t>(groups.size());

        std::vector<uint8_t> handles(groupCount * handleSize);
        VK_CHECK(vkGetRayTracingShaderGroupHandlesKHR(vkDev, rtPipeline, 0, groupCount, handles.size(), handles.data()));

        uint32_t raygenOffset = 0;
        uint32_t raygenSize = AlignUp(handleSizeAligned, baseAlignment);
        uint32_t missOffset = raygenOffset + raygenSize;
        uint32_t missSize = AlignUp(handleSizeAligned * 2, baseAlignment);
        uint32_t hitOffset = missOffset + missSize;
        uint32_t hitSize = AlignUp(handleSizeAligned, baseAlignment);
        uint32_t sbtTotalSize = hitOffset + hitSize;

        std::vector<uint8_t> sbtData(sbtTotalSize, 0);
        std::memcpy(sbtData.data() + raygenOffset, handles.data() + 0 * handleSize, handleSize);
        std::memcpy(sbtData.data() + missOffset, handles.data() + 1 * handleSize, handleSize);
        std::memcpy(sbtData.data() + missOffset + handleSizeAligned, handles.data() + 2 * handleSize, handleSize);
        std::memcpy(sbtData.data() + hitOffset, handles.data() + 3 * handleSize, handleSize);

        RHI::BufferDesc sbtDesc{};
        sbtDesc.size = sbtTotalSize;
        sbtDesc.usage = RHI::BufferUsage::ShaderBindingTable;
        sbtDesc.memoryType = RHI::BufferMemoryType::CPUVisible;
        sbtDesc.debugName = "RayTracingSBT";
        sbtBuffer = rhiDevice.CreateBuffer(sbtDesc, sbtData.data());

        auto* vkSbt = dynamic_cast<Vulkan::VulkanRHIBuffer*>(sbtBuffer.get());
        uint64_t sbtAddr = vkSbt->GetDeviceAddress();

        raygenRegion = { sbtAddr + raygenOffset, raygenSize, raygenSize };
        missRegion = { sbtAddr + missOffset, handleSizeAligned, missSize };
        hitRegion = { sbtAddr + hitOffset, handleSizeAligned, hitSize };
        callableRegion = { 0, 0, 0 };
    }

    uint32_t AddMesh(std::span<const RTVertex> vertices, std::span<const uint32_t> indices) {
        if (vertices.empty() || indices.empty()) {
            throw GraphicsException("Cannot register empty mesh into RayTracingScene!");
        }

        MeshEntry entry{};
        entry.vertices.assign(vertices.begin(), vertices.end());
        entry.indices.assign(indices.begin(), indices.end());
        entry.triangleCount = static_cast<uint32_t>(indices.size() / 3);

        glm::vec3 bmin(std::numeric_limits<float>::max());
        glm::vec3 bmax(-std::numeric_limits<float>::max());
        for (const auto& v : vertices) {
            glm::vec3 p(v.posU);
            bmin = glm::min(bmin, p);
            bmax = glm::max(bmax, p);
        }
        entry.aabbMin = bmin - glm::vec3(0.001f);
        entry.aabbMax = bmax + glm::vec3(0.001f);

        uint32_t id = static_cast<uint32_t>(meshes.size());
        meshes.push_back(std::move(entry));
        staticBuilt = false;
        return id;
    }

    uint32_t AddInstance(uint32_t meshId, const glm::mat4& transform, const RTMaterial& material) {
        if (meshId >= meshes.size()) {
            throw GraphicsException("Invalid meshId passed to RayTracingScene::AddInstance!");
        }
        uint32_t id = static_cast<uint32_t>(instances.size());
        instances.push_back({ transform, material, meshId });
        return id;
    }

    void UpdateInstanceTransform(uint32_t instanceId, const glm::mat4& transform) {
        if (instanceId < instances.size()) {
            instances[instanceId].transform = transform;
        }
    }

    void BuildStaticBLAS() {
        if (staticBuilt || meshes.empty()) return;

        std::vector<RTVertex> allVerts;
        std::vector<uint32_t> allIndices;
        std::vector<RTBLASDesc> blasDescs;
        blasDescs.reserve(meshes.size());

        for (auto& m : meshes) {
            m.vertexOffset = static_cast<uint32_t>(allVerts.size());
            m.indexOffset = static_cast<uint32_t>(allIndices.size());

            allVerts.insert(allVerts.end(), m.vertices.begin(), m.vertices.end());
            allIndices.insert(allIndices.end(), m.indices.begin(), m.indices.end());

            RTBLASDesc desc{};
            desc.vertexOffset = m.vertexOffset;
            desc.indexOffset = m.indexOffset;
            desc.triangleCount = m.triangleCount;
            desc.aabbMin = glm::vec4(m.aabbMin, 0.0f);
            desc.aabbMax = glm::vec4(m.aabbMax, 0.0f);
            blasDescs.push_back(desc);
        }

        RHI::BufferUsage geomUsage = RHI::BufferUsage::Storage;
        if (hardwareRT) {
            geomUsage = geomUsage | RHI::BufferUsage::AccelerationStructureInput;
        }

        allVerticesBuffer = rhiDevice.CreateBuffer(
            { allVerts.size() * sizeof(RTVertex), geomUsage, RHI::BufferMemoryType::CPUVisible, "RTAllVertices" },
            allVerts.data());

        allIndicesBuffer = rhiDevice.CreateBuffer(
            { allIndices.size() * sizeof(uint32_t), geomUsage, RHI::BufferMemoryType::CPUVisible, "RTAllIndices" },
            allIndices.data());

        blasDescsBuffer = rhiDevice.CreateBuffer(
            { blasDescs.size() * sizeof(RTBLASDesc), RHI::BufferUsage::Storage, RHI::BufferMemoryType::CPUVisible, "RTBLASDescs" },
            blasDescs.data());

        if (hardwareRT) {
            VkDevice vkDev = context.GetDevice();
            auto* vkVerts = dynamic_cast<Vulkan::VulkanRHIBuffer*>(allVerticesBuffer.get());
            auto* vkIdxs = dynamic_cast<Vulkan::VulkanRHIBuffer*>(allIndicesBuffer.get());
            uint64_t vertBaseAddr = vkVerts->GetDeviceAddress();
            uint64_t idxBaseAddr = vkIdxs->GetDeviceAddress();

            for (auto& m : meshes) {
                VkAccelerationStructureGeometryTrianglesDataKHR triData{};
                triData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
                triData.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
                triData.vertexData.deviceAddress = vertBaseAddr + m.vertexOffset * sizeof(RTVertex);
                triData.vertexStride = sizeof(RTVertex);
                triData.maxVertex = static_cast<uint32_t>(m.vertices.size() - 1);
                triData.indexType = VK_INDEX_TYPE_UINT32;
                triData.indexData.deviceAddress = idxBaseAddr + m.indexOffset * sizeof(uint32_t);

                VkAccelerationStructureGeometryKHR geom{};
                geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
                geom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
                geom.flags = VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
                geom.geometry.triangles = triData;

                VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
                buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
                buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
                buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
                buildInfo.geometryCount = 1;
                buildInfo.pGeometries = &geom;

                uint32_t primitiveCount = m.triangleCount;
                VkAccelerationStructureBuildSizesInfoKHR sizeInfo{};
                sizeInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
                vkGetAccelerationStructureBuildSizesKHR(vkDev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &primitiveCount, &sizeInfo);

                m.blasBuffer = rhiDevice.CreateBuffer(
                    { sizeInfo.accelerationStructureSize, RHI::BufferUsage::AccelerationStructureStorage, RHI::BufferMemoryType::GPUOnly, "RT_BLAS" });

                auto* vkBlasBuf = dynamic_cast<Vulkan::VulkanRHIBuffer*>(m.blasBuffer.get());
                VkAccelerationStructureCreateInfoKHR asCreate{};
                asCreate.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
                asCreate.buffer = vkBlasBuf->GetBuffer();
                asCreate.size = sizeInfo.accelerationStructureSize;
                asCreate.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
                VK_CHECK(vkCreateAccelerationStructureKHR(vkDev, &asCreate, nullptr, &m.blas));

                auto scratchBuf = rhiDevice.CreateBuffer(
                    { sizeInfo.buildScratchSize, RHI::BufferUsage::Storage | RHI::BufferUsage::ShaderDeviceAddress, RHI::BufferMemoryType::GPUOnly, "RT_BLAS_Scratch" });
                auto* vkScratch = dynamic_cast<Vulkan::VulkanRHIBuffer*>(scratchBuf.get());

                buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
                buildInfo.dstAccelerationStructure = m.blas;
                buildInfo.scratchData.deviceAddress = vkScratch->GetDeviceAddress();

                VkAccelerationStructureBuildRangeInfoKHR rangeInfo{};
                rangeInfo.primitiveCount = primitiveCount;
                const VkAccelerationStructureBuildRangeInfoKHR* pRangeInfo = &rangeInfo;

                VkCommandBuffer cmd = context.BeginSingleTimeCommands();
                vkCmdBuildAccelerationStructuresKHR(cmd, 1, &buildInfo, &pRangeInfo);
                context.EndSingleTimeCommands(cmd);

                VkAccelerationStructureDeviceAddressInfoKHR addrInfo{};
                addrInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
                addrInfo.accelerationStructure = m.blas;
                m.blasDeviceAddress = vkGetAccelerationStructureDeviceAddressKHR(vkDev, &addrInfo);
            }
        }

        staticBuilt = true;
    }

    void EnsureInstanceBuffers(uint32_t slot) {
        size_t reqGpuBytes = std::max<size_t>(1, instances.size()) * sizeof(RTInstanceGPU);
        if (!instanceGPUBuffers[slot] || instanceGPUBuffers[slot]->GetSize() < reqGpuBytes) {
            instanceGPUBuffers[slot] = rhiDevice.CreateBuffer(
                { reqGpuBytes, RHI::BufferUsage::Storage, RHI::BufferMemoryType::CPUVisible, "RTInstancesGPU" });
        }
    }

    void Build(CommandContext& cmd) {
        BuildStaticBLAS();
        if (instances.empty()) return;

        auto* cmdImpl = cmd.m_impl;
        if (!cmdImpl) return;
        uint32_t slot = cmdImpl->frameIndex % MAX_FRAMES_IN_FLIGHT;
        EnsureInstanceBuffers(slot);

        std::vector<RTInstanceGPU> gpuInstances(instances.size());
        for (size_t i = 0; i < instances.size(); ++i) {
            gpuInstances[i].transform = instances[i].transform;
            gpuInstances[i].invTransform = glm::inverse(instances[i].transform);
            gpuInstances[i].material = instances[i].material;
            gpuInstances[i].blasIndex = instances[i].meshId;
            gpuInstances[i].instanceId = static_cast<uint32_t>(i);
        }
        instanceGPUBuffers[slot]->UpdateData(gpuInstances.data(), gpuInstances.size() * sizeof(RTInstanceGPU), 0);

        if (hardwareRT) {
            VkDevice vkDev = context.GetDevice();
            std::vector<VkAccelerationStructureInstanceKHR> vkInstances(instances.size());
            for (size_t i = 0; i < instances.size(); ++i) {
                glm::mat4 transposed = glm::transpose(instances[i].transform);
                std::memcpy(&vkInstances[i].transform, &transposed, sizeof(VkTransformMatrixKHR));
                vkInstances[i].instanceCustomIndex = static_cast<uint32_t>(i);
                vkInstances[i].mask = 0xFF;
                vkInstances[i].instanceShaderBindingTableRecordOffset = 0;
                vkInstances[i].flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
                vkInstances[i].accelerationStructureReference = meshes[instances[i].meshId].blasDeviceAddress;
            }

            size_t instBytes = vkInstances.size() * sizeof(VkAccelerationStructureInstanceKHR);
            if (!tlasInstancesBuffers[slot] || tlasInstancesBuffers[slot]->GetSize() < instBytes) {
                tlasInstancesBuffers[slot] = rhiDevice.CreateBuffer(
                    { instBytes, RHI::BufferUsage::AccelerationStructureInput, RHI::BufferMemoryType::CPUVisible, "RT_TLAS_Instances" });
            }
            tlasInstancesBuffers[slot]->UpdateData(vkInstances.data(), instBytes, 0);

            auto* vkInstBuf = dynamic_cast<Vulkan::VulkanRHIBuffer*>(tlasInstancesBuffers[slot].get());

            VkAccelerationStructureGeometryInstancesDataKHR instData{};
            instData.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
            instData.arrayOfPointers = VK_FALSE;
            instData.data.deviceAddress = vkInstBuf->GetDeviceAddress();

            VkAccelerationStructureGeometryKHR geom{};
            geom.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            geom.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
            geom.geometry.instances = instData;

            VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
            buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
            buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
            buildInfo.geometryCount = 1;
            buildInfo.pGeometries = &geom;

            uint32_t primCount = static_cast<uint32_t>(vkInstances.size());
            VkAccelerationStructureBuildSizesInfoKHR sizeInfo{};
            sizeInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
            vkGetAccelerationStructureBuildSizesKHR(vkDev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &primCount, &sizeInfo);

            if (!tlasBuffers[slot] || tlasBuffers[slot]->GetSize() < sizeInfo.accelerationStructureSize) {
                if (tlasHandles[slot] != VK_NULL_HANDLE) {
                    vkDestroyAccelerationStructureKHR(vkDev, tlasHandles[slot], nullptr);
                }
                tlasBuffers[slot] = rhiDevice.CreateBuffer(
                    { sizeInfo.accelerationStructureSize, RHI::BufferUsage::AccelerationStructureStorage, RHI::BufferMemoryType::GPUOnly, "RT_TLAS" });
                auto* vkTlasBuf = dynamic_cast<Vulkan::VulkanRHIBuffer*>(tlasBuffers[slot].get());
                VkAccelerationStructureCreateInfoKHR asCreate{};
                asCreate.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
                asCreate.buffer = vkTlasBuf->GetBuffer();
                asCreate.size = sizeInfo.accelerationStructureSize;
                asCreate.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
                VK_CHECK(vkCreateAccelerationStructureKHR(vkDev, &asCreate, nullptr, &tlasHandles[slot]));
            }

            if (!tlasScratchBuffers[slot] || tlasScratchBuffers[slot]->GetSize() < sizeInfo.buildScratchSize) {
                tlasScratchBuffers[slot] = rhiDevice.CreateBuffer(
                    { sizeInfo.buildScratchSize, RHI::BufferUsage::Storage | RHI::BufferUsage::ShaderDeviceAddress, RHI::BufferMemoryType::GPUOnly, "RT_TLAS_Scratch" });
            }

            auto* vkScratch = dynamic_cast<Vulkan::VulkanRHIBuffer*>(tlasScratchBuffers[slot].get());
            buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            buildInfo.dstAccelerationStructure = tlasHandles[slot];
            buildInfo.scratchData.deviceAddress = vkScratch->GetDeviceAddress();

            if (cmdImpl->passActive) {
                vkCmdEndRenderPass(cmdImpl->commandBuffer);
                cmdImpl->passActive = false;
            }

            VkAccelerationStructureBuildRangeInfoKHR rangeInfo{};
            rangeInfo.primitiveCount = primCount;
            const VkAccelerationStructureBuildRangeInfoKHR* pRangeInfo = &rangeInfo;

            vkCmdBuildAccelerationStructuresKHR(cmdImpl->commandBuffer, 1, &buildInfo, &pRangeInfo);

            VkMemoryBarrier asBarrier{};
            asBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            asBarrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            asBarrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            vkCmdPipelineBarrier(
                cmdImpl->commandBuffer,
                VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
                0, 1, &asBarrier, 0, nullptr, 0, nullptr
            );
        }
    }

    void TransitionOutputImage(VkCommandBuffer vkCmd, VkImageLayout oldLayout, VkImageLayout newLayout,
                               VkAccessFlags srcAccess, VkAccessFlags dstAccess,
                               VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage) {
        auto* vkOut = dynamic_cast<Vulkan::VulkanRHITexture*>(outputTexture.GetRHITexture().get());
        if (!vkOut) return;

        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout = oldLayout;
        barrier.newLayout = newLayout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = vkOut->GetImage();
        barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        barrier.srcAccessMask = srcAccess;
        barrier.dstAccessMask = dstAccess;

        vkCmdPipelineBarrier(vkCmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }

    void Trace(CommandContext& cmd, const RTFrameParams& params, const Texture& gPosition, const Texture& gNormal) {
        if (!staticBuilt || instances.empty()) return;
        auto* cmdImpl = cmd.m_impl;
        if (!cmdImpl) return;

        if (cmdImpl->passActive) {
            vkCmdEndRenderPass(cmdImpl->commandBuffer);
            cmdImpl->passActive = false;
            cmdImpl->isSecondaryPass = false;
        }

        uint32_t slot = cmdImpl->frameIndex % MAX_FRAMES_IN_FLIGHT;
        RTFrameParams localParams = params;
        localParams.instanceCount = static_cast<uint32_t>(instances.size());
        paramsUBOs[slot].Update(localParams);

        VkCommandBuffer vkCmd = cmdImpl->commandBuffer;

        // Synchronize rasterized G-Buffer writes before Compute / RayGen shader reads
        VkMemoryBarrier gbufBarrier{};
        gbufBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        gbufBarrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        gbufBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(
            vkCmd,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            hardwareRT ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 1, &gbufBarrier, 0, nullptr, 0, nullptr
        );

        // Ensure output storage image is in GENERAL layout for Compute / RayGen writes
        TransitionOutputImage(
            vkCmd,
            VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_GENERAL,
            0,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            hardwareRT ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
        );

        if (hardwareRT) {
            auto* vkOut = dynamic_cast<Vulkan::VulkanRHITexture*>(outputTexture.GetRHITexture().get());
            auto* vkPos = dynamic_cast<Vulkan::VulkanRHITexture*>(gPosition.GetRHITexture().get());
            auto* vkNorm = dynamic_cast<Vulkan::VulkanRHITexture*>(gNormal.GetRHITexture().get());
            auto* vkSamp = dynamic_cast<Vulkan::VulkanRHISampler*>(sampler.GetRHISampler().get());
            auto* vkUbo = dynamic_cast<Vulkan::VulkanRHIBuffer*>(paramsUBOs[slot].GetRHIBuffer().get());
            auto* vkVerts = dynamic_cast<Vulkan::VulkanRHIBuffer*>(allVerticesBuffer.get());
            auto* vkIdxs = dynamic_cast<Vulkan::VulkanRHIBuffer*>(allIndicesBuffer.get());
            auto* vkBlas = dynamic_cast<Vulkan::VulkanRHIBuffer*>(blasDescsBuffer.get());
            auto* vkInst = dynamic_cast<Vulkan::VulkanRHIBuffer*>(instanceGPUBuffers[slot].get());

            VkDescriptorSet ds = rtDescriptorSets[slot];

            VkWriteDescriptorSetAccelerationStructureKHR asWrite{};
            asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
            asWrite.accelerationStructureCount = 1;
            asWrite.pAccelerationStructures = &tlasHandles[slot];

            VkDescriptorImageInfo outImgInfo{ VK_NULL_HANDLE, vkOut->GetImageView(), VK_IMAGE_LAYOUT_GENERAL };
            VkDescriptorImageInfo posImgInfo{ vkSamp->GetSampler(), vkPos->GetImageView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorImageInfo normImgInfo{ vkSamp->GetSampler(), vkNorm->GetImageView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorBufferInfo uboInfo{ vkUbo->GetBuffer(), 0, sizeof(RTFrameParams) };
            VkDescriptorBufferInfo vertsInfo{ vkVerts->GetBuffer(), 0, vkVerts->GetSize() };
            VkDescriptorBufferInfo idxsInfo{ vkIdxs->GetBuffer(), 0, vkIdxs->GetSize() };
            VkDescriptorBufferInfo blasInfo{ vkBlas->GetBuffer(), 0, vkBlas->GetSize() };
            VkDescriptorBufferInfo instInfo{ vkInst->GetBuffer(), 0, vkInst->GetSize() };

            std::array<VkWriteDescriptorSet, 9> writes{};
            writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &asWrite, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, nullptr, nullptr, nullptr };
            writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outImgInfo, nullptr, nullptr };
            writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &posImgInfo, nullptr, nullptr };
            writes[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &normImgInfo, nullptr, nullptr };
            writes[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 4, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &uboInfo, nullptr };
            writes[5] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vertsInfo, nullptr };
            writes[6] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 6, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &idxsInfo, nullptr };
            writes[7] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 7, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &blasInfo, nullptr };
            writes[8] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 8, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &instInfo, nullptr };

            vkUpdateDescriptorSets(context.GetDevice(), static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

            vkCmdBindPipeline(vkCmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, rtPipeline);
            vkCmdBindDescriptorSets(vkCmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, rtPipelineLayout, 0, 1, &ds, 0, nullptr);
            vkCmdTraceRaysKHR(vkCmd, &raygenRegion, &missRegion, &hitRegion, &callableRegion, width, height, 1);
        } else {
            cmd.SetComputePipeline(computePipeline);
            cmd.SetStorageImage(0, outputTexture);
            cmd.SetTexture(1, gPosition, sampler);
            cmd.SetTexture(2, gNormal, sampler);
            cmd.SetUniformBuffer(3, paramsUBOs[slot]);
            cmd.SetStorageBufferRaw(4, allVerticesBuffer, allVerticesBuffer->GetSize(), 0);
            cmd.SetStorageBufferRaw(5, allIndicesBuffer, allIndicesBuffer->GetSize(), 0);
            cmd.SetStorageBufferRaw(6, blasDescsBuffer, blasDescsBuffer->GetSize(), 0);
            cmd.SetStorageBufferRaw(7, instanceGPUBuffers[slot], instanceGPUBuffers[slot]->GetSize(), 0);
            cmd.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        }

        // Transition output image to SHADER_READ_ONLY_OPTIMAL for fragment shader sampling
        TransitionOutputImage(
            vkCmd,
            VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT,
            hardwareRT ? VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
        );
    }

    void Resize(uint32_t w, uint32_t h) {
        w = std::max(1u, w);
        h = std::max(1u, h);
        if (w == width && h == height) return;
        context.WaitIdle();
        width = w;
        height = h;
        CreateOutputTexture();
    }
};

} // namespace Internal

RayTracingScene::RayTracingScene(Device& device, uint32_t width, uint32_t height, const RayTracingShaderSet& shaders)
    : m_impl(std::make_unique<Internal::RayTracingSceneImpl>(device, width, height, shaders)) {}

RayTracingScene::~RayTracingScene() = default;
RayTracingScene::RayTracingScene(RayTracingScene&&) noexcept = default;
RayTracingScene& RayTracingScene::operator=(RayTracingScene&&) noexcept = default;

uint32_t RayTracingScene::AddMesh(std::span<const RTVertex> vertices, std::span<const uint32_t> indices) {
    return m_impl->AddMesh(vertices, indices);
}

uint32_t RayTracingScene::AddInstance(uint32_t meshId, const glm::mat4& transform, const RTMaterial& material) {
    return m_impl->AddInstance(meshId, transform, material);
}

void RayTracingScene::UpdateInstanceTransform(uint32_t instanceId, const glm::mat4& transform) {
    m_impl->UpdateInstanceTransform(instanceId, transform);
}

void RayTracingScene::Build(CommandContext& cmd) {
    m_impl->Build(cmd);
}

void RayTracingScene::Trace(CommandContext& cmd, const RTFrameParams& params, const Texture& gPosition, const Texture& gNormal) {
    m_impl->Trace(cmd, params, gPosition, gNormal);
}

void RayTracingScene::Resize(uint32_t width, uint32_t height) {
    m_impl->Resize(width, height);
}

Texture RayTracingScene::GetOutputTexture() const {
    return m_impl->outputTexture;
}

Sampler RayTracingScene::GetSampler() const {
    return m_impl->sampler;
}

std::shared_ptr<RHI::IRHIBuffer> RayTracingScene::GetInstancesBuffer(uint32_t frameIndex) const {
    return m_impl->instanceGPUBuffers[frameIndex % Internal::MAX_FRAMES_IN_FLIGHT];
}

size_t RayTracingScene::GetInstancesBufferSize() const noexcept {
    return m_impl->instances.size() * sizeof(Internal::RTInstanceGPU);
}

bool RayTracingScene::IsHardwareAccelerated() const noexcept {
    return m_impl->hardwareRT;
}

uint32_t RayTracingScene::GetWidth() const noexcept {
    return m_impl->width;
}

uint32_t RayTracingScene::GetHeight() const noexcept {
    return m_impl->height;
}

} // namespace Sunshine
