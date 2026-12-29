// P3 prefiltered shadow moments (docs/shadow-system-rewrite.md): D16 shadow-map layer ->
// RGBA32F clear-aware variance-moment target (sum z, sum z^2, coverage, unused).
#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(binding = 0) uniform sampler2D depthMap;
layout(std140, binding = 0) uniform MomentFill {
    vec4 params;  // x: base/alloc UV ratio, y/z/w unused
};

void main() {
    float z = textureLod(depthMap, uv * params.x, 0.0).r;
    float w = z < 0.9999 ? 1.0 : 0.0;  // clear depth is 1.0: ignore empty texels in the moments
    color = vec4(z * w, z * z * w, w, 0.0);
}
