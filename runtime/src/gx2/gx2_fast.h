// Fast GX2 state setters for the native runtime hooks. Same register writes and order as the
// GX2 HLE entry points, without the per-import flush of deferred guest cache ranges and the
// main-thread HLE marker: these setters read no GPU-visible memory and the next draw/import
// that does still drains the deferred ranges before its command reaches the render thread.
#pragma once
#include <cstdint>
#include "gx2_cmd.h"

namespace gx2 {

void fast_set_fetch_shader(uint32_t fs);
void fast_set_attrib_buffer(uint32_t index, uint32_t size, uint32_t stride, uint32_t data);
void fast_set_pixel_texture(uint32_t texAddr, uint32_t unit);
void fast_set_vertex_texture(uint32_t texAddr, uint32_t unit);
void fast_set_geometry_texture(uint32_t texAddr, uint32_t unit);
void fast_set_pixel_sampler(uint32_t sampler, uint32_t index);
void fast_set_vertex_sampler(uint32_t sampler, uint32_t index);
void fast_set_geometry_sampler(uint32_t sampler, uint32_t index);
void fast_set_pixel_sampler_border(uint32_t index, uint32_t r, uint32_t g, uint32_t b, uint32_t a);
void fast_set_vertex_sampler_border(uint32_t index, uint32_t r, uint32_t g, uint32_t b, uint32_t a);
void fast_set_geometry_sampler_border(uint32_t index, uint32_t r, uint32_t g, uint32_t b, uint32_t a);
void fast_set_vertex_uniform_block(uint32_t location, uint32_t size, uint32_t addr);
void fast_set_pixel_uniform_block(uint32_t location, uint32_t size, uint32_t addr);
void fast_set_geometry_uniform_block(uint32_t location, uint32_t size, uint32_t addr);
// forget the recorded register groups: after any other state change (context load, called list, ...)
void invalidate_reg_cache();

}  // namespace gx2
