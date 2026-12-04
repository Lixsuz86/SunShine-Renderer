#include "sunshine/sunshine.hpp"
#include "shaders/gpu_driven_shaders.spv.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <iostream>
#include <vector>
#include <array>
#include <random>
#include <string>
#include <chrono>
#include <cmath>

using namespace Sunshine;

// 48-byte instance structure stored in SSBO on GPU
struct InstanceData {
    glm::vec4 posScale;     // xyz = world position, w = uniform scale
    glm::vec4 rotQuat;      // xyzw = quaternion
    glm::vec4 materialData; // x = textureId, y = roughness, z = metallic, w = boundingRadius
};

// 80-byte visible instance structure populated by compute culling
struct VisibleInstance {
    glm::mat4 model;        // 64 bytes
    uint32_t textureId;     // 4 bytes
    float roughness;        // 4 bytes
    float metallic;         // 4 bytes
    float padding;          // 4 bytes
};

struct CameraUBO {
    glm::mat4 view;
    glm::mat4 proj;
    glm::vec4 cameraPos;
};

struct CullUBO {
    glm::vec4 frustumPlanes[6]; // 96 bytes
    uint32_t totalInstances;    // 4 bytes
    uint32_t cullingEnabled;    // 4 bytes
    float orbitAngle{0.0f};     // 4 bytes
    uint32_t pad1{0};           // 4 bytes
};

struct Vertex {
    glm::vec3 pos;
    glm::vec3 normal;
    glm::vec2 uv;
};

// Global interactive camera & simulation state
static bool g_mousePressed = false;
static double g_lastMouseX = 0.0;
static double g_lastMouseY = 0.0;
static float g_yaw = -45.0f;
static float g_pitch = 28.0f;
static float g_distance = 180.0f;

static bool g_cullingEnabled = true;
static bool g_rotationPaused = false;

static void MouseButtonCallback(GLFWwindow*, int button, int action, int) {
    if (button == GLFW_MOUSE_BUTTON_LEFT) {
        g_mousePressed = (action == GLFW_PRESS);
    }
}

static void CursorPosCallback(GLFWwindow*, double xpos, double ypos) {
    if (g_mousePressed) {
        float xoffset = static_cast<float>(xpos - g_lastMouseX);
        float yoffset = static_cast<float>(g_lastMouseY - ypos);

        constexpr float sensitivity = 0.22f;
        g_yaw += xoffset * sensitivity;
        g_pitch += yoffset * sensitivity;
        g_pitch = std::clamp(g_pitch, -85.0f, 85.0f);
    }
    g_lastMouseX = xpos;
    g_lastMouseY = ypos;
}

static void ScrollCallback(GLFWwindow*, double, double yoffset) {
    g_distance -= static_cast<float>(yoffset) * 8.0f;
    g_distance = std::clamp(g_distance, 15.0f, 450.0f);
}

static void KeyCallback(GLFWwindow*, int key, int, int action, int) {
    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_F) {
            g_cullingEnabled = !g_cullingEnabled;
            std::cout << "[GPU Culling] Frustum Culling " << (g_cullingEnabled ? "ENABLED" : "DISABLED") << std::endl;
        }
        if (key == GLFW_KEY_SPACE) {
            g_rotationPaused = !g_rotationPaused;
        }
        if (key == GLFW_KEY_R) {
            g_yaw = -45.0f;
            g_pitch = 28.0f;
            g_distance = 180.0f;
        }
    }
}

