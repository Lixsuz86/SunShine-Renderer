#version 460
#extension GL_EXT_ray_tracing : require

layout(binding = 4) uniform RTParamsUBO {
    mat4 view;
    mat4 proj;
    mat4 invView;
    mat4 invProj;
    vec4 cameraPos;
    vec4 lightPosRadius;
    vec4 lightColorIntensity;
    uint instanceCount;
    uint softShadowSamples;
    uint enableReflections;
    uint enableShadows;
    float time;
    float reflectionIntensity;
    uint frameCounter;
    uint pad0;
} params;

layout(location = 0) rayPayloadInEXT vec4 reflPayload;

void main() {
    vec3 dir = normalize(gl_WorldRayDirectionEXT);
    vec3 sunDir = normalize(params.lightPosRadius.xyz);

    vec3 zenith = vec3(0.03, 0.06, 0.16);
    vec3 horizon = vec3(0.14, 0.24, 0.42);
    vec3 ground = vec3(0.02, 0.025, 0.04);
    vec3 sky = (dir.y >= 0.0) ? mix(horizon, zenith, pow(clamp(dir.y, 0.0, 1.0), 0.55))
                              : mix(horizon * 0.5, ground, pow(clamp(-dir.y, 0.0, 1.0), 0.6));

    float sunAmt = max(dot(dir, sunDir), 0.0);
    sky += vec3(1.0, 0.85, 0.55) * pow(sunAmt, 96.0) * 1.8;
    sky += vec3(0.55, 0.72, 1.0) * pow(sunAmt, 8.0) * 0.22;

    reflPayload = vec4(sky, 1.0);
}
