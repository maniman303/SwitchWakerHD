// Same-state draw runs on deko3d: the hook and the O1 replay switches (gfx/deko/draw.cpp does the replay).
//
// gx2/draw_runs.h holds consecutive one-instance draws that differ only in vertex-shader uniform block
// addresses (the grass draws one tuft a draw, each with its own matrix block) and offers them to the
// renderer as one draw with draw_batch::current() set. This renderer draws piece 0 through the normal
// path and replays the rest with only their changed blocks (docs/grass-batching-o1-replay-plan.md).
//
// WWHD_DK_RUNS installs the hook (off by default; the Dev tab toggles it while the game runs).
// WWHD_DK_REPLAY (on when the hook is on) accepts a run with the replay; off leaves the runs held but
// declines them, which measures the hold overhead against the old full path.
#pragma once
#include <cstdint>

namespace deko_batch {

// Why a held run was not replayed (the counters behind the [dk] draw runs line).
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
    uint64_t runs = 0;             // runs replayed as N GPU draws
    uint64_t pieces = 0;           // pieces in them
    uint64_t blocks = 0;           // per-piece UBO binds
    uint64_t bytes = 0;            // scratch bytes allocated
    uint64_t supportPushes = 0;    // pieces whose ufBlock was repacked/pushed
    uint64_t why[static_cast<uint32_t>(Decline::kCount)]{};
};

bool runs_on();      // the Dev tab / WWHD_DK_RUNS switch
bool replay_on();    // the Dev tab / WWHD_DK_REPLAY switch
void set_runs(bool on);
void set_replay(bool on);

// May a draw with these registers start a held run? (no geometry shader; more refusals are in draw.cpp)
bool can_hold(const uint32_t* regs);

// Registers can_hold once (renderer init / first frame) and refreshes runs_requested from runs_on().
void install();

// Render thread only (the draw path and the 5 s stats line).
void note_decline(Decline why);
void note_replay(uint32_t pieces, uint32_t blocks, uint32_t bytes, uint32_t supportPushes);
Stats stats_take();

}  // namespace deko_batch
