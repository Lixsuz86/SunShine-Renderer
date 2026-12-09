#version 450

layout(location = 0) in vec4 inPosU;
layout(location = 1) in vec4 inNormalV;

layout(binding = 0) uniform SceneUBO {
    mat4 view;
    mat4 proj;
} scene;

layout(binding = 1) uniform DrawUBO {
    mat4 model;
    uint instanceId;
    uint passMode;     // 0 = Position + (instanceId+1), 1 = Normal + Roughness
    float roughness;
    uint materialType; // 3 = CutoutGrid
} draw;

layout(location = 0) out vec3 outWorldPos;
layout(location = 1) out vec3 outWorldNormal;
layout(location = 2) out vec2 outUV;
layout(location = 3) flat out uint outInstanceId;
layout(location = 4) flat out uint outPassMode;
layout(location = 5) out float outRoughness;
layout(location = 6) flat out uint outMaterialType;

void main() {
    vec4 worldPos = draw.model * vec4(inPosU.xyz, 1.0);
    gl_Position = scene.proj * scene.view * worldPos;

    mat3 normalMat = transpose(inverse(mat3(draw.model)));
    outWorldPos = worldPos.xyz;
    outWorldNormal = normalize(normalMat * inNormalV.xyz);
    outUV = vec2(inPosU.w, inNormalV.w);
    outInstanceId = draw.instanceId;
    outPassMode = draw.passMode;
    outRoughness = draw.roughness;
    outMaterialType = draw.materialType;
}
