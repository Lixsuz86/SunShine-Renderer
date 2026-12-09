#pragma once

#include "types.hpp"
#include "texture.hpp"
#include "command_context.hpp"

#include <glm/glm.hpp>
#include <memory>
#include <span>
#include <cstdint>

namespace Sunshine {

class Device;

namespace Internal {
    struct RayTracingSceneImpl;
}

/**
 * @brief 32-byte vertex layout shared seamlessly between Vulkan BLAS, Rasterizer, and Compute RT fallback.
 */
struct alignas(16) RTVertex {
    glm::vec4 posU{0.0f};    ///< xyz = local position, w = UV.x
    glm::vec4 normalV{0.0f}; ///< xyz = local normal,   w = UV.y
};

/**
 * @brief Physically-based ray tracing material properties.
 */
struct alignas(16) RTMaterial {
    glm::vec4 albedo{0.8f, 0.8f, 0.8f, 1.0f}; ///< rgb = base albedo, a = cutout threshold
    glm::vec4 params{0.2f, 0.0f, 0.0f, 0.0f}; ///< x = roughness, y = metallic, z = emissive strength, w = type (0=PBR, 1=Mirror, 2=Emissive, 3=CutoutGrid)
};

/**
 * @brief Per-frame camera, lighting, and ray tracing configuration parameters.
 */
struct alignas(16) RTFrameParams {
    glm::mat4 view{1.0f};
    glm::mat4 proj{1.0f};
    glm::mat4 invView{1.0f};
    glm::mat4 invProj{1.0f};
    glm::vec4 cameraPos{0.0f};         ///< xyz = camera world pos
    glm::vec4 lightPosRadius{0.0f};    ///< xyz = area light position, w = area light radius (for soft shadows)
    glm::vec4 lightColorIntensity{1.0f}; ///< rgb = light color, w = intensity
    uint32_t instanceCount{0};
    uint32_t softShadowSamples{4};     ///< 1 = hard shadows, 4+ = soft area light shadows
    uint32_t enableReflections{1};     ///< 1 = trace mirror/glossy reflections, 0 = off
    uint32_t enableShadows{1};         ///< 1 = trace ray shadows, 0 = off
    float time{0.0f};
    float reflectionIntensity{1.0f};
    uint32_t frameCounter{0};
    uint32_t pad0{0};
};

/**
 * @brief SPIR-V bytecode collection for both Hardware Ray Tracing Pipeline and Compute Fallback.
 */
struct RayTracingShaderSet {
    std::span<const uint32_t> rayGenSpirv;
    std::span<const uint32_t> missSpirv;
    std::span<const uint32_t> shadowMissSpirv;
    std::span<const uint32_t> closestHitSpirv;
    std::span<const uint32_t> anyHitSpirv;
    std::span<const uint32_t> computeFallbackSpirv;
};

/**
 * @brief Manages Bottom-Level (BLAS) and Top-Level (TLAS) Acceleration Structures,
 *        Shader Binding Table (SBT), and Hybrid Ray Tracing execution.
 *
 * Automatically uses Vulkan Hardware Ray Tracing (`VK_KHR_ray_tracing_pipeline`) when
 * supported by the GPU, and transparently falls back to Compute BVH/AABB Triangle Ray Tracing
 * on integrated GPUs without hardware RT cores.
 */
class RayTracingScene {
public:
    RayTracingScene(Device& device, uint32_t width, uint32_t height, const RayTracingShaderSet& shaders);
    ~RayTracingScene();

    RayTracingScene(const RayTracingScene&) = delete;
    RayTracingScene& operator=(const RayTracingScene&) = delete;
    RayTracingScene(RayTracingScene&&) noexcept;
    RayTracingScene& operator=(RayTracingScene&&) noexcept;

    /**
     * @brief Registers a triangle mesh and builds a Bottom-Level Acceleration Structure (BLAS).
     * @return Mesh/BLAS handle ID for use with AddInstance().
     */
    uint32_t AddMesh(std::span<const RTVertex> vertices, std::span<const uint32_t> indices);

    /**
     * @brief Instantiates a BLAS mesh into the Top-Level Acceleration Structure (TLAS).
     * @return Instance handle ID for dynamic per-frame transform updates.
     */
    uint32_t AddInstance(uint32_t meshId, const glm::mat4& transform, const RTMaterial& material);

    /**
     * @brief Updates the world transform of a dynamic TLAS instance.
     */
    void UpdateInstanceTransform(uint32_t instanceId, const glm::mat4& transform);

    /**
     * @brief Builds static BLAS (once) and builds/updates dynamic TLAS for the current frame.
     */
    void Build(CommandContext& cmd);

    /**
     * @brief Dispatches ray tracing (Hardware vkCmdTraceRaysKHR or Compute Fallback) using rasterized G-Buffer inputs.
     */
    void Trace(CommandContext& cmd,
               const RTFrameParams& params,
               const Texture& gPosition,
               const Texture& gNormal);

    /**
     * @brief Resizes the internal ray tracing output texture (e.g., on window resize).
     */
    void Resize(uint32_t width, uint32_t height);

    /**
     * @brief Returns the RGBA16F ray-traced output texture (rgb = reflection color, a = shadow factor).
     */
    Texture GetOutputTexture() const;

    /**
     * @brief Returns sampler suitable for reading the ray-traced output texture.
     */
    Sampler GetSampler() const;

    /**
     * @brief Returns the per-frame GPU instance buffer for hybrid rasterization/composite material lookups.
     */
    std::shared_ptr<RHI::IRHIBuffer> GetInstancesBuffer(uint32_t frameIndex) const;
    size_t GetInstancesBufferSize() const noexcept;

    /**
     * @brief Returns true if using hardware VK_KHR_ray_tracing_pipeline, false if using Compute RT fallback.
     */
    bool IsHardwareAccelerated() const noexcept;

    uint32_t GetWidth() const noexcept;
    uint32_t GetHeight() const noexcept;

private:
    std::unique_ptr<Internal::RayTracingSceneImpl> m_impl;
};

} // namespace Sunshine
