#include "sunshine/sunshine.hpp"
#include "shaders/rt_shaders.spv.hpp"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <vector>

using namespace Sunshine;

struct alignas(16) SceneUBO {
    glm::mat4 view;
    glm::mat4 proj;
};

struct alignas(16) DrawUBO {
    glm::mat4 model;
    uint32_t instanceId;
    uint32_t passMode;
    float roughness;
    uint32_t materialType;
};

struct MeshBuffers {
    uint32_t blasId{0};
    VertexBuffer vbo;
    IndexBuffer ibo;
    uint32_t indexCount{0};
};

struct SceneObject {
    glm::mat4 model{1.0f};
    RTMaterial material{};
    uint32_t meshIdx{0};
    uint32_t tlasInstanceId{0};
};

// Camera & Interactive Toggle State
static bool g_mousePressed = false;
static double g_lastMouseX = 0.0;
static double g_lastMouseY = 0.0;
static float g_yaw = 28.0f;
static float g_pitch = 22.0f;
static float g_distance = 13.5f;

static int g_shadowMode = 2; // 0 = OFF, 1 = Hard (1 ray), 2 = Soft Area Light (4 rays)
static bool g_reflectionsEnabled = true;
static bool g_animationPaused = false;

static void MouseButtonCallback(GLFWwindow*, int button, int action, int) {
    if (button == GLFW_MOUSE_BUTTON_LEFT) {
        g_mousePressed = (action == GLFW_PRESS);
    }
}

static void CursorPosCallback(GLFWwindow*, double xpos, double ypos) {
    if (g_mousePressed) {
        float xoffset = static_cast<float>(xpos - g_lastMouseX);
        float yoffset = static_cast<float>(g_lastMouseY - ypos);
        constexpr float sensitivity = 0.25f;
        g_yaw += xoffset * sensitivity;
        g_pitch += yoffset * sensitivity;
        g_pitch = std::clamp(g_pitch, 5.0f, 82.0f);
    }
    g_lastMouseX = xpos;
    g_lastMouseY = ypos;
}

static void ScrollCallback(GLFWwindow*, double, double yoffset) {
    g_distance -= static_cast<float>(yoffset) * 1.1f;
    g_distance = std::clamp(g_distance, 4.0f, 35.0f);
}

static void KeyCallback(GLFWwindow*, int key, int, int action, int) {
    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_S) {
            g_shadowMode = (g_shadowMode + 1) % 3;
            const char* names[] = { "OFF", "HARD (1-Ray)", "SOFT AREA LIGHT (4-Rays)" };
            std::cout << "[Ray Tracing] Shadows: " << names[g_shadowMode] << std::endl;
        }
        if (key == GLFW_KEY_M) {
            g_reflectionsEnabled = !g_reflectionsEnabled;
            std::cout << "[Ray Tracing] Mirror Reflections: " << (g_reflectionsEnabled ? "ON" : "OFF") << std::endl;
        }
        if (key == GLFW_KEY_SPACE) {
            g_animationPaused = !g_animationPaused;
        }
        if (key == GLFW_KEY_R) {
            g_yaw = 28.0f;
            g_pitch = 22.0f;
            g_distance = 13.5f;
        }
    }
}

static void CreatePlaneMesh(float halfSize, std::vector<RTVertex>& outV, std::vector<uint32_t>& outI) {
    outV = {
        { {-halfSize, 0.0f, -halfSize, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f} },
        { {-halfSize, 0.0f,  halfSize, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f} },
        { { halfSize, 0.0f,  halfSize, 1.0f}, {0.0f, 1.0f, 0.0f, 1.0f} },
        { { halfSize, 0.0f, -halfSize, 1.0f}, {0.0f, 1.0f, 0.0f, 0.0f} }
    };
    outI = { 0, 1, 2, 0, 2, 3 };
}