// Generate procedurally displaced asteroid mesh
static void GenerateAsteroidMesh(std::vector<Vertex>& outVertices, std::vector<uint32_t>& outIndices) {
    constexpr uint32_t stacks = 18;
    constexpr uint32_t slices = 24;

    outVertices.clear();
    outIndices.clear();

    for (uint32_t i = 0; i <= stacks; ++i) {
        float theta = static_cast<float>(i) * glm::pi<float>() / static_cast<float>(stacks);
        float sinTheta = std::sin(theta);
        float cosTheta = std::cos(theta);

        for (uint32_t j = 0; j <= slices; ++j) {
            float phi = static_cast<float>(j) * glm::two_pi<float>() / static_cast<float>(slices);
            float sinPhi = std::sin(phi);
            float cosPhi = std::cos(phi);

            glm::vec3 normal(sinTheta * cosPhi, cosTheta, sinTheta * sinPhi);

            // Procedural surface crater and ridge perturbation
            float noise = 0.16f * std::sin(3.0f * theta + 4.0f * phi)
                        + 0.10f * std::cos(5.0f * theta - 3.0f * phi)
                        + 0.06f * std::sin(8.0f * theta + 7.0f * phi);
            float r = 1.0f + noise;

            glm::vec3 pos = normal * r;
            glm::vec2 uv(static_cast<float>(j) / slices, static_cast<float>(i) / stacks);

            outVertices.push_back({pos, normal, uv});
        }
    }

    for (uint32_t i = 0; i < stacks; ++i) {
        for (uint32_t j = 0; j < slices; ++j) {
            uint32_t first = i * (slices + 1) + j;
            uint32_t second = first + slices + 1;

            outIndices.push_back(first);
            outIndices.push_back(second);
            outIndices.push_back(first + 1);

            outIndices.push_back(second);
            outIndices.push_back(second + 1);
            outIndices.push_back(first + 1);
        }
    }

    // Recompute smooth perturbed normals
    for (size_t i = 0; i < outIndices.size(); i += 3) {
        uint32_t i0 = outIndices[i];
        uint32_t i1 = outIndices[i + 1];
        uint32_t i2 = outIndices[i + 2];

        glm::vec3 v0 = outVertices[i0].pos;
        glm::vec3 v1 = outVertices[i1].pos;
        glm::vec3 v2 = outVertices[i2].pos;

        glm::vec3 faceNorm = glm::cross(v1 - v0, v2 - v0);
        outVertices[i0].normal += faceNorm;
        outVertices[i1].normal += faceNorm;
        outVertices[i2].normal += faceNorm;
    }

    for (auto& v : outVertices) {
        v.normal = glm::normalize(v.normal);
    }
}

