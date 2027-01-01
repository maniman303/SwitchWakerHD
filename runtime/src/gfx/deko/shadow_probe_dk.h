// Renderer-side numeric shadow diagnostics (no screenshots): requests are queued from the debug
// server and serviced on the render thread.
#pragma once

namespace gfxdk {
void shadow_probe_request_list();
void shadow_probe_request_capture(int frames, int interval);
void shadow_probe_tick();
void shadow_probe_frame_end();
}  // namespace gfxdk
