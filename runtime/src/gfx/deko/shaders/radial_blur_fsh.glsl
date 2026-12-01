// Radial screen blur (Switch/deko3d only): composite the sharp current picture and its half-resolution
// blur. The center stays sharp; the mask grows toward the edges. Dither breaks 8-bit banding.
#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(binding = 0) uniform sampler2D sharpTex;
layout(binding = 1) uniform sampler2D blurTex;
layout(std140, binding = 0) uniform Radial {
    vec4 params;  // x strength 0..1, y inner radius, z outer radius, w frame seed
    vec4 texel;   // xy: 1 / sharp size, zw: 1 / blur size
};

float interleaved_gradient_noise(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main() {
    vec3 sharp = texture(sharpTex, uv).rgb;

    // A 9-tap Gaussian-ish blur on the half-resolution image: the 1-texel ring plus the diagonals at
    // 1.5 texels (bilinear samples spread between texels, so no ring gap). Wider than the first version.
    vec2 t = texel.zw * 1.5;
    vec3 blur = texture(blurTex, uv).rgb * 0.25;
    blur += (texture(blurTex, uv + vec2(t.x, 0.0)).rgb + texture(blurTex, uv - vec2(t.x, 0.0)).rgb +
             texture(blurTex, uv + vec2(0.0, t.y)).rgb + texture(blurTex, uv - vec2(0.0, t.y)).rgb) *
            0.125;
    blur += (texture(blurTex, uv + vec2(t.x, t.y)).rgb + texture(blurTex, uv - vec2(t.x, t.y)).rgb +
             texture(blurTex, uv + vec2(t.x, -t.y)).rgb + texture(blurTex, uv + vec2(-t.x, t.y)).rgb) *
            0.0625;

    float r = length(uv - 0.5) * 2.0;
    float mask = smoothstep(params.y, params.z, r) * params.x;
    mask += (interleaved_gradient_noise(gl_FragCoord.xy + params.w) - 0.5) / 255.0;
    color = vec4(mix(sharp, blur, clamp(mask, 0.0, 1.0)), 1.0);
}
