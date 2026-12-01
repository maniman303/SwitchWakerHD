// Same-state draw runs on deko3d: the hook and the O1 replay switches (gfx/deko/draw.cpp does the replay).
//
// gx2/draw_runs.h recognizes, at each draw's own position, a one-instance draw that continues the previous one
// (same arguments, only vertex-shader uniform block addresses changed; the grass draws one tuft a draw, each with
// its own matrix block) and sets draw_batch::continues(). This renderer rebuilds only the changed blocks/support
// entries and draws it (docs/grass-batching-o1-replay-plan.md, section 20). There is no hold and no batch.
//
// WWHD_DK_RUNS installs the hook (on by default: it is a measured performance feature; the Dev tab switches it
// while the game runs; WWHD_DK_RUNS=0 turns it off).
// WWHD_DK_REPLAY (on when the hook is on) replays a recognized continuation; off draws every draw the full way
// (the detection-only A/B window).
#pragma once
#include <cstdint>

namespace deko_batch {

// Why a same-state continuation was not replayed (the counters behind the [dk] draw runs line).
enum class Decline : uint8_t {
    kRunsOff,
    kReplayOff,
    kTrace,        // per-draw trace or frame capture
    kTargetTrace,  // WWHD_DK_TRACE_TARGET: it notes/captures a draw before the shader-ready point
    kGeometry,     // a geometry shader
    kAo,           // the ambient-occlusion programs change the support block in place
    kNoShader,     // no decompiler output for the block list
    kZeroBlock,    // a read, changed block with address 0
    kSupportMode,  // the support block varies and WWHD_DK_UF_CACHE is not 2
    kScratchCap,   // the run's block scratch is above kReplayScratchMax
    kScratchFull,  // stream_alloc failed
    kNoBlocks,     // no block address changed: the pieces may share one block whose bytes the game rewrites
    kUnreadBlock,  // a changed block is not in the shader's bound/remapped mapping (conservative)
    kCount,
};

struct Stats {
    uint64_t runs = 0;             // continuations replayed (one draw each)
    uint64_t pieces = 0;           // the same, as draws
    uint64_t blocks = 0;           // per-piece UBO binds
    uint64_t bytes = 0;            // scratch bytes allocated
    uint64_t supportPushes = 0;    // continuations whose ufBlock was repacked/pushed
    uint64_t why[static_cast<uint32_t>(Decline::kCount)]{};
};

bool runs_on();      // the Dev tab / WWHD_DK_RUNS switch
bool replay_on();    // the Dev tab / WWHD_DK_REPLAY switch
void set_runs(bool on);
void set_replay(bool on);

// The whitelist part of can_hold, cheap enough for the per-draw hook: the three tall-grass vertex programs and no
// geometry shader. A draw that is not one skips the hook's block scan entirely.
bool grass_program(const uint32_t* regs);

// May a draw with these registers continue a same-state run? (grass_program() and the submitted-block coverage)
bool can_hold(const uint32_t* regs);

// Registers can_hold once (renderer init / first frame) and refreshes runs_requested from runs_on().
void install();

// Render thread only (the draw path and the 5 s stats line).
void note_decline(Decline why);
void note_replay(uint32_t pieces, uint32_t blocks, uint32_t bytes, uint32_t supportPushes);
Stats stats_take();

}  // namespace deko_batch
