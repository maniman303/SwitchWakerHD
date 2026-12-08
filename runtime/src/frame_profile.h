// Frame profile: where a frame's time goes, by part, kept in memory (fprof.cpp).
//
// Off by default. The Dev tab's "Frame profile" switch turns it on (not saved: off at the next start);
// WWHD_FRAME_PROFILE=1 forces it on at start and 0 off. While on, a few scopes per frame time the game's
// main-thread pass (logic, and inside it the processes' execute, the shadow pass and the waits), asset
// loading (the load task and file reads), the render thread's draw stages (base shapes, shading, shadow
// draws), its other work (clears, copies, uploads, present, GPU wait) and command wait, and the GPU's own
// time per pass kind (the renderer's timestamp report). Every 120 swaps one [fprof] block in the log
// gives ms/frame per part, the waits by site, counters per pass tag, and sampled draw-cost
// percentiles; nothing is written per frame (a per-frame trace file would cost more than it measures),
// but the last 600 frames are kept in memory and written only when asked (request_history_dump).
// A scope is two clock reads while on and one branch while off.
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

// what a stretch of the command stream belongs to (the renderer's pass), so counters can be split
enum Tag : int { kTagOther, kTagShadow, kTagMain, kTagHud, kTagPost, kTagPresent, kTagOverlay, kTagCount };
const char* tag_name(Tag t);

enum Counter : int {
    kCountDraws, kCountInstanced, kCountTriangles, kCountVertices, kCountIndexBytes,
    kCountTextureBinds, kCountTargetChanges, kCountBarriers, kCountFullBarriers,
    kCountClears, kCountCopies, kCountScans, kCountInvalidates, kCountSubmits,
    kCountUploads, kCountUploadBytes, kCountShadowDraws,
    kCountShaderWaits, kCountSkippedShader, kCountShaderTranslations,
    // the deko draw path's stages, per pass tag (ns): what the per-draw µs split is made of
    kCountLookupNs, kCountIndexNs, kCountResourceNs, kCountStateNs, kCountSubmitNs,
    kCounters
};

enum WaitSite : int { kWaitFlip, kWaitDrawDone, kWaitCopySurface, kWaitVsync, kWaitSaveState, kWaitOther, kWaitSites };
const char* wait_name(WaitSite s);

extern std::atomic<bool> g_on;
inline bool enabled() { return g_on.load(std::memory_order_relaxed); }

namespace detail {
// the pass being executed (render thread) / the tag being emitted (game thread): one per thread
extern thread_local Tag t_tag;
// exact counters, per tag (render thread only; count() is the only writer)
struct Counters { uint64_t v[kTagCount][kCounters]; };
extern Counters g_counters;
inline void count(Counter c, uint64_t n) {
    if (!n || !enabled()) return;
    g_counters.v[t_tag][c] += n;
}
}  // namespace detail

inline Tag current_tag() { return detail::t_tag; }
// exact counters of the current pass tag (no clocks; render thread)
inline void count(Counter c, uint64_t n = 1) { detail::count(c, n); }

// at start (main.cpp): WWHD_FRAME_PROFILE
void start();
// the Dev tab's switch (any thread)
void set_enabled(bool on);
// any thread that is not the render thread (the debug server): applied at the next swap
void request_enabled(bool on);

// a timed part: nested scopes keep their own self time (a child's time is taken off its parent), so
// overlapping parts (physics inside logic) read correctly. A scope of the part already on top is not
// counted twice. waitSite (a WaitSite, or -1): the outermost wait scope records its whole span there.
struct Scope {
    Part part;
    uint64_t started;
    int site;
    explicit Scope(Part p, int waitSite = -1);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// a timed part without a scope (the renderer's sampled draw stages, already scaled to per-frame ns)
void add(Part p, uint64_t ns);
// a wait without a scope (render_sync, drawoff): not recorded inside an enclosing wait scope
void wait_site(WaitSite s, uint64_t ns);

// game thread: the commands recorded from here on carry TAG (one command; no restore). PassTag
// restores the enclosing tag when it ends.
void set_tag(Tag t);
struct PassTag {
    Tag prev;
    explicit PassTag(Tag t);
    ~PassTag();
    PassTag(const PassTag&) = delete;
    PassTag& operator=(const PassTag&) = delete;
};
// render thread: set the tag for native work that records its own passes (present, post, overlay)
struct RenderTag {
    Tag prev;
    explicit RenderTag(Tag t) : prev(detail::t_tag) { detail::t_tag = t; }
    ~RenderTag() { detail::t_tag = prev; }
    RenderTag(const RenderTag&) = delete;
    RenderTag& operator=(const RenderTag&) = delete;
};
// render thread: OP_PROFILE_TAG executed (the game's tag for the commands that follow)
void execute_tag(Tag t);

// render thread: a sampled draw's cost (ns), index bytes and stage ns (lookup, index, resource, state,
// submit; scaled like the cost), for the window's histogram and slowest list
void draw_sample(uint64_t ns, uint32_t prim, uint32_t count, uint32_t vs, uint32_t ps, uint32_t indexBytes,
                 const uint64_t* stage);

// the render thread, at each swap: counts frames and keeps the frame history; every 120 frames it
// logs the window and resets it
void frame_end(bool hold = false);
// the last complete report ("" before the first one), for the Dev tab
std::string latest_report();
// the frame history: a fixed in-memory ring, written to logs/fprof_history.txt on request (done by
// the render thread at the next swap, so nothing reads it while it is written)
void request_history_dump();
constexpr const char* kHistoryPath = "logs/fprof_history.txt";

}  // namespace fprof
