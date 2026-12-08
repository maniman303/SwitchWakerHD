// The deko3d side of same-state draw runs: the hook, the O1 switches and the counters. draw.cpp does
// the actual replay (plan_replay/replay_pieces); see docs/grass-batching-o1-replay-plan.md.
#include "batch_dk.h"

#include <atomic>
#include <cstdlib>
#include <cstring>

#include "Cafe/HW/Latte/ISA/RegDefines.h"
#include "gx2/gx2_cmd.h"
#include "../draw_batch.h"
#include "runtime.h"

namespace deko_batch {
namespace {

bool env_on(const char* name, bool fallback) {
    const char* e = std::getenv(name);
    if (!e || !*e) return fallback;
    return std::strcmp(e, "0") != 0;
}

// Render thread writes (install/set_runs); the game thread's command processor reads runs_on() through can_hold.
// On by default: same-state draw runs are a measured performance feature (the tall grass), not a diagnostic.
// WWHD_DK_RUNS=0 turns them off (the Dev tab switches them while the game runs; not saved).
std::atomic<bool> g_runs{env_on("WWHD_DK_RUNS", true)};
std::atomic<bool> g_replay{env_on("WWHD_DK_REPLAY", true)};
// (6.5) a continuation copies its one changed block, binds it and draws instead of going through plan_replay and a
// 2-piece batch: expected 0.1-0.3 ms at ~1250 continuations, and the A/B's third window
std::atomic<bool> g_direct{env_on("WWHD_DK_DIRECT", true)};
std::atomic<bool> g_installed{false};

// Render thread only: note_decline/note_replay in draw.cpp and stats_take in the 5 s stats line.
Stats g_stats;

}  // namespace

bool runs_on() { return g_runs.load(std::memory_order_relaxed); }
bool replay_on() { return g_replay.load(std::memory_order_relaxed); }
bool direct_on() { return g_direct.load(std::memory_order_relaxed); }
bool time_on() {
    static const bool on = env_on("WWHD_DK_RUNS_TIME", false);
    return on;
}

void set_runs(bool on) { g_runs.store(on, std::memory_order_relaxed); }

void set_replay(bool on) { g_replay.store(on, std::memory_order_relaxed); }

void set_direct(bool on) { g_direct.store(on, std::memory_order_relaxed); }

bool grass_program(const uint32_t* regs) {
    if (regs[Latte::REGADDR::VGT_GS_MODE]) return false;
    const uint32_t vsSize = regs[mmSQ_PGM_START_VS + 1] << 3;
    return vsSize == 832 || vsSize == 1120 || vsSize == 1648;
}

namespace {
// (6.3, step 1) covers() is a binary search over every block the active display list bound (hundreds in a grass pass),
// and its answer for a block is stable while that snapshot is the active one: the blocks do not move. One entry per
// vertex-shader block index: a sequence start asks about all 16 in order and the next clump asks about its own block
// again, so the same slots are re-asked rather than a stream of addresses through a hashed table (which evicted the 15
// shared entries on every clump's block). A miss is the same call as before.
struct CoverMemo {
    uint64_t snapshot = 0;
    uint32_t addr = 0, size = 0;
    bool covered = false;
};
CoverMemo g_cover[16];
const bool g_coverTime = time_on();  // (the counters below are the WWHD_DK_RUNS_TIME diagnostic: not for players)
}  // namespace

bool covered(uint32_t block, uint32_t addr, uint32_t size) {
    const uint64_t snapshot = gx2::submitted_uniforms_id();
    CoverMemo& slot = g_cover[block & 15];
    if (slot.snapshot == snapshot && slot.addr == addr && slot.size == size) {
        if (g_coverTime) ++g_stats.coverHits;
        return slot.covered;
    }
    if (g_coverTime) ++g_stats.coverScans;
    const bool ok = gx2::submitted_uniform_covers(addr, size);
    slot = {snapshot, addr, size, ok};
    return ok;
}

bool can_hold(const uint32_t* regs) {
    // The tall grass is the model known to be safe to hold: one shared mesh, one matrix block per tuft, and a
    // uniform block the submitted display list pins. Other repeated draws (the sea's scroll, J3D parts) read
    // vertex or block data the game may rewrite while a deferred run waits; deferring them lost whole model parts.
    // Start with the three grass vertex programs (their guest sizes, as gfx/vulkan/draw.cpp's kGrassVs comment).
    if (!runs_on() || !grass_program(regs)) return false;
    // Nothing will be replayed, so no block will be read again: the sequence may start without the scan below (it is
    // ~1.8 us, and without it the detection-only window costs what runs-off does; each replayed block is checked
    // against the snapshot again in same_state_continue anyway).
    if (!replay_on()) return true;
#if defined(WWHD_DECOMP_FAST) || defined(WWHD_HAS_DEKO3D)
    // A continuation reads a block's bytes at its own draw; a block the display-list snapshot does not pin
    // may have been rewritten by the game in the meantime (the sea's scroll block, the sky): such a run must not
    // be replayed.
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t addr = regs[mmSQ_VTX_UNIFORM_BLOCK_START + i * 7];
        if (!addr) continue;
        const uint32_t raw = regs[mmSQ_VTX_UNIFORM_BLOCK_START + i * 7 + 1] + 1;
        const uint32_t size = raw < 0x10000 ? raw : 0x10000;
        if (!covered(i, addr, size)) return false;
    }
#endif
    return true;
}

void install() {
    if (!g_installed.exchange(true, std::memory_order_acq_rel)) {
        draw_batch::can_hold() = &can_hold;
        LOG("[dk] same-state draw runs: can_hold installed (on by default; WWHD_DK_RUNS=0 turns them off; Dev tab, "
            "not saved)");
    }
}

void note_decline(Decline why) {
    if (uint32_t(why) < uint32_t(Decline::kCount)) ++g_stats.why[uint32_t(why)];
}
// (2026-12-08) alu_continue's declines, counted apart from the same-state continuation's
bool note_alu_decline(Decline why) {
    if (uint32_t(why) < uint32_t(Decline::kCount)) ++g_stats.aluWhy[uint32_t(why)];
    if (why == Decline::kStateChanged) {
        // the four registers (or ops) that break the most of these, so the report says where they end
        const uint32_t reg = draw_batch::broke_reg();
        Stats::BrokeReg* slot = nullptr;
        for (auto& s : g_stats.aluBroke) {
            if (s.reg == reg) { slot = &s; break; }
            if (!slot || s.count < slot->count) slot = &s;
        }
        if (slot) {
            if (slot->reg != reg) *slot = {reg, 0};
            ++slot->count;
        }
    }
    return false;
}

void note_alu_continued() { ++g_stats.continued; }

void note_replay(uint32_t pieces, uint32_t blocks, uint32_t bytes, uint32_t supportPushes, bool direct) {
    ++g_stats.runs;
    g_stats.pieces += pieces;
    g_stats.blocks += blocks;
    g_stats.bytes += bytes;
    g_stats.supportPushes += supportPushes;
    g_stats.direct += direct;
}

Stats stats_take() {
    const Stats s = g_stats;
    g_stats = {};
    return s;
}

}  // namespace deko_batch
