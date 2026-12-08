// Same-state draw runs on deko3d: the O1 switches and the accepter (gfx/deko/draw.cpp does the replay).
//
// gx2 tells this renderer the one thing it cannot compare itself: a register write since the last draw changed
// something a continuation cannot absorb (draw_batch::state_broken(), kept in gx2_core.cpp apply_regs). The renderer
// then checks the last full draw's arguments, programs and block addresses (SameStateDraw in draw.cpp) and rebuilds
// only the changed blocks/support entries, drawing the continuation at its own position. No hold, no batch, and no
// hook in the command loop (docs/grass-batching-o1-draw-time.md, section 6.3).
//
// WWHD_DK_RUNS (on by default: it is a measured performance feature; the Dev tab switches it while the game runs;
// WWHD_DK_RUNS=0 turns it off) decides whether a draw may start a sequence (can_hold()).
// WWHD_DK_REPLAY (on when the runs are on) replays a recognized continuation; off draws every draw the full way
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
    kStateChanged, // a register write since the last draw changed more than a block address (draw_batch::state_broken())
    kUnreadBlock,  // a changed block is not in the shader's bound/remapped mapping (conservative)
    kCount,
};

struct Stats {
    uint64_t runs = 0;             // continuations replayed (one draw each)
    uint64_t pieces = 0;           // the same, as draws
    uint64_t blocks = 0;           // per-piece UBO binds
    uint64_t bytes = 0;            // scratch bytes allocated
    uint64_t supportPushes = 0;    // continuations whose ufBlock was repacked/pushed
    uint64_t direct = 0;           // of the runs: replayed directly (6.5), without the planner and its 2-piece batch
    uint64_t coverScans = 0;       // submitted-block coverage searches (`covers()`, a binary search over the snapshot)
    uint64_t coverHits = 0;        // of those asks: answered by the per-snapshot memo (no search)
    uint64_t why[static_cast<uint32_t>(Decline::kCount)]{};
    // (2026-12-08) the same for alu_continue (a draw whose only changes were uniform registers, blocks, vertex
    // buffers or the index list), counted apart: the two continuations decline for different reasons
    uint64_t aluWhy[static_cast<uint32_t>(Decline::kCount)]{};
    // (2026-12-08) the draws the uniform/index/vertex continuation took (drawn from the last full draw's bindings)
    uint64_t continued = 0;
    // (2026-12-08) for the "state changed" ones, the register (or 0x10000000 | op) that broke it, the four most
    // frequent: which write really ends the sequences the continuation could otherwise take
    struct BrokeReg { uint32_t reg = 0, count = 0; } aluBroke[4]{};
};

bool runs_on();      // the Dev tab / WWHD_DK_RUNS switch
bool replay_on();    // the Dev tab / WWHD_DK_REPLAY switch
bool direct_on();    // the Dev tab / WWHD_DK_DIRECT switch: a continuation replays itself, not through the planner
bool time_on();      // WWHD_DK_RUNS_TIME (a test): the [dk] draw runs diagnostics and the timers that feed them
void set_runs(bool on);
void set_replay(bool on);
void set_direct(bool on);

// The whitelist part of can_hold: the three tall-grass vertex programs and no geometry shader.
bool grass_program(const uint32_t* regs);

// May a draw with these registers start (or go on with) a same-state sequence? (the WWHD_DK_RUNS switch,
// grass_program() and the submitted-block coverage of every block the pieces' draws would read)
bool can_hold(const uint32_t* regs);

// Is [addr, addr + size) inside one block of the active display list's snapshot? (same_state_continue's per-continuation
// check and can_hold's scan; memoized per block index and snapshot - covers() is a binary search over every block the
// list bound)
bool covered(uint32_t block, uint32_t addr, uint32_t size);

// Registers can_hold once (renderer init / first frame).
void install();

// Render thread only (the draw path and the 5 s stats line).
void note_decline(Decline why);
bool note_alu_decline(Decline why);  // alu_continue's, counted apart (Stats::aluWhy); always false
void note_alu_continued();           // alu_continue took the draw (Stats::continued)
void note_replay(uint32_t pieces, uint32_t blocks, uint32_t bytes, uint32_t supportPushes, bool direct = false);
Stats stats_take();

}  // namespace deko_batch
