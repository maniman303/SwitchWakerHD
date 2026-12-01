// Radial screen blur (Switch/deko3d only): the half-resolution downsample. One full-screen triangle
// (present_vsh) samples the sharp current picture through a linear sampler into the half-size image.
#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(binding = 0) uniform sampler2D scan;

void main() {
    color = texture(scan, uv);
}
