// Built-in mod "Disable tree cuts blur" (mods/manager.cpp, on by default).
//
// Cutting a small tree calls dTree_data_c::WorkAt, which starts camera shock pattern 4 with flags -33
// (position, FOV, bank and the frame-blur rate) and a vertical direction. The frame blur is a
// previous-frame overlay: its rate is (u8)(30 * res), so the negative shake frames wrap to 160..219
// and the screen is mostly the previous, opposite-phase frame. At 30 fps that holds the frame on two
// of the seven shake frames, which reads as a stutter even though the game keeps 30 fps.
//
// This mod leaves the camera kick alone and removes only SHAKE_BLURE_RATE from that one shock. The
// original effect is unchanged when the switch is off. The hook is at the StartShock call itself, so
// it serves both builds: the normal one runs WorkAt recompiled, and the decomp build keeps WorkAt
// recompiled too because it contains this instruction hook (tools/recomp/hooks_better_tree_cuts.txt).
//
// Start-up / test switch: WWHD_MOD_BETTER_TREE_CUTS=0 turns it off; saved as
// mod.better-tree-cuts.enabled (mods/manager.cpp).
#include <atomic>
#include <cstdlib>

#include "mods.h"
#include "ppc.h"
#include "runtime.h"

namespace mods {
namespace {
std::atomic<bool> g_better_tree_cuts{[] {
    const char* e = getenv("WWHD_MOD_BETTER_TREE_CUTS");
    return !e || atoi(e) != 0;
}()};
}  // namespace

bool better_tree_cuts() { return g_better_tree_cuts.load(std::memory_order_relaxed); }
void set_better_tree_cuts(bool on) {
    if (g_better_tree_cuts.exchange(on, std::memory_order_relaxed) != on)
        LOG("[mods] disable tree cuts blur %s", on ? "on" : "off");
}
}  // namespace mods

// dTree_data_c::WorkAt, just before the StartShock call (the EU build's 025C6C10, canonical
// 025C6C50). r5 is the flags (-33); r4 = pattern 4, r3 = the vibration state, r6 = the shock
// direction. The site runs before the bl, so the call takes the changed flags.
//
// This mod owns tree cuts: while it is on, a tree cut has no frame blur at all, not even the radial
// one ("Radial screen blur" only sees the rate this clears for other shocks).
extern "C" void site_025C6C50(Cpu* c) {
    if (mods::better_tree_cuts()) c->r[5] &= ~0x10u;
}
