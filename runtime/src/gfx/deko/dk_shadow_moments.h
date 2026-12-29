// P3 prefiltered middle/far shadows (docs/shadow-system-rewrite.md): per-frame RGBA32F
// moment pyramid built from the game's D16 shadow-map layers.
#pragma once
#include <cstdint>
namespace gfxdk {
struct Surface;
void shadow_moments_begin_frame();                 // allocate/retire the renderer-owned moment image
bool shadow_moments_frame(Surface* shadowMap);    // build moments once per frame before the mask draw
uint32_t shadow_moments_texture();                // default image descriptor id, 0 when unavailable
}
