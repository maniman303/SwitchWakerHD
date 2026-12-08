// The scene report (debug server "scene"): what a frame is made of, aggregated by object rather than by
// function - which draws are the same object again (batching), which textures are bound or uploaded over
// and over, which files are read repeatedly, which programs are translated, and the thread table.
//
// Off by default; every hook is one predictable branch while off. The tables are fixed arrays, written by
// the render thread (and the file table by any thread), read by the debug server's report: a count read
// while it is written can be a frame stale, nothing else (entries are never freed).
#pragma once
#include <cstdint>
#include <string>

namespace scene_report {
bool on();
void set_on(bool on);  // on: starts a fresh window

// ---- render thread
// one executed draw: the program addresses, the vertex/index buffers, the textures it binds; vsSize in
// bytes and grass: the same test the held-run path uses (deko_batch::grass_program), so the grass's share
// of the draws is exact
void draw(uint32_t vsProgram, uint32_t psProgram, uint32_t vb, uint32_t ib, uint32_t vertices,
          uint32_t triangles, uint32_t instances, uint64_t textures, uint32_t textureCount, uint32_t vsSize,
          bool grass);
// a draw the continuation path took (its bindings were reused: no grouping opportunity left in it)
void continued();
// pieces of a held same-state run (already batched)
void held_pieces(uint32_t pieces);
void texture_bind(uint32_t surface, uint32_t width, uint32_t height);
void texture_upload(uint32_t surface, uint32_t width, uint32_t height);
void shader_translate(uint32_t program, uint32_t size);

// ---- the game thread (any thread)
void file_read(const char* path, uint64_t bytes);

// ---- the report (any thread; resets nothing)
std::string report();
}  // namespace scene_report