// Generate 16 distinct rock and mineral textures (64x64 RGBA8 each)
static std::vector<Texture> GenerateMineralTextures(Device& device) {
    constexpr uint32_t TEX_SIZE = 64;
    std::vector<Texture> textures;
    textures.reserve(16);

    struct MineralPreset {
        glm::vec3 baseCol;
        glm::vec3 veinCol;
        float speckleFreq;
    };

    const MineralPreset presets[16] = {
        { { 0.22f, 0.22f, 0.24f }, { 0.38f, 0.38f, 0.42f }, 12.0f }, // 0: Basalt Rock
        { { 0.65f, 0.52f, 0.50f }, { 0.25f, 0.20f, 0.20f }, 24.0f }, // 1: Granite Crust
        { { 0.55f, 0.20f, 0.12f }, { 0.75f, 0.78f, 0.82f }, 16.0f }, // 2: Iron Ore / Hematite
        { { 0.18f, 0.58f, 0.45f }, { 0.65f, 0.40f, 0.25f }, 14.0f }, // 3: Malachite / Copper
        { { 0.20f, 0.22f, 0.25f }, { 0.98f, 0.80f, 0.22f }, 10.0f }, // 4: Gold Vein Quartz
        { { 0.70f, 0.88f, 0.98f }, { 0.98f, 0.99f, 1.00f }, 8.0f  }, // 5: Glacial Space Ice
        { { 0.08f, 0.07f, 0.12f }, { 0.40f, 0.35f, 0.55f }, 6.0f  }, // 6: Glossy Obsidian
        { { 0.35f, 0.48f, 0.20f }, { 0.18f, 0.25f, 0.10f }, 18.0f }, // 7: Olivine / Peridotite
        { { 0.88f, 0.78f, 0.18f }, { 0.52f, 0.35f, 0.10f }, 15.0f }, // 8: Sulfur Mineral
        { { 0.12f, 0.12f, 0.13f }, { 0.40f, 0.38f, 0.35f }, 22.0f }, // 9: Carbon Chondrite
        { { 0.12f, 0.25f, 0.72f }, { 0.85f, 0.75f, 0.30f }, 11.0f }, // 10: Lapis Lazuli / Cobalt
        { { 0.48f, 0.20f, 0.65f }, { 0.80f, 0.65f, 0.92f }, 13.0f }, // 11: Amethyst Crystal
        { { 0.72f, 0.12f, 0.15f }, { 0.28f, 0.08f, 0.10f }, 17.0f }, // 12: Crimson Cinnabar
        { { 0.60f, 0.62f, 0.65f }, { 0.85f, 0.87f, 0.90f }, 28.0f }, // 13: Lunar Regolith
        { { 0.15f, 0.62f, 0.35f }, { 0.40f, 0.85f, 0.55f }, 9.0f  }, // 14: Emerald Jadeite
        { { 0.18f, 0.15f, 0.15f }, { 1.00f, 0.45f, 0.08f }, 7.0f  }  // 15: Molten Magma Crust
    };

    std::vector<uint8_t> pixels(TEX_SIZE * TEX_SIZE * 4);

    for (int t = 0; t < 16; ++t) {
        const auto& p = presets[t];
        for (uint32_t y = 0; y < TEX_SIZE; ++y) {
            float v = static_cast<float>(y) / TEX_SIZE;
            for (uint32_t x = 0; x < TEX_SIZE; ++x) {
                float u = static_cast<float>(x) / TEX_SIZE;

                // Multi-frequency procedural noise pattern
                float n1 = std::sin(u * p.speckleFreq * 6.28f) * std::cos(v * p.speckleFreq * 6.28f);
                float n2 = std::sin((u + v) * (p.speckleFreq * 0.5f) * 6.28f);
                float vein = std::abs(std::sin((u * 3.0f - v * 2.0f) * 6.28f + n2 * 1.5f));
                vein = std::pow(1.0f - std::clamp(vein, 0.0f, 1.0f), 4.0f);

                float factor = std::clamp(n1 * 0.35f + vein * 0.75f, 0.0f, 1.0f);
                glm::vec3 col = glm::mix(p.baseCol, p.veinCol, factor);

                size_t idx = (y * TEX_SIZE + x) * 4;
                pixels[idx + 0] = static_cast<uint8_t>(std::clamp(col.r * 255.0f, 0.0f, 255.0f));
                pixels[idx + 1] = static_cast<uint8_t>(std::clamp(col.g * 255.0f, 0.0f, 255.0f));
                pixels[idx + 2] = static_cast<uint8_t>(std::clamp(col.b * 255.0f, 0.0f, 255.0f));
                pixels[idx + 3] = 255;
            }
        }

        textures.push_back(device.CreateTexture2D(TEX_SIZE, TEX_SIZE, pixels.data(), RHI::TextureFormat::RGBA8_UNORM));
    }

    return textures;
}

// Extract 6 frustum planes from ViewProj matrix (Gribb-Hartmann method)
static std::array<glm::vec4, 6> ExtractFrustumPlanes(const glm::mat4& vp) {
    std::array<glm::vec4, 6> planes;
    glm::vec4 r0(vp[0][0], vp[1][0], vp[2][0], vp[3][0]);
    glm::vec4 r1(vp[0][1], vp[1][1], vp[2][1], vp[3][1]);
    glm::vec4 r2(vp[0][2], vp[1][2], vp[2][2], vp[3][2]);
    glm::vec4 r3(vp[0][3], vp[1][3], vp[2][3], vp[3][3]);

    planes[0] = r3 + r0; // Left
    planes[1] = r3 - r0; // Right
    planes[2] = r3 + r1; // Bottom
    planes[3] = r3 - r1; // Top
    planes[4] = r2;      // Near (Vulkan depth 0..1)
    planes[5] = r3 - r2; // Far

    for (auto& p : planes) {
        float len = glm::length(glm::vec3(p));
        if (len > 0.00001f) {
            p /= len;
        }
    }
    return planes;
}

