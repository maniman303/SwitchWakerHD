// Conservative min-depth half-resolution shadow LOD: each output texel is the nearest (minimum)
// depth of its 2x2 D16 source block. Min depth keeps thin casters (conservative), unlike an
// average depth which would lose them; the mask samples this depth image with the existing
// hardware compare path when the receiver footprint exceeds the full-resolution filter support.
#version 460
layout(binding = 0) uniform sampler2D depthMap;

void main() {
    ivec2 base = ivec2(gl_FragCoord.xy) * 2;
    float d00 = texelFetch(depthMap, base, 0).r;
    float d10 = texelFetch(depthMap, base + ivec2(1, 0), 0).r;
    float d01 = texelFetch(depthMap, base + ivec2(0, 1), 0).r;
    float d11 = texelFetch(depthMap, base + ivec2(1, 1), 0).r;
    gl_FragDepth = min(min(d00, d10), min(d01, d11));
}
