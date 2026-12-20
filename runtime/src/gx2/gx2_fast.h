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
// true while the current thread's commands form an indivisible recorded/staged run whose cache cannot be
// interleaved with another thread's writes (a display list being recorded, or the core-1 staging chunk)
bool reg_cache_allowed();

// (R4) native JPA particle batch (native particle draw stream): hook_02825284 opens a particle, the apply hook
// records its uniform-block binds into it, then commit adds the particle to the current run (flushed when draw args
// change, before any other command, at display-list end / staging publish / thread exit).
bool jpa_batch_supported();
bool jpa_batch_active();
void jpa_batch_begin();
void jpa_batch_add_uniform_block(int stage, uint32_t location, uint32_t size, uint32_t data);
void jpa_batch_set_attrib(uint32_t index, uint32_t data, uint32_t size, uint32_t stride);
void jpa_batch_clear_attrib();
void jpa_batch_set_fetch(uint32_t w0, uint32_t w1);
void jpa_batch_clear_fetch();
// the fetch shader's two program registers; always returns true so the batch record carries them (the renderer
// skips the continuation break when the program bytes match).
bool fast_set_fetch_shader_batch(uint32_t fs, uint32_t& w0, uint32_t& w1);
void jpa_batch_commit(uint32_t prim, uint32_t count, uint32_t indexType, uint32_t indexAddr, uint32_t baseVertex,
                      uint32_t instances);
void jpa_batch_end();

}  // namespace gx2