int main() {
    std::cout << "========================================================\n"
              << " Sunshine Renderer - Phase 12: GPU-Driven Rendering\n"
              << " & Bindless Texture Architecture (50,000+ Objects, 1 Call)\n"
              << " Controls: Left Mouse Drag = Orbit Camera | Scroll = Zoom\n"
              << "           F = Toggle GPU Frustum Culling ON / OFF\n"
              << "           Space = Pause Ring Orbit | R = Reset Camera\n"
              << "========================================================" << std::endl;

    if (!glfwInit()) {
        std::cerr << "Failed to initialize GLFW" << std::endl;
        return -1;
    }

    constexpr uint32_t WIDTH = 1280;
    constexpr uint32_t HEIGHT = 720;
    constexpr uint32_t TOTAL_ASTEROIDS = 50000;

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    GLFWwindow* window = glfwCreateWindow(WIDTH, HEIGHT, "Sunshine Renderer - Phase 12 (GPU-Driven Rendering)", nullptr, nullptr);
    if (!window) {
        std::cerr << "Failed to create GLFW window" << std::endl;
        glfwTerminate();
        return -1;
    }

    glfwSetMouseButtonCallback(window, MouseButtonCallback);
    glfwSetCursorPosCallback(window, CursorPosCallback);
    glfwSetScrollCallback(window, ScrollCallback);
    glfwSetKeyCallback(window, KeyCallback);

    try {
        Device device({.enableValidation = true, .applicationName = "Sunshine GPU-Driven Asteroids"});
        SwapchainContext swapchain(device, window);

        // 1. Generate Asteroid Geometry
        std::vector<Vertex> meshVertices;
        std::vector<uint32_t> meshIndices;
        GenerateAsteroidMesh(meshVertices, meshIndices);
        uint32_t asteroidIndexCount = static_cast<uint32_t>(meshIndices.size());

        auto asteroidVBO = device.CreateVertexBuffer(meshVertices);
        auto asteroidIBO = device.CreateIndexBuffer(meshIndices);

        std::cout << "[Sunshine Engine] Asteroid mesh generated: " 
                  << meshVertices.size() << " vertices, " << asteroidIndexCount << " indices." << std::endl;

        // 2. Generate 16 Bindless Mineral Textures & Sampler
        std::vector<Texture> asteroidTextures = GenerateMineralTextures(device);
        RHI::SamplerDesc samplerDesc{};
        samplerDesc.magFilter = RHI::FilterMode::Linear;
        samplerDesc.minFilter = RHI::FilterMode::Linear;
        samplerDesc.addressModeU = RHI::AddressMode::Repeat;
        samplerDesc.addressModeV = RHI::AddressMode::Repeat;
        samplerDesc.addressModeW = RHI::AddressMode::Repeat;
        auto linearSampler = device.CreateSampler(samplerDesc);
        std::cout << "[Sunshine Engine] 16 Procedural Bindless mineral textures initialized." << std::endl;

        // 3. Initialize 50,000 Asteroids in Keplerian Torus Ring
        std::vector<InstanceData> initialInstances(TOTAL_ASTEROIDS);
        std::mt19937 rng(1337);
        std::uniform_real_distribution<float> distAngle(0.0f, glm::two_pi<float>());
        std::uniform_real_distribution<float> distRadiusNorm(0.0f, 1.0f);
        std::uniform_real_distribution<float> distHeightNorm(-1.0f, 1.0f);
        std::uniform_real_distribution<float> distScale(0.35f, 2.8f);
        std::uniform_real_distribution<float> distRot(-1.0f, 1.0f);
        std::uniform_int_distribution<int> distTex(0, 15);
        std::uniform_real_distribution<float> distRough(0.25f, 0.90f);
        std::uniform_real_distribution<float> distMetal(0.0f, 0.75f);

        constexpr float R_INNER = 35.0f;
        constexpr float R_OUTER = 220.0f;

        for (uint32_t i = 0; i < TOTAL_ASTEROIDS; ++i) {
            float angle = distAngle(rng);
            float rNorm = distRadiusNorm(rng);
            float r = R_INNER + (R_OUTER - R_INNER) * std::sqrt(rNorm);

            float rCenter = 0.5f * (R_INNER + R_OUTER);
            float diskThickness = 16.0f * (1.0f - std::abs(r - rCenter) / (0.5f * (R_OUTER - R_INNER) + 10.0f));
            float y = distHeightNorm(rng) * diskThickness;

            float x = r * std::cos(angle);
            float z = r * std::sin(angle);

            // Power-law scale: many small, few massive rocks
            float s = distScale(rng);
            if (s > 1.8f && distRadiusNorm(rng) > 0.3f) {
                s *= 0.6f;
            }

            // Random rotation quaternion
            glm::quat q = glm::normalize(glm::quat(distRot(rng), distRot(rng), distRot(rng), distRot(rng)));

            initialInstances[i].posScale = glm::vec4(x, y, z, s);
            initialInstances[i].rotQuat = glm::vec4(q.x, q.y, q.z, q.w);
            initialInstances[i].materialData = glm::vec4(
                static_cast<float>(distTex(rng)),
                distRough(rng),
                distMetal(rng),
                1.30f // Bounding sphere radius multiplier
            );
        }

        // 4. Create SSBOs & Double-Buffered Per-Frame Buffers (MAX_FRAMES_IN_FLIGHT = 2)
        auto allInstancesSSBO = device.CreateStorageBuffer<InstanceData>(
            TOTAL_ASTEROIDS, initialInstances.data(), RHI::BufferUsage::Vertex
        );

        RHI::DrawIndexedIndirectCommand initCmd{};
        initCmd.indexCount = asteroidIndexCount;
        initCmd.instanceCount = 0;
        initCmd.firstIndex = 0;
        initCmd.vertexOffset = 0;
        initCmd.firstInstance = 0;

        std::array<StorageBuffer<VisibleInstance>, 2> visibleInstancesSSBOs = {
            device.CreateStorageBuffer<VisibleInstance>(TOTAL_ASTEROIDS, nullptr, RHI::BufferUsage::Vertex),
            device.CreateStorageBuffer<VisibleInstance>(TOTAL_ASTEROIDS, nullptr, RHI::BufferUsage::Vertex)
        };

        std::array<StorageBuffer<RHI::DrawIndexedIndirectCommand>, 2> indirectDrawBuffers = {
            device.CreateStorageBuffer<RHI::DrawIndexedIndirectCommand>(1, &initCmd, RHI::BufferUsage::Indirect),
            device.CreateStorageBuffer<RHI::DrawIndexedIndirectCommand>(1, &initCmd, RHI::BufferUsage::Indirect)
        };

        // 5. Create Double-Buffered Uniform Buffers
        CullUBO cullData{};
        cullData.totalInstances = TOTAL_ASTEROIDS;
        cullData.cullingEnabled = 1;
        std::array<UniformBuffer<CullUBO>, 2> cullUBOs = {
            device.CreateUniformBuffer<CullUBO>(&cullData),
            device.CreateUniformBuffer<CullUBO>(&cullData)
        };

        CameraUBO camData{};
        std::array<UniformBuffer<CameraUBO>, 2> cameraUBOs = {
            device.CreateUniformBuffer<CameraUBO>(&camData),
            device.CreateUniformBuffer<CameraUBO>(&camData)
        };

        // 6. Create Compute Pipeline for Frustum Culling
        RHI::ShaderDesc compShaderDesc{
            .stage = RHI::ShaderStage::Compute,
            .spirvCode = Shaders::CullComputeSPIRV,
            .entryPoint = "main"
        };
        auto computeShader = device.CreateShader(compShaderDesc);

        RHI::ComputePipelineDesc compPipeDesc{
            .computeShader = computeShader,
            .descriptorBindings = {
                { .binding = 0, .type = RHI::DescriptorType::StorageBuffer, .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 1, .type = RHI::DescriptorType::StorageBuffer, .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 2, .type = RHI::DescriptorType::StorageBuffer, .stageFlags = RHI::ShaderStage::Compute, .count = 1 },
                { .binding = 3, .type = RHI::DescriptorType::UniformBuffer, .stageFlags = RHI::ShaderStage::Compute, .count = 1 }
            },
            .debugName = "FrustumCullComputePipeline"
        };
        auto cullPipeline = device.CreateComputePipeline(compPipeDesc);

        // 7. Create Graphics Pipeline for Bindless Indirect Drawing
        RHI::ShaderDesc vertShaderDesc{
            .stage = RHI::ShaderStage::Vertex,
            .spirvCode = Shaders::GPUDrivenVertSPIRV,
            .entryPoint = "main"
        };
        auto vertShader = device.CreateShader(vertShaderDesc);

        RHI::ShaderDesc fragShaderDesc{
            .stage = RHI::ShaderStage::Fragment,
            .spirvCode = Shaders::GPUDrivenFragSPIRV,
            .entryPoint = "main"
        };
        auto fragShader = device.CreateShader(fragShaderDesc);

        RHI::VertexLayout asteroidLayout{};
        asteroidLayout.stride = sizeof(Vertex);
        asteroidLayout.bindings = {
            { .binding = 0, .stride = sizeof(Vertex), .inputRate = RHI::VertexInputRate::PerVertex }
        };
        asteroidLayout.attributes = {
            { .location = 0, .format = RHI::VertexFormat::Float3, .offset = offsetof(Vertex, pos), .binding = 0 },
            { .location = 1, .format = RHI::VertexFormat::Float3, .offset = offsetof(Vertex, normal), .binding = 0 },
            { .location = 2, .format = RHI::VertexFormat::Float2, .offset = offsetof(Vertex, uv), .binding = 0 }
        };

        RHI::PipelineDesc graphicsPipeDesc{
            .vertexShader = vertShader,
            .fragmentShader = fragShader,
            .vertexLayout = asteroidLayout,
            .topology = RHI::PrimitiveTopology::TriangleList,
            .rasterizer = { .cullMode = RHI::CullMode::Back, .frontFace = RHI::FrontFace::CounterClockwise },
            .blend = { .blendEnable = false },
            .depthStencil = { .depthTestEnable = true, .depthWriteEnable = true, .depthCompareOp = RHI::CompareOp::LessOrEqual },
            .descriptorBindings = {
                { .binding = 0, .type = RHI::DescriptorType::UniformBuffer, .stageFlags = RHI::ShaderStage::Vertex | RHI::ShaderStage::Fragment, .count = 1 },
                { .binding = 1, .type = RHI::DescriptorType::StorageBuffer, .stageFlags = RHI::ShaderStage::Vertex, .count = 1 },
                { .binding = 2, .type = RHI::DescriptorType::CombinedImageSampler, .stageFlags = RHI::ShaderStage::Fragment, .count = 16 }
            },
            .colorAttachmentCount = 1,
            .debugName = "GPUDrivenAsteroidsGraphicsPipeline"
        };
        auto graphicsPipeline = device.CreatePipeline(graphicsPipeDesc);

        std::cout << "[Sunshine Engine] Pipelines ready. Starting 50,000 asteroid simulation loop..." << std::endl;

        // 8. Main Render Loop
        auto lastTime = std::chrono::high_resolution_clock::now();
        auto lastTitleTime = lastTime;
        float orbitAngle = 0.0f;
        uint32_t frameCounter = 0;
        uint32_t lastVisibleCount = TOTAL_ASTEROIDS;

        while (!glfwWindowShouldClose(window)) {
            glfwPollEvents();

            auto currentTime = std::chrono::high_resolution_clock::now();
            float dt = std::chrono::duration<float>(currentTime - lastTime).count();
            lastTime = currentTime;
            dt = std::clamp(dt, 0.001f, 0.05f);

            if (!g_rotationPaused) {
                orbitAngle += dt * 0.08f;
            }

            // Window Title Telemetry
            frameCounter++;
            float titleElapsed = std::chrono::duration<float>(currentTime - lastTitleTime).count();
            if (titleElapsed >= 0.12f) {
                float fps = frameCounter / titleElapsed;
                float ms = (1000.0f / (fps > 0.0001f ? fps : 1.0f));

                uint32_t culledCount = (TOTAL_ASTEROIDS >= lastVisibleCount) ? (TOTAL_ASTEROIDS - lastVisibleCount) : 0;

                std::string title = "Sunshine Renderer | 50,000 Asteroids | Draw Calls: 1 (Indirect) | "
                                    "Culling: [" + std::string(g_cullingEnabled ? "ON" : "OFF") + "] | "
                                    "Visible: " + std::to_string(lastVisibleCount) + " | "
                                    "Culled: " + std::to_string(culledCount) + " | "
                                    "FPS: " + std::to_string(static_cast<int>(fps + 0.5f)) + " (" +
                                    std::to_string(ms).substr(0, 4) + " ms) | 16 Bindless Textures";

                glfwSetWindowTitle(window, title.c_str());
                frameCounter = 0;
                lastTitleTime = currentTime;
            }

            // Update Camera & Projections
            int fbWidth = 0, fbHeight = 0;
            glfwGetFramebufferSize(window, &fbWidth, &fbHeight);
            if (fbWidth == 0 || fbHeight == 0) continue;

            float radYaw = glm::radians(g_yaw);
            float radPitch = glm::radians(g_pitch);
            glm::vec3 camPos{
                g_distance * std::cos(radPitch) * std::cos(radYaw),
                g_distance * std::sin(radPitch),
                g_distance * std::cos(radPitch) * std::sin(radYaw)
            };

            camData.view = glm::lookAt(camPos, glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            camData.proj = glm::perspective(glm::radians(55.0f), static_cast<float>(fbWidth) / static_cast<float>(fbHeight), 0.5f, 600.0f);
            camData.proj[1][1] *= -1.0f; // Invert Y for Vulkan NDC
            camData.cameraPos = glm::vec4(camPos, 1.0f);

            // Compute Frustum Planes
            glm::mat4 vp = camData.proj * camData.view;
            auto planes = ExtractFrustumPlanes(vp);
            for (int i = 0; i < 6; ++i) {
                cullData.frustumPlanes[i] = planes[i];
            }
            cullData.totalInstances = TOTAL_ASTEROIDS;
            cullData.cullingEnabled = g_cullingEnabled ? 1 : 0;
            cullData.orbitAngle = orbitAngle;

            // Begin Frame (waits for this frame slot's in-flight fence)
            auto frameOpt = device.BeginFrame(swapchain);
            if (!frameOpt) continue;
            auto& frame = *frameOpt;
            const uint32_t slot = frame.GetFrameIndex() % 2;

            // Readback completed GPU telemetry from this frame slot before resetting
            RHI::DrawIndexedIndirectCommand executedCmd{};
            indirectDrawBuffers[slot].Read(executedCmd);
            if (executedCmd.instanceCount <= TOTAL_ASTEROIDS) {
                lastVisibleCount = executedCmd.instanceCount;
            }

            // Update per-frame buffers safely after fence wait
            cameraUBOs[slot].Update(camData);
            cullUBOs[slot].Update(cullData);
            initCmd.instanceCount = 0;
            indirectDrawBuffers[slot].Update(&initCmd, sizeof(initCmd));

            auto& cmd = frame.GetCommandContext();

            // ================================================================
            // PASS 1: GPU Compute Frustum Culling
            // ================================================================
            cmd.SetComputePipeline(cullPipeline);
            cmd.SetStorageBuffer(0, allInstancesSSBO);
            cmd.SetStorageBuffer(1, visibleInstancesSSBOs[slot]);
            cmd.SetStorageBuffer(2, indirectDrawBuffers[slot]);
            cmd.SetUniformBuffer(3, cullUBOs[slot]);
            cmd.Dispatch((TOTAL_ASTEROIDS + 255) / 256, 1, 1);

            // Barrier: Compute writes -> Vertex Buffer & Indirect Command reads
            cmd.ComputeToGraphicsBarrier();

            // ================================================================
            // PASS 2: GPU-Driven Indirect Draw Call (1 Draw Call for 50,000 Asteroids)
            // ================================================================
            cmd.Clear(Color(0.012f, 0.012f, 0.026f, 1.0f)); // Cosmic deep space void
            cmd.SetPipeline(graphicsPipeline);
            cmd.SetVertexBuffer(0, asteroidVBO);
            cmd.SetIndexBuffer(asteroidIBO);
            cmd.SetUniformBuffer(0, cameraUBOs[slot]);
            cmd.SetStorageBuffer(1, visibleInstancesSSBOs[slot]);
            cmd.SetTextureArray(2, asteroidTextures, linearSampler);
            cmd.DrawIndexedIndirect(indirectDrawBuffers[slot]);
            cmd.EndPass();

            device.SubmitFrame(frame);
        }

        device.WaitIdle();
    }
    catch (const std::exception& e) {
        std::cerr << "\n[Sunshine Fatal Exception]: " << e.what() << std::endl;
        glfwDestroyWindow(window);
        glfwTerminate();
        return -1;
    }

    glfwDestroyWindow(window);
    glfwTerminate();
    std::cout << "[Sunshine Engine] Graceful shutdown completed." << std::endl;
    return 0;
}
