#version 450
#extension GL_EXT_nonuniform_qualifier : enable

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inTexCoord;
layout(location = 3) flat in uint inTextureId;
layout(location = 4) in vec2 inMaterialParams;

layout(location = 0) out vec4 outColor;

layout(binding = 0) uniform CameraUBO {
    mat4 view;
    mat4 proj;
    vec4 cameraPos;
} cam;

// Bindless texture array: 16 distinct rock and mineral textures
layout(binding = 2) uniform sampler2D uTextures[16];

void main() {
    vec3 N = normalize(inNormal);
    vec3 V = normalize(cam.cameraPos.xyz - inWorldPos);
    vec3 L = normalize(vec3(0.6, 0.7, 0.35)); // Directional cosmic sunlight

    uint texId = clamp(inTextureId, 0u, 15u);
    vec4 texColor = texture(uTextures[nonuniformEXT(texId)], inTexCoord * 2.0);
    vec3 albedo = texColor.rgb;

    float roughness = clamp(inMaterialParams.x, 0.05, 0.95);
    float metallic = clamp(inMaterialParams.y, 0.0, 1.0);

    // Diffuse component (Lambertian)
    float NdotL = max(dot(N, L), 0.0);
    vec3 sunLightColor = vec3(1.15, 1.10, 0.95) * 1.8;
    vec3 diffuse = albedo * NdotL * sunLightColor;

    // Specular component (Blinn-Phong approximation)
    vec3 H = normalize(L + V);
    float NdotH = max(dot(N, H), 0.0);
    float shininess = mix(180.0, 8.0, roughness);
    float spec = pow(NdotH, shininess);
    vec3 F0 = mix(vec3(0.04), albedo, metallic);
    vec3 specular = F0 * spec * (1.0 - roughness * 0.4) * 2.0;

    // Ambient & cosmic rim glow
    vec3 ambient = albedo * 0.08 + vec3(0.015, 0.02, 0.04);
    float rim = 1.0 - max(dot(N, V), 0.0);
    rim = pow(rim, 3.5) * 0.35;
    vec3 rimColor = vec3(0.3, 0.6, 1.0) * rim;

    vec3 finalColor = ambient + diffuse + specular + rimColor;

    // ACES filmic tonemapping
    finalColor = (finalColor * (2.51 * finalColor + 0.03)) / (finalColor * (2.43 * finalColor + 0.59) + 0.14);
    finalColor = clamp(finalColor, 0.0, 1.0);

    // Gamma correction
    finalColor = pow(finalColor, vec3(1.0 / 2.2));

    outColor = vec4(finalColor, 1.0);
}
