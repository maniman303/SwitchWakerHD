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

// Render thread writes (install/set_runs); the game thread's command processor reads through runs_requested().
std::atomic<bool> g_runs{env_on("WWHD_DK_RUNS", false)};
std::atomic<bool> g_replay{env_on("WWHD_DK_REPLAY", true)};
std::atomic<bool> g_installed{false};

// Render thread only: note_decline/note_replay in draw.cpp and stats_take in the 5 s stats line.
Stats g_stats;

}  // namespace

bool runs_on() { return g_runs.load(std::memory_order_relaxed); }
bool replay_on() { return g_replay.load(std::memory_order_relaxed); }

void set_runs(bool on) {
    g_runs.store(on, std::memory_order_relaxed);
    draw_batch::runs_requested().store(on, std::memory_order_relaxed);
}

void set_replay(bool on) { g_replay.store(on, std::memory_order_relaxed); }

bool can_hold(const uint32_t* regs) {
    // (the same renderer condition the Vulkan hook uses; draw.cpp refuses more, e.g. the AO programs)
    if (!runs_on() || regs[Latte::REGADDR::VGT_GS_MODE]) return false;
    // The tall grass is the model known to be safe to hold: one shared mesh, one matrix block per tuft, and a
    // uniform block the submitted display list pins. Other repeated draws (the sea's scroll, J3D parts) read
    // vertex or block data the game may rewrite while a held run waits; deferring them lost whole model parts.
    // Start with the three grass vertex programs (their guest sizes, as gfx/vulkan/draw.cpp's kGrassVs comment).
    const uint32_t vsSize = regs[mmSQ_PGM_START_VS + 1] << 3;
    if (vsSize != 832 && vsSize != 1120 && vsSize != 1648) return false;
#if defined(WWHD_DECOMP_FAST) || defined(WWHD_HAS_DEKO3D)
    // Holding a draw delays when its uniform blocks are read. A block the display-list snapshot does not pin may be
    // rewritten by the game in the meantime (the sea's scroll block, the sky): such a run must not be held.
    for (uint32_t i = 0; i < 16; ++i) {
        const uint32_t addr = regs[mmSQ_VTX_UNIFORM_BLOCK_START + i * 7];
        if (!addr) continue;
        const uint32_t raw = regs[mmSQ_VTX_UNIFORM_BLOCK_START + i * 7 + 1] + 1;
        const uint32_t size = raw < 0x10000 ? raw : 0x10000;
        if (!gx2::submitted_uniform_covers(addr, size)) return false;
    }
#endif
    return true;
}

void install() {
    if (!g_installed.exchange(true, std::memory_order_acq_rel)) {
        draw_batch::can_hold() = &can_hold;
        LOG("[dk] same-state draw runs: hook installed (WWHD_DK_RUNS=1 turns it on; Dev tab, not saved)");
    }
    draw_batch::runs_requested().store(runs_on(), std::memory_order_relaxed);
}

void note_decline(Decline why) {
    if (uint32_t(why) < uint32_t(Decline::kCount)) ++g_stats.why[uint32_t(why)];
}

void note_replay(uint32_t pieces, uint32_t blocks, uint32_t bytes, uint32_t supportPushes) {
    ++g_stats.runs;
    g_stats.pieces += pieces;
    g_stats.blocks += blocks;
    g_stats.bytes += bytes;
    g_stats.supportPushes += supportPushes;
}

Stats stats_take() {
    const Stats s = g_stats;
    g_stats = {};
    return s;
}

}  // namespace deko_batch