static void CreateCubeMesh(float halfExtent, std::vector<RTVertex>& outV, std::vector<uint32_t>& outI) {
    outV.clear();
    outI.clear();
    struct Face { glm::vec3 n, u, v; };
    const Face faces[6] = {
        { { 0, 0, 1}, { 1, 0, 0}, { 0, 1, 0} },
        { { 0, 0,-1}, {-1, 0, 0}, { 0, 1, 0} },
        { { 1, 0, 0}, { 0, 0,-1}, { 0, 1, 0} },
        { {-1, 0, 0}, { 0, 0, 1}, { 0, 1, 0} },
        { { 0, 1, 0}, { 1, 0, 0}, { 0, 0,-1} },
        { { 0,-1, 0}, { 1, 0, 0}, { 0, 0, 1} }
    };
    for (int f = 0; f < 6; ++f) {
        uint32_t base = static_cast<uint32_t>(outV.size());
        glm::vec3 c = faces[f].n * halfExtent;
        glm::vec3 u = faces[f].u * halfExtent;
        glm::vec3 v = faces[f].v * halfExtent;
        outV.push_back({ glm::vec4(c - u - v, 0.0f), glm::vec4(faces[f].n, 0.0f) });
        outV.push_back({ glm::vec4(c + u - v, 1.0f), glm::vec4(faces[f].n, 0.0f) });
        outV.push_back({ glm::vec4(c + u + v, 1.0f), glm::vec4(faces[f].n, 1.0f) });
        outV.push_back({ glm::vec4(c - u + v, 0.0f), glm::vec4(faces[f].n, 1.0f) });
        outI.insert(outI.end(), { base + 0, base + 1, base + 2, base + 0, base + 2, base + 3 });
    }
}

static void CreateSphereMesh(float radius, uint32_t stacks, uint32_t slices, std::vector<RTVertex>& outV, std::vector<uint32_t>& outI) {
    outV.clear();
    outI.clear();
    for (uint32_t i = 0; i <= stacks; ++i) {
        float theta = static_cast<float>(i) * glm::pi<float>() / static_cast<float>(stacks);
        float st = std::sin(theta);
        float ct = std::cos(theta);
        for (uint32_t j = 0; j <= slices; ++j) {
            float phi = static_cast<float>(j) * glm::two_pi<float>() / static_cast<float>(slices);
            glm::vec3 n(st * std::cos(phi), ct, st * std::sin(phi));
            outV.push_back({
                glm::vec4(n * radius, static_cast<float>(j) / slices),
                glm::vec4(n, static_cast<float>(i) / stacks)
            });
        }
    }
    for (uint32_t i = 0; i < stacks; ++i) {
        for (uint32_t j = 0; j < slices; ++j) {
            uint32_t a = i * (slices + 1) + j;
            uint32_t b = a + slices + 1;
            outI.insert(outI.end(), { a, b, a + 1, b, b + 1, a + 1 });
        }
    }
}

static void CreateOctahedronMesh(float radius, std::vector<RTVertex>& outV, std::vector<uint32_t>& outI) {
    outV.clear();
    outI.clear();
    const glm::vec3 pts[6] = {
        { 0,  radius, 0}, { 0, -radius, 0},
        { radius, 0, 0},  {-radius, 0, 0},
        { 0, 0,  radius}, { 0, 0, -radius}
    };
    const uint32_t tris[8][3] = {
        {0, 4, 2}, {0, 2, 5}, {0, 5, 3}, {0, 3, 4},
        {1, 2, 4}, {1, 5, 2}, {1, 3, 5}, {1, 4, 3}
    };
    for (int t = 0; t < 8; ++t) {
        glm::vec3 p0 = pts[tris[t][0]], p1 = pts[tris[t][1]], p2 = pts[tris[t][2]];
        glm::vec3 n = glm::normalize(glm::cross(p1 - p0, p2 - p0));
        uint32_t base = static_cast<uint32_t>(outV.size());
        outV.push_back({ glm::vec4(p0, 0.0f), glm::vec4(n, 0.0f) });
        outV.push_back({ glm::vec4(p1, 1.0f), glm::vec4(n, 0.0f) });
        outV.push_back({ glm::vec4(p2, 0.5f), glm::vec4(n, 1.0f) });
        outI.insert(outI.end(), { base, base + 1, base + 2 });
    }
}

