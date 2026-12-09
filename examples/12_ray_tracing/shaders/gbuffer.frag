#version 450

layout(location = 0) in vec3 inWorldPos;
layout(location = 1) in vec3 inWorldNormal;
layout(location = 2) in vec2 inUV;
layout(location = 3) flat in uint inInstanceId;
layout(location = 4) flat in uint inPassMode;
layout(location = 5) in float inRoughness;
layout(location = 6) flat in uint inMaterialType;

layout(location = 0) out vec4 outColor;

void main() {
    // Perforated lattice cutout matching Any-Hit shader
    if (inMaterialType == 3u) {
        vec2 cell = fract(inUV * 6.0);
        if (cell.x > 0.25 && cell.x < 0.75 && cell.y > 0.25 && cell.y < 0.75) {
            discard;
        }
    }

    if (inPassMode == 0u) {
        outColor = vec4(inWorldPos, float(inInstanceId) + 1.0);
    } else {
        outColor = vec4(normalize(inWorldNormal), inRoughness);
    }
}
