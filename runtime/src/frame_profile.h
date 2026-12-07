// Frame profile: where a frame's time goes, by part, kept in memory (fprof.cpp).
//
// Off by default. The Dev tab's "Frame profile" switch turns it on (not saved: off at the next start);
// WWHD_FRAME_PROFILE=1 forces it on at start and 0 off. While on, a few scopes per frame time the game's
// main-thread pass (logic, and inside it the processes' execute, the shadow pass and the waits), asset
// loading (the load task and file reads), the render thread's draw stages (base shapes, shading, shadow
// draws), its other work (clears, copies, uploads, present, GPU wait) and command wait, and the GPU's own
// time per pass kind (the renderer's timestamp report). Every 120 swaps one [fprof] line in the log gives
// ms/frame per part; nothing is written per frame (a per-frame trace file would cost more than it
// measures). A scope is two clock reads while on and one branch while off.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

namespace fprof {

enum Part : int {
    kLogic,      // the main thread's per-frame pass; its self time is everything not listed inside
    kPhysics,    // the processes' execute (fpcEx_Handler): movement, collision, actor logic (inside logic)
    kAssetLoad,  // the load task (ResLoadTask::calc) and file reads (FSReadFile), any thread
    kShadow,     // the game's shadow pass (hdLayerShadow drawShadowPass; inside logic)
    kMainWait,   // the game thread waiting for the render thread / its flip (inside logic where it happens there)
    kBaseShape,  // render thread: index conversion and the draw submission
    kShading,    // render thread: shader lookup/translation, textures and uniforms, pipeline state
    kShadowDraw, // render thread: draws into a shadow map (also counted in base shape and shading)
    kRenderOther,// render thread: clears, copies, scans, uploads, invalidates, submits
    kPresent,    // render thread: acquiring a swapchain image, the present pass, presenting
    kGpuWait,    // render thread: waiting for the GPU / a submission slot
    kRenderWait, // render thread: waiting for GX2 commands
    // the GPU's own time (deko3d timestamps, every 30th frame: the renderer's GPU pass report)
    kGpuDraw, kGpuClear, kGpuCopy, kGpuPresent, kGpuPost, kGpuOther,
    kGpuIdle,    // the GPU idle at the frame's start, waiting for the game
    kParts
};

extern std::atomic<bool> g_on;
inline bool enabled() { return g_on.load(std::memory_order_relaxed); }

// at start (main.cpp): WWHD_FRAME_PROFILE
void start();
// the Dev tab's switch (any thread)
void set_enabled(bool on);

// a timed part: nested scopes keep their own self time (a child's time is taken off its parent), so
// overlapping parts (physics inside logic) read correctly. A scope of the part already on top is not
// counted twice.
struct Scope {
    Part part;
    uint64_t started;
    explicit Scope(Part p);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// a timed part without a scope (the renderer's sampled draw stages, already scaled to per-frame ns)
void add(Part p, uint64_t ns);

// the render thread, at each swap: counts frames, and every 120 frames logs the window and resets it
void frame_end();
// the last complete report ("" before the first one), for the Dev tab
std::string latest_report();

}  // namespace fprof