int main() {
    std::cout << "========================================================\n"
              << " Sunshine Renderer - Phase 13: Hybrid Ray Tracing\n"
              << " BLAS/TLAS + Ray-Traced Soft Shadows & Mirror Reflections\n"
              << " Controls: Left Mouse Drag = Orbit | Scroll = Zoom\n"
              << "           S = Cycle Shadows (Soft 4x / Hard 1x / OFF)\n"
              << "           M = Toggle Mirror Reflections ON / OFF\n"
              << "           Space = Pause Animation | R = Reset Camera\n"
              << "========================================================" << std::endl;

    if (!glfwInit()) {
        std::cerr << "Failed to initialize GLFW" << std::endl;
        return -1;
    }

    constexpr uint32_t INIT_WIDTH = 1280;
    constexpr uint32_t INIT_HEIGHT = 720;

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    GLFWwindow* window = glfwCreateWindow(INIT_WIDTH, INIT_HEIGHT, "Sunshine Renderer - Phase 13 (Ray Tracing)", nullptr, nullptr);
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
        Device device({ .enableValidation = true, .applicationName = "Sunshine Hybrid Ray Tracing" });
        SwapchainContext swapchain(device, window);

        const bool hwRT = device.IsRayTracingSupported();
        std::cout << "[Sunshine Engine] Ray Tracing Backend: "
                  << (hwRT ? "Hardware VK_KHR_ray_tracing_pipeline" : "Compute BVH/Triangle Ray Tracing Fallback (Integrated GPU Friendly)")
                  << std::endl;

        // 1. Initialize RayTracingScene (BLAS/TLAS + Hardware RT Pipeline / Compute Fallback)
        RayTracingShaderSet rtShaders{
            .rayGenSpirv          = Shaders::RTRayGenSPIRV,
            .missSpirv            = Shaders::RTMissSPIRV,
            .shadowMissSpirv      = Shaders::RTShadowMissSPIRV,
            .closestHitSpirv      = Shaders::RTClosestHitSPIRV,
            .anyHitSpirv          = Shaders::RTAnyHitSPIRV,
            .computeFallbackSpirv = Shaders::RTFallbackCompSPIRV
        };

        auto extent = swapchain.GetExtent();
        uint32_t curW = std::max(1u, extent.width);
        uint32_t curH = std::max(1u, extent.height);

        RayTracingScene rtScene(device, curW, curH, rtShaders);

        // 2. Register Geometry Meshes into BLAS + Vertex/Index Buffers
        std::vector<MeshBuffers> meshAssets(4);
        {
            std::vector<RTVertex> v;
            std::vector<uint32_t> idx;

            // Mesh 0: Floor Plane
            CreatePlaneMesh(14.0f, v, idx);
            meshAssets[0].blasId = rtScene.AddMesh(v, idx);
            meshAssets[0].vbo = device.CreateVertexBuffer(v);
            meshAssets[0].ibo = device.CreateIndexBuffer(idx);
            meshAssets[0].indexCount = static_cast<uint32_t>(idx.size());

            // Mesh 1: Unit Cube (used for Pillars & Perforated Screen)
            CreateCubeMesh(0.5f, v, idx);
            meshAssets[1].blasId = rtScene.AddMesh(v, idx);
            meshAssets[1].vbo = device.CreateVertexBuffer(v);
            meshAssets[1].ibo = device.CreateIndexBuffer(idx);
            meshAssets[1].indexCount = static_cast<uint32_t>(idx.size());

            // Mesh 2: Sphere (10x16 = 320 triangles, clean specular & fast traversal)
            CreateSphereMesh(1.0f, 10, 16, v, idx);
            meshAssets[2].blasId = rtScene.AddMesh(v, idx);
            meshAssets[2].vbo = device.CreateVertexBuffer(v);
            meshAssets[2].ibo = device.CreateIndexBuffer(idx);
            meshAssets[2].indexCount = static_cast<uint32_t>(idx.size());

            // Mesh 3: Octahedron Crystal
            CreateOctahedronMesh(1.0f, v, idx);
            meshAssets[3].blasId = rtScene.AddMesh(v, idx);
            meshAssets[3].vbo = device.CreateVertexBuffer(v);
            meshAssets[3].ibo = device.CreateIndexBuffer(idx);
            meshAssets[3].indexCount = static_cast<uint32_t>(idx.size());
        }

        // 3. Instantiate Scene Objects into TLAS
        std::vector<SceneObject> objects;
        auto addObj = [&](uint32_t meshIdx, const glm::mat4& mat, const RTMaterial& material) {
            uint32_t instId = rtScene.AddInstance(meshAssets[meshIdx].blasId, mat, material);
            objects.push_back({ mat, material, meshIdx, instId });
        };

        // Instance 0: Mirror-Polished Marble Floor
        addObj(0, glm::mat4(1.0f), {
            .albedo = glm::vec4(0.16f, 0.19f, 0.24f, 1.0f),
            .params = glm::vec4(0.04f, 0.82f, 0.0f, 1.0f) // Mirror floor
        });

        // Instance 1: Central Chrome Mirror Sphere
        addObj(2, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.55f, 0.0f)) * glm::scale(glm::mat4(1.0f), glm::vec3(1.55f)), {
            .albedo = glm::vec4(0.95f, 0.96f, 0.98f, 1.0f),
            .params = glm::vec4(0.02f, 1.0f, 0.0f, 1.0f)
        });

        // Instance 2: Orbiting Brushed Gold Sphere (Dynamic TLAS)
        addObj(2, glm::mat4(1.0f), {
            .albedo = glm::vec4(1.0f, 0.78f, 0.28f, 1.0f),
            .params = glm::vec4(0.08f, 0.95f, 0.0f, 1.0f)
        });

        // Instance 3: Orbiting Emerald Metallic Sphere (Dynamic TLAS)
        addObj(2, glm::mat4(1.0f), {
            .albedo = glm::vec4(0.15f, 0.88f, 0.58f, 1.0f),
            .params = glm::vec4(0.12f, 0.88f, 0.0f, 1.0f)
        });

        // Instance 4 & 5: Spinning Floating Crystals (Dynamic TLAS)
        addObj(3, glm::mat4(1.0f), {
            .albedo = glm::vec4(1.0f, 0.25f, 0.55f, 1.0f),
            .params = glm::vec4(0.06f, 0.45f, 0.55f, 2.0f) // Subtle ruby glow
        });
        addObj(3, glm::mat4(1.0f), {
            .albedo = glm::vec4(0.22f, 0.72f, 1.0f, 1.0f),
            .params = glm::vec4(0.06f, 0.45f, 0.55f, 2.0f) // Subtle sapphire glow
        });

        // Instance 6 & 7: Tall Architectural Pillars (Reflection & Shadow Casters)
        addObj(1, glm::translate(glm::mat4(1.0f), glm::vec3(-4.5f, 2.5f, -3.5f)) * glm::scale(glm::mat4(1.0f), glm::vec3(1.2f, 5.0f, 1.2f)), {
            .albedo = glm::vec4(0.75f, 0.76f, 0.80f, 1.0f),
            .params = glm::vec4(0.25f, 0.25f, 0.0f, 0.0f)
        });
        addObj(1, glm::translate(glm::mat4(1.0f), glm::vec3(4.5f, 2.5f, -3.5f)) * glm::scale(glm::mat4(1.0f), glm::vec3(1.2f, 5.0f, 1.2f)), {
            .albedo = glm::vec4(0.82f, 0.52f, 0.38f, 1.0f),
            .params = glm::vec4(0.22f, 0.65f, 0.0f, 1.0f)
        });

        // Instance 8: Perforated Lattice Panel (Tests Any-Hit Shader Cutout Shadows!)
        addObj(1, glm::translate(glm::mat4(1.0f), glm::vec3(2.8f, 2.0f, 2.6f)) *
                  glm::rotate(glm::mat4(1.0f), glm::radians(-35.0f), glm::vec3(0.0f, 1.0f, 0.0f)) *
                  glm::scale(glm::mat4(1.0f), glm::vec3(2.8f, 3.6f, 0.14f)), {
            .albedo = glm::vec4(0.88f, 0.72f, 0.42f, 1.0f),
            .params = glm::vec4(0.30f, 0.75f, 0.0f, 3.0f) // type 3 = CutoutGrid (Any-Hit)
        });

        // Instance 9: Rear Monolith (Off-Screen Reflection Test behind initial camera!)
        addObj(1, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 2.2f, 6.2f)) * glm::scale(glm::mat4(1.0f), glm::vec3(3.2f, 4.4f, 0.8f)), {
            .albedo = glm::vec4(0.30f, 0.52f, 0.95f, 1.0f),
            .params = glm::vec4(0.15f, 0.65f, 0.0f, 1.0f)
        });

        // 4. Create G-Buffer RenderTargets (Position+ID & Normal+Roughness)
        RenderTarget gPositionRT(device, {
            .width = curW, .height = curH,
            .colorFormat = RHI::TextureFormat::RGBA32_FLOAT,
            .hasDepth = true,
            .filter = RHI::FilterMode::Nearest,
            .debugName = "GBufferPosition"
        });
        RenderTarget gNormalRT(device, {
            .width = curW, .height = curH,
            .colorFormat = RHI::TextureFormat::RGBA16_FLOAT,
            .hasDepth = true,
            .filter = RHI::FilterMode::Nearest,
            .debugName = "GBufferNormal"
        });

        // 5. Create G-Buffer & Hybrid Composite Pipelines
        auto vsGBuffer = device.CreateShader({ .stage = RHI::ShaderStage::Vertex,   .spirvCode = Shaders::GBufferVertSPIRV,    .entryPoint = "main" });
        auto fsGBuffer = device.CreateShader({ .stage = RHI::ShaderStage::Fragment, .spirvCode = Shaders::GBufferFragSPIRV,    .entryPoint = "main" });
        auto vsFull    = device.CreateShader({ .stage = RHI::ShaderStage::Vertex,   .spirvCode = Shaders::FullscreenVertSPIRV, .entryPoint = "main" });
        auto fsComp    = device.CreateShader({ .stage = RHI::ShaderStage::Fragment, .spirvCode = Shaders::CompositeFragSPIRV,  .entryPoint = "main" });

        RHI::PipelineDesc gbufPipeDesc{
            .vertexShader = vsGBuffer,
            .fragmentShader = fsGBuffer,
            .vertexLayout = {
                .stride = sizeof(RTVertex),
                .bindings = { { 0, sizeof(RTVertex), RHI::VertexInputRate::PerVertex } },
                .attributes = {
                    { 0, RHI::VertexFormat::Float4, offsetof(RTVertex, posU), 0 },
                    { 1, RHI::VertexFormat::Float4, offsetof(RTVertex, normalV), 0 }
                }
            },
            .topology = RHI::PrimitiveTopology::TriangleList,
            .rasterizer = { .cullMode = RHI::CullMode::None }, // Double-sided cutout lattice
            .blend = { .blendEnable = false },
            .depthStencil = { .depthTestEnable = true, .depthWriteEnable = true, .depthCompareOp = RHI::CompareOp::LessOrEqual },
            .descriptorBindings = {
                { 0, RHI::DescriptorType::UniformBuffer, RHI::ShaderStage::Vertex },
                { 1, RHI::DescriptorType::UniformBuffer, RHI::ShaderStage::Vertex }
            },
            .colorAttachmentCount = 1,
            .debugName = "GBufferPosPipeline"
        };
        auto gPositionPipeline = device.CreatePipeline(gbufPipeDesc, gPositionRT);
        gbufPipeDesc.debugName = "GBufferNormPipeline";
        auto gNormalPipeline = device.CreatePipeline(gbufPipeDesc, gNormalRT);

        RHI::PipelineDesc compPipeDesc{
            .vertexShader = vsFull,
            .fragmentShader = fsComp,
            .topology = RHI::PrimitiveTopology::TriangleList,
            .rasterizer = { .cullMode = RHI::CullMode::None },
            .blend = { .blendEnable = false },
            .depthStencil = { .depthTestEnable = false, .depthWriteEnable = false },
            .descriptorBindings = {
                { 0, RHI::DescriptorType::CombinedImageSampler, RHI::ShaderStage::Fragment },
                { 1, RHI::DescriptorType::CombinedImageSampler, RHI::ShaderStage::Fragment },
                { 2, RHI::DescriptorType::CombinedImageSampler, RHI::ShaderStage::Fragment },
                { 3, RHI::DescriptorType::UniformBuffer,        RHI::ShaderStage::Fragment },
                { 4, RHI::DescriptorType::StorageBuffer,        RHI::ShaderStage::Fragment }
            },
            .colorAttachmentCount = 1,
            .debugName = "HybridRTCompositePipeline"
        };
        auto compositePipeline = device.CreatePipeline(compPipeDesc);

        auto nearestSampler = device.CreateSampler({
            .minFilter = RHI::FilterMode::Nearest,
            .magFilter = RHI::FilterMode::Nearest,
            .addressModeU = RHI::AddressMode::ClampToEdge,
            .addressModeV = RHI::AddressMode::ClampToEdge,
            .addressModeW = RHI::AddressMode::ClampToEdge
        });

        // 6. Double-Buffered Per-Frame Uniform Buffers
        std::array<UniformBuffer<SceneUBO>, 2> sceneUBOs = {
            device.CreateUniformBuffer<SceneUBO>(),
            device.CreateUniformBuffer<SceneUBO>()
        };
        std::array<UniformBuffer<RTFrameParams>, 2> rtParamsUBOs = {
            device.CreateUniformBuffer<RTFrameParams>(),
            device.CreateUniformBuffer<RTFrameParams>()
        };

        std::array<std::vector<UniformBuffer<DrawUBO>>, 2> posDrawUBOs;
        std::array<std::vector<UniformBuffer<DrawUBO>>, 2> normDrawUBOs;
        for (int f = 0; f < 2; ++f) {
            for (size_t i = 0; i < objects.size(); ++i) {
                posDrawUBOs[f].push_back(device.CreateUniformBuffer<DrawUBO>());
                normDrawUBOs[f].push_back(device.CreateUniformBuffer<DrawUBO>());
            }
        }

        // 7. Render Loop
        auto lastTime = std::chrono::high_resolution_clock::now();
        auto lastTitleTime = lastTime;
        float animTime = 0.0f;
        uint32_t frameCounter = 0;
        uint32_t totalFrames = 0;

        while (!glfwWindowShouldClose(window)) {
            glfwPollEvents();
            if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
                glfwSetWindowShouldClose(window, GLFW_TRUE);
            }

            auto now = std::chrono::high_resolution_clock::now();
            float dt = std::clamp(std::chrono::duration<float>(now - lastTime).count(), 0.001f, 0.05f);
            lastTime = now;
            if (!g_animationPaused) {
                animTime += dt;
            }

            // Handle Swapchain & G-Buffer Resize
            int fbW = 0, fbH = 0;
            glfwGetFramebufferSize(window, &fbW, &fbH);
            if (fbW == 0 || fbH == 0) continue;

            if (static_cast<uint32_t>(fbW) != curW || static_cast<uint32_t>(fbH) != curH) {
                device.WaitIdle();
                curW = static_cast<uint32_t>(fbW);
                curH = static_cast<uint32_t>(fbH);
                gPositionRT = RenderTarget(device, { .width = curW, .height = curH, .colorFormat = RHI::TextureFormat::RGBA32_FLOAT, .hasDepth = true, .filter = RHI::FilterMode::Nearest, .debugName = "GBufferPosition" });
                gNormalRT   = RenderTarget(device, { .width = curW, .height = curH, .colorFormat = RHI::TextureFormat::RGBA16_FLOAT, .hasDepth = true, .filter = RHI::FilterMode::Nearest, .debugName = "GBufferNormal" });
                rtScene.Resize(curW, curH);
            }

            // Telemetry Title
            frameCounter++;
            totalFrames++;
            float titleElapsed = std::chrono::duration<float>(now - lastTitleTime).count();
            if (titleElapsed >= 0.15f) {
                float fps = frameCounter / titleElapsed;
                float ms = 1000.0f / std::max(fps, 0.001f);
                const char* shadowNames[] = { "OFF", "Hard (1x)", "Soft (4x)" };

                std::string title = "Sunshine Renderer - Phase 13 | " +
                                    std::string(rtScene.IsHardwareAccelerated() ? "[Hardware RTX/KHR]" : "[Compute RT Fallback]") +
                                    " | FPS: " + std::to_string(static_cast<int>(fps + 0.5f)) +
                                    " (" + std::to_string(ms).substr(0, 4) + " ms)" +
                                    " | Shadows: " + shadowNames[g_shadowMode] +
                                    " | Reflections: " + (g_reflectionsEnabled ? "ON" : "OFF") +
                                    " | TLAS Instances: " + std::to_string(objects.size());
                glfwSetWindowTitle(window, title.c_str());
                frameCounter = 0;
                lastTitleTime = now;
            }

            // Update Dynamic TLAS Object Transforms
            // Gold Sphere (Instance 2)
            objects[2].model = glm::translate(glm::mat4(1.0f), glm::vec3(
                std::cos(animTime * 0.9f) * 3.4f,
                1.05f + std::sin(animTime * 1.8f) * 0.25f,
                std::sin(animTime * 0.9f) * 3.4f
            )) * glm::scale(glm::mat4(1.0f), glm::vec3(0.85f));
            rtScene.UpdateInstanceTransform(objects[2].tlasInstanceId, objects[2].model);

            // Emerald Sphere (Instance 3)
            objects[3].model = glm::translate(glm::mat4(1.0f), glm::vec3(
                std::cos(animTime * 0.9f + glm::pi<float>()) * 3.4f,
                1.05f + std::cos(animTime * 1.6f) * 0.25f,
                std::sin(animTime * 0.9f + glm::pi<float>()) * 3.4f
            )) * glm::scale(glm::mat4(1.0f), glm::vec3(0.85f));
            rtScene.UpdateInstanceTransform(objects[3].tlasInstanceId, objects[3].model);

            // Floating Spinning Ruby & Sapphire Crystals (Instances 4 & 5)
            objects[4].model = glm::translate(glm::mat4(1.0f), glm::vec3(-2.3f, 2.4f + std::sin(animTime * 1.4f) * 0.35f, 1.5f)) *
                               glm::rotate(glm::mat4(1.0f), animTime * 1.3f, glm::vec3(0.2f, 1.0f, 0.1f)) *
                               glm::scale(glm::mat4(1.0f), glm::vec3(0.75f, 1.15f, 0.75f));
            rtScene.UpdateInstanceTransform(objects[4].tlasInstanceId, objects[4].model);

            objects[5].model = glm::translate(glm::mat4(1.0f), glm::vec3(2.3f, 2.5f + std::cos(animTime * 1.2f) * 0.35f, -1.6f)) *
                               glm::rotate(glm::mat4(1.0f), -animTime * 1.1f, glm::vec3(0.1f, 1.0f, 0.2f)) *
                               glm::scale(glm::mat4(1.0f), glm::vec3(0.75f, 1.15f, 0.75f));
            rtScene.UpdateInstanceTransform(objects[5].tlasInstanceId, objects[5].model);

            // Camera Matrices
            float radYaw = glm::radians(g_yaw);
            float radPitch = glm::radians(g_pitch);
            glm::vec3 camPos{
                g_distance * std::cos(radPitch) * std::sin(radYaw),
                g_distance * std::sin(radPitch),
                g_distance * std::cos(radPitch) * std::cos(radYaw)
            };

            SceneUBO sceneData{};
            sceneData.view = glm::lookAt(camPos, glm::vec3(0.0f, 1.4f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
            sceneData.proj = glm::perspective(glm::radians(50.0f), static_cast<float>(curW) / static_cast<float>(curH), 0.1f, 250.0f);
            sceneData.proj[1][1] *= -1.0f;

            // Orbiting Spherical Area Light
            glm::vec3 lightPos{
                std::cos(animTime * 0.45f) * 6.5f,
                7.2f,
                std::sin(animTime * 0.45f) * 6.5f + 2.5f
            };

            RTFrameParams rtParams{};
            rtParams.view = sceneData.view;
            rtParams.proj = sceneData.proj;
            rtParams.invView = glm::inverse(sceneData.view);
            rtParams.invProj = glm::inverse(sceneData.proj);
            rtParams.cameraPos = glm::vec4(camPos, 1.0f);
            rtParams.lightPosRadius = glm::vec4(lightPos, 0.95f); // Area light radius for soft penumbras
            rtParams.lightColorIntensity = glm::vec4(1.0f, 0.95f, 0.88f, 3.8f);
            rtParams.instanceCount = static_cast<uint32_t>(objects.size());
            rtParams.softShadowSamples = (g_shadowMode == 2) ? 4u : 1u;
            rtParams.enableReflections = g_reflectionsEnabled ? 1u : 0u;
            rtParams.enableShadows = (g_shadowMode != 0) ? 1u : 0u;
            rtParams.time = animTime;
            rtParams.reflectionIntensity = 1.0f;
            rtParams.frameCounter = totalFrames;

            // Begin Frame (waits on this slot's fence)
            auto frameOpt = device.BeginFrame(swapchain);
            if (!frameOpt) continue;
            auto& frame = *frameOpt;
            const uint32_t slot = frame.GetFrameIndex() % 2;
            auto& cmd = frame.GetCommandContext();

            sceneUBOs[slot].Update(sceneData);
            rtParamsUBOs[slot].Update(rtParams);

            // ================================================================
            // PASS 0: Build BLAS (first frame) & Rebuild Dynamic TLAS
            // ================================================================
            rtScene.Build(cmd);

            // ================================================================
            // PASS 1A: Rasterize G-Buffer Position + ObjectID
            // ================================================================
            cmd.BeginPass(gPositionRT, Color(0.0f, 0.0f, 0.0f, 0.0f));
            cmd.SetPipeline(gPositionPipeline);
            cmd.SetUniformBuffer(0, sceneUBOs[slot]);
            for (size_t i = 0; i < objects.size(); ++i) {
                const auto& obj = objects[i];
                const auto& mesh = meshAssets[obj.meshIdx];
                DrawUBO d{ obj.model, static_cast<uint32_t>(i), 0u, obj.material.params.x, static_cast<uint32_t>(obj.material.params.w + 0.5f) };
                posDrawUBOs[slot][i].Update(d);
                cmd.SetUniformBuffer(1, posDrawUBOs[slot][i]);
                cmd.SetVertexBuffer(0, mesh.vbo);
                cmd.SetIndexBuffer(mesh.ibo);
                cmd.DrawIndexed(mesh.indexCount);
            }
            cmd.EndPass();

            // ================================================================
            // PASS 1B: Rasterize G-Buffer Normal + Roughness
            // ================================================================
            cmd.BeginPass(gNormalRT, Color(0.0f, 0.0f, 0.0f, 0.0f));
            cmd.SetPipeline(gNormalPipeline);
            cmd.SetUniformBuffer(0, sceneUBOs[slot]);
            for (size_t i = 0; i < objects.size(); ++i) {
                const auto& obj = objects[i];
                const auto& mesh = meshAssets[obj.meshIdx];
                DrawUBO d{ obj.model, static_cast<uint32_t>(i), 1u, obj.material.params.x, static_cast<uint32_t>(obj.material.params.w + 0.5f) };
                normDrawUBOs[slot][i].Update(d);
                cmd.SetUniformBuffer(1, normDrawUBOs[slot][i]);
                cmd.SetVertexBuffer(0, mesh.vbo);
                cmd.SetIndexBuffer(mesh.ibo);
                cmd.DrawIndexed(mesh.indexCount);
            }
            cmd.EndPass();

            // ================================================================
            // PASS 2: Ray Tracing (Hardware vkCmdTraceRaysKHR or Compute Fallback)
            // ================================================================
            rtScene.Trace(cmd, rtParams, gPositionRT.GetColorTexture(), gNormalRT.GetColorTexture());

            // ================================================================
            // PASS 3: Hybrid PBR Composite + ACES Filmic Tonemapping
            // ================================================================
            cmd.Clear(Color(0.02f, 0.02f, 0.04f, 1.0f));
            cmd.SetPipeline(compositePipeline);
            cmd.SetTexture(0, gPositionRT.GetColorTexture(), nearestSampler);
            cmd.SetTexture(1, gNormalRT.GetColorTexture(), nearestSampler);
            cmd.SetTexture(2, rtScene.GetOutputTexture(), rtScene.GetSampler());
            cmd.SetUniformBuffer(3, rtParamsUBOs[slot]);
            cmd.SetStorageBufferRaw(4, rtScene.GetInstancesBuffer(frame.GetFrameIndex()), rtScene.GetInstancesBufferSize(), 0);
            cmd.Draw(3);
            cmd.EndPass();

            device.SubmitFrame(frame);
        }

        device.WaitIdle();
    }
    catch (const GraphicsException& e) {
        std::cerr << "\n[GraphicsException]: " << e.what() << std::endl;
        if (!e.GetSuggestion().empty()) {
            std::cerr << "  -> Suggestion: " << e.GetSuggestion() << std::endl;
        }
        glfwDestroyWindow(window);
        glfwTerminate();
        return -1;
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
