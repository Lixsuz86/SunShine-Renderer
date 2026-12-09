#version 460
#extension GL_EXT_ray_tracing : require

layout(binding = 0) uniform accelerationStructureEXT topLevelAS;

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

struct RTVertex {
    vec4 posU;
    vec4 normalV;
};

struct RTBLASDesc {
    uint vertexOffset;
    uint indexOffset;
    uint triangleCount;
    uint pad;
    vec4 aabbMin;
    vec4 aabbMax;
};

struct RTMaterial {
    vec4 albedo;
    vec4 params;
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

layout(std430, binding = 5) readonly buffer AllVertices { RTVertex vertices[]; };
layout(std430, binding = 6) readonly buffer AllIndices  { uint indices[]; };
layout(std430, binding = 7) readonly buffer BLASDescs   { RTBLASDesc blasDescs[]; };
layout(std430, binding = 8) readonly buffer Instances   { RTInstanceGPU instances[]; };

layout(location = 0) rayPayloadInEXT vec4 reflPayload;
layout(location = 1) rayPayloadEXT bool inShadow;

hitAttributeEXT vec2 attribs;

void main() {
    uint instId = gl_InstanceCustomIndexEXT;
    RTInstanceGPU inst = instances[instId];
    RTBLASDesc blas = blasDescs[inst.blasIndex];

    uint i0 = indices[blas.indexOffset + gl_PrimitiveID * 3u + 0u] + blas.vertexOffset;
    uint i1 = indices[blas.indexOffset + gl_PrimitiveID * 3u + 1u] + blas.vertexOffset;
    uint i2 = indices[blas.indexOffset + gl_PrimitiveID * 3u + 2u] + blas.vertexOffset;

    vec3 n0 = vertices[i0].normalV.xyz;
    vec3 n1 = vertices[i1].normalV.xyz;
    vec3 n2 = vertices[i2].normalV.xyz;

    vec3 bary = vec3(1.0 - attribs.x - attribs.y, attribs.x, attribs.y);
    vec3 localN = normalize(n0 * bary.x + n1 * bary.y + n2 * bary.z);
    vec3 worldN = normalize(mat3(gl_ObjectToWorldEXT) * localN);
    vec3 hitPos = gl_WorldRayOriginEXT + gl_WorldRayDirectionEXT * gl_HitTEXT;

    if (dot(worldN, gl_WorldRayDirectionEXT) > 0.0) {
        worldN = -worldN;
    }

    vec3 albedo = inst.material.albedo.rgb;
    if (instId == 0u) {
        vec2 grid = floor(hitPos.xz * 0.5);
        float checker = mod(grid.x + grid.y, 2.0);
        albedo = mix(albedo * 0.72, albedo * 1.15, checker);
    }

    float metallic = inst.material.params.y;
    float emissive = inst.material.params.z;

    vec3 toLight = params.lightPosRadius.xyz - hitPos;
    float dist = length(toLight);
    vec3 L = toLight / max(dist, 0.001);

    float shadowVis = 1.0;
    if (params.enableShadows != 0u && dot(worldN, L) > 0.0) {
        inShadow = true;
        traceRayEXT(
            topLevelAS,
            gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsSkipClosestHitShaderEXT,
            0xFF,
            0, 0, 1,
            hitPos + worldN * 0.015, 0.005, L, dist - 0.02,
            1
        );
        shadowVis = inShadow ? 0.0 : 1.0;
    }

    float atten = 1.0 / (1.0 + 0.015 * dist + 0.003 * dist * dist);
    float NdotL = max(dot(worldN, L), 0.0);
    vec3 direct = albedo * params.lightColorIntensity.rgb * params.lightColorIntensity.w * atten * NdotL * shadowVis;
    vec3 ambient = albedo * vec3(0.08, 0.12, 0.20) * (1.0 - metallic * 0.5);

    // Metallic glint in reflection
    vec3 V = -normalize(gl_WorldRayDirectionEXT);
    vec3 H = normalize(L + V);
    float spec = pow(max(dot(worldN, H), 0.0), 48.0) * shadowVis;
    vec3 specCol = mix(vec3(0.04), albedo, metallic) * spec * params.lightColorIntensity.rgb;

    reflPayload = vec4(ambient + direct + specCol + albedo * emissive, 1.0);
}
