// Diagnostic trace for the sun-shadow investigation (docs/shadow-flicker-debugging.md).
// Off by default. `raw shadowtrace on|off|mark TEXT` writes rows to the log:
//   S  once per shadow pass: layer/cascade bands, fade ranges and the shadow light/sun vectors
//   V  the same pass: Link's position/motion/angles, both camera views and the shadow-camera height fields
//   B  once per configureProjection call: game/need/used crop side, crop origin/span, depths, host map
//      width and the cropped projection matrix
//   C  full-slice vs clipped-workspace crop centre/extents, depth (full/held) and raw coverage
//   M  once per shadow pass: each cascade's view mode and the uploaded 4x4 shadow matrix
//   N  ShadowPrePass mNoiseWidth (dither world-width) when it changes
// Rows are kept in memory (last 8 MiB) so tracing adds no log-file or network load while playing;
// pull them with "shadowtrace dump" and clear with "shadowtrace clear".
// Nothing changes the picture; when off this is one atomic load per hooked call.
#pragma once
#include <cstdint>
#include <string>

namespace shadow_trace {
bool active();
void start();
void stop();
void mark(const char* text);
std::string dump();
void clear();
// hook_027C8270 after configureProjection returns: the context has the written projection/crop fields.
void note_projection(uint32_t ctx, uint32_t mode, float gameDiam, float needDiam, float usedDiam, bool lowMiddle,
                     bool cropEnabled, int32_t width, int32_t height);
// hook_027C8270: full-slice vs clipped-workspace crop centre/extents and the raw coverage check.
void note_crop_bounds(uint32_t ctx, float fullCx, float fullCy, float fullEx, float fullEy, float fullDepth,
                      float usedDepth, float clippedCx, float clippedCy, float side);
// hook_02736C10 (drawShadowPass) returned for `layer`
void note_pass(uint32_t layer);
// Exact shadow-pass state for the numeric probe (shadow_probe_dk.cpp).
struct ProbeState {
    bool valid = false;
    uint32_t layer = 0;
    uint64_t step = 0, pass = 0;
    float near = 0, far = 0, fov = 0, aspect = 0;
    float eye[3] = {}, center[3] = {}, up[3] = {};
    float matrices[3][16] = {};
    float splits[4] = {}, fades[4] = {};
    int mapPixels = 0, basePixels = 0, nearPixels = 0;
};
void snapshot(uint32_t layer);
// Recent shadow-pass states, newest first (for matching readback frames whose CPU clock is ahead).
int recent_states(ProbeState* out, int max);
}  // namespace shadow_trace
