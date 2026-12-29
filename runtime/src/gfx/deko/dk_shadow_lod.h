// Conservative min-depth half-resolution LOD map for middle/far shadows
// (docs/shadow-middle-far-stability-ideas.md, Idea 2).
#pragma once
#include <cstdint>
namespace gfxdk {
struct Surface;
void shadow_lod_begin_frame();                 // allocate/retire the renderer-owned LOD depth image
bool shadow_lod_frame(Surface* shadowMap);     // build the LOD depth layers once per frame before the mask draw
uint32_t shadow_lod_texture();                 // default image descriptor id, 0 when unavailable
}
