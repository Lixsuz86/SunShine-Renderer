#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inTexCoord;

struct VisibleInstance {
    mat4 model;
    uint textureId;
    float roughness;
    float metallic;
    float padding;
};

layout(binding = 0) uniform CameraUBO {
    mat4 view;
    mat4 proj;
    vec4 cameraPos;
} cam;

layout(std430, binding = 1) readonly buffer VisibleInstancesBuffer {
    VisibleInstance visibleInstances[];
};

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outTexCoord;
layout(location = 3) flat out uint outTextureId;
layout(location = 4) out vec2 outMaterialParams; // x = roughness, y = metallic

void main() {
    VisibleInstance inst = visibleInstances[gl_InstanceIndex];
    vec4 worldPos = inst.model * vec4(inPosition, 1.0);
    gl_Position = cam.proj * cam.view * worldPos;

    outWorldPos = worldPos.xyz;
    outNormal = mat3(inst.model) * inNormal;
    outTexCoord = inTexCoord;
    outTextureId = inst.textureId;
    outMaterialParams = vec2(inst.roughness, inst.metallic);
}
