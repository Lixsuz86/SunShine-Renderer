#version 450

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outFragColor;

layout(binding = 0) uniform sampler2D gPosition;
layout(binding = 1) uniform sampler2D gNormal;
layout(binding = 2) uniform sampler2D rtOutput;

layout(binding = 3) uniform RTParamsUBO {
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

struct RTMaterial {
    vec4 albedo;
    vec4 params; // x = roughness, y = metallic, z = emissive, w = materialType
};

struct RTInstanceGPU {
    mat4 transform;
    mat4 invTransform;
    RTMaterial material;
    uint blasIndex;
    uint instanceId;
    uint pad0;
    uint pad1;
};

layout(std430, binding = 4) readonly buffer InstancesBuffer {
    RTInstanceGPU instances[];
};

const float PI = 3.14159265359;

vec3 evalSky(vec3 dir, vec3 sunDir) {
    float h = clamp(dir.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 zenith = vec3(0.03, 0.06, 0.16);
    vec3 horizon = vec3(0.14, 0.24, 0.42);
    vec3 ground = vec3(0.02, 0.025, 0.04);
    vec3 sky = (dir.y >= 0.0) ? mix(horizon, zenith, pow(clamp(dir.y, 0.0, 1.0), 0.55))
                              : mix(horizon * 0.5, ground, pow(clamp(-dir.y, 0.0, 1.0), 0.6));

    float sunAmt = max(dot(dir, sunDir), 0.0);
    sky += vec3(1.0, 0.85, 0.55) * pow(sunAmt, 96.0) * 1.8;
    sky += vec3(0.55, 0.72, 1.0) * pow(sunAmt, 8.0) * 0.22;
    return sky;
}

float DistributionGGX(vec3 N, vec3 H, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    return a2 / max(PI * denom * denom, 0.0001);
}

float GeometrySchlickGGX(float NdotV, float roughness) {
    float r = (roughness + 1.0);
    float k = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, 0.0001);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
    return GeometrySchlickGGX(max(dot(N, V), 0.0), roughness) *
           GeometrySchlickGGX(max(dot(N, L), 0.0), roughness);
}

vec3 FresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

void main() {
    vec4 posSample = texture(gPosition, inUV);
    vec4 normSample = texture(gNormal, inUV);
    vec4 rtSample = texture(rtOutput, inUV);

    vec3 sunDir = normalize(params.lightPosRadius.xyz);

    // Sky pixel when instanceId + 1 == 0
    if (posSample.w < 0.5) {
        vec4 clipPos = vec4(inUV * 2.0 - 1.0, 1.0, 1.0);
        vec4 viewPos = params.invProj * clipPos;
        viewPos /= viewPos.w;
        vec3 worldDir = normalize((params.invView * vec4(viewPos.xyz, 0.0)).xyz);

        vec3 sky = evalSky(worldDir, sunDir);
        sky = (sky * (2.51 * sky + 0.03)) / (sky * (2.43 * sky + 0.59) + 0.14);
        sky = pow(clamp(sky, 0.0, 1.0), vec3(1.0 / 2.2));
        outFragColor = vec4(sky, 1.0);
        return;
    }

    uint instIdx = uint(posSample.w - 0.5);
    instIdx = min(instIdx, params.instanceCount - 1u);
    RTInstanceGPU inst = instances[instIdx];

    vec3 worldPos = posSample.xyz;
    vec3 N = normalize(normSample.xyz);
    vec3 V = normalize(params.cameraPos.xyz - worldPos);

    vec3 albedo = inst.material.albedo.rgb;
    float roughness = clamp(inst.material.params.x, 0.03, 0.95);
    float metallic = clamp(inst.material.params.y, 0.0, 1.0);
    float emissive = inst.material.params.z;
    uint matType = uint(inst.material.params.w + 0.5);

    // Subtle procedural marble/tile pattern on mirror floor (instance 0)
    if (instIdx == 0u) {
        vec2 grid = floor(worldPos.xz * 0.5);
        float checker = mod(grid.x + grid.y, 2.0);
        albedo = mix(albedo * 0.72, albedo * 1.15, checker);
    }

    // Cook-Torrance Direct Lighting modulated by Ray-Traced Shadow
    vec3 Lvec = params.lightPosRadius.xyz - worldPos;
    float dist = length(Lvec);
    vec3 L = Lvec / max(dist, 0.001);
    vec3 H = normalize(V + L);

    float attenuation = 1.0 / (1.0 + 0.015 * dist + 0.003 * dist * dist);
    vec3 radiance = params.lightColorIntensity.rgb * params.lightColorIntensity.w * attenuation;

    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    float NDF = DistributionGGX(N, H, roughness);
    float G = GeometrySmith(N, V, L, roughness);
    vec3 F = FresnelSchlick(max(dot(H, V), 0.0), F0);

    vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
    vec3 specular = (NDF * G * F) / max(4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0), 0.001);

    float NdotL = max(dot(N, L), 0.0);
    float shadowFactor = (params.enableShadows != 0u) ? rtSample.a : 1.0;

    vec3 directLighting = (kD * albedo / PI + specular) * radiance * NdotL * shadowFactor;

    // Ambient hemisphere lighting
    vec3 skyAmb = evalSky(N, sunDir);
    vec3 ambient = albedo * skyAmb * 0.28 * (1.0 - metallic * 0.6);

    // Ray-Traced Reflections weighted by Fresnel & inverse roughness
    vec3 reflection = vec3(0.0);
    if (params.enableReflections != 0u) {
        vec3 Fview = FresnelSchlick(max(dot(N, V), 0.0), F0);
        float reflWeight = (matType == 1u) ? 0.92 : (1.0 - roughness * roughness);
        reflection = rtSample.rgb * Fview * reflWeight * params.reflectionIntensity;
    }

    vec3 emissionColor = albedo * emissive;
    vec3 finalColor = ambient + directLighting + reflection + emissionColor;

    // ACES Filmic Tonemapping + Gamma 2.2
    finalColor = (finalColor * (2.51 * finalColor + 0.03)) / (finalColor * (2.43 * finalColor + 0.59) + 0.14);
    finalColor = pow(clamp(finalColor, 0.0, 1.0), vec3(1.0 / 2.2));

    outFragColor = vec4(finalColor, 1.0);
}
