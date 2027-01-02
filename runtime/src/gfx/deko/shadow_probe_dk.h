// Renderer-side numeric shadow diagnostics (no screenshots): requests are queued from the debug
// server and serviced on the render thread.
#pragma once

#include <cstdint>

namespace gfxdk {
struct Shader;
extern bool g_shadowProbeList;  // the frame after a list request: log the materials that read the sun mask
void shadow_probe_material(const Shader& ps, const uint32_t* regs);
void shadow_probe_request_list();
void shadow_probe_request_capture(int frames, int interval);
void shadow_probe_tick();
void shadow_probe_frame_end();
}  // namespace gfxdk
