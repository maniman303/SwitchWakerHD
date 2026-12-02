// Built-in mod "Relaxed pick ups" (mods/manager.cpp, off by default).
//
// The game rebuilds the attention action list from scratch every frame with a hard range/angle/height test and no
// hysteresis. The entry that list holds is the whole "Pick Up" prompt: dAttention_c::getActionBtnB (024EE094) hands it
// to daPy_lk_c::setAtnList, setDoStatus turns its type into play.mDoStatus (0x04 carry, 0x0B door/chest, 0x1C ship),
// and checkNextActionFromButton acts on that same byte - the prompt's word and A's action are one status.
//
// While Link runs past a pot the test passes for only one or two logic steps (33-66 ms), while the press that answers
// the prompt arrives a few steps later (a reaction is about 0.2 s, plus the step between the drawn prompt and the
// press). By then the entry is gone, mDoStatus falls through to 0x0C and A rolls. Measured in a live session with
// WWHD_PLAYCTX_LOG=1: 17 of the 43 action-status windows lasted 1-2 steps, and every one of them ended in the roll
// status (docs/prompt-action-mismatch.md has the trace and the code paths).
//
// This mod keeps the target the prompt showed. At the top of getActionBtnB, before the game scans the list,
//  - the frame's own best action entry is taken as the latch and the hold is rearmed;
//  - if there is none and the hold still lasts, the latched target is put back into the list (at its end, so any other
//    prompt keeps priority) while it is still in reach - the same distance/height window, attention flags and event
//    condition the game asks for, only without the front-angle test, which is what running past a pot breaks. Link then
//    picks it up, opens it or climbs in with the game's own code; nothing else is changed.
//
// The hold is 15 logic steps (0.5 s at the game's 30 Hz; the clock is the same at the port's true 60). It is rearmed
// every frame the game itself finds a target; an entry this mod put back must not rearm it, or the hold would never
// end, which is why the scan runs before the insertion.
//
// Start-up / test switch: WWHD_MOD_RELAXED_PICK=0 turns it off; saved as mod.relaxed-picking.enabled
// (mods/manager.cpp). The hook is tools/recomp/hooks_relaxed_pick.txt (@024EE0A4, the prologue's first free slot of
// getActionBtnB: 024EE094 is the function's entry, 024EE090 the trailing blr of the function before it).
//
// Recompiled build only, by design: the decomp version replaces getActionBtnB with decompiled code, so this hook does
// not sit in it there and the mod has no effect in that (opt-in, experimental) build. Nothing in the decompilation
// submodule is changed for it (AGENTS.md, "Never edit decomp/").
#include <atomic>
#include <cmath>
#include <cstdlib>

#include "mods.h"
#include "runtime.h"
#include "guest_addr.h"
#include "ppc.h"

namespace mods {
namespace {

std::atomic<bool> g_relaxed_pick{[] {
    const char* e = getenv("WWHD_MOD_RELAXED_PICK");
    return e && atoi(e) != 0;
}()};

// dAttention_c (HD 0x198) and its action list (dAttList_c, 0x10 each: weight, distance, type, actor id)
enum : unsigned { kAttPlayer = 0x00, kAttAList = 0xDC, kAttACount = 0x11C, kAttSlotBytes = 0x10, kAttSlots = 4 };
// fopAc_ac_c
enum : unsigned {
    kActorProcId = 0x04,
    kActorEventCond = 0xFA,
    kActorAttnDist = 0x388,  // distances[8]
    kActorAttnPos = 0x390,
    kActorAttnFlags = 0x39C,
};
// the tables d_attention.cpp reads: the distance rows (0x101D3CC0 up to ang_table at 0x101D5118: 186 rows) and the
// action types (type, mask)
enum : unsigned { kDistTable = 0x101D3CC0, kActTypeTbl = 0x101D5194, kDistRowBytes = 0x1C, kDistRows = 186 };
enum : unsigned { kTypeCarry = 4, kTypeDoor = 5, kTypeTreasure = 6, kTypeShip = 7 };
enum : unsigned { kEvtCndCanDoor = 0x04, kMaskNone = 0 };

// The hold: 15 logic steps (0.5 s at the game's 30 Hz) at the default strength (5). The strength also scales the
// extra reach: 10 is twice that (30 steps, twice the distance row's radius), 0 turns the effect off.
constexpr uint64_t kHoldSteps = 15;
constexpr int kEffectDefault = 5;

struct Latch {
    uint32_t pid = UINT32_MAX;
    uint8_t type = 0;
    uint64_t until = 0;  // step() this holds to
};
Latch g_latch;

std::atomic<int> g_effect{[] {
    const char* e = getenv("WWHD_MOD_RELAXED_PICK_EFFECT");
    if (!e) return kEffectDefault;
    char* end = nullptr;
    const long v = strtol(e, &end, 10);
    if (end == e || *end || v < 0) return kEffectDefault;
    return int(v > 10 ? 10 : v);
}()};

bool reachable(uint32_t p, uint32_t bytes) {
    return p >= mem::kMem2Start && p <= mem::kMem2End - bytes;
}

// the play scene is free-running: no event, no pause/menu, no stage change (the gates the other gameplay mods use)
bool playable() {
    const uint32_t play = GD(0x1046F0B0);
    return !ld8(play + 0x5292) && !ld8(play + 0x514C) && !ld32(GD(0x101F36CC)) && !ld8(GD(0x101EA069));
}

// the action-type mask the attention asks for (act_type_tbl: types 3..7 with 0x8, 0x10, 0x20, 0x40, 0x80)
uint32_t action_mask(unsigned type) {
    for (unsigned i = 0; i < 5; ++i) {
        const uint32_t e = GD(kActTypeTbl) + i * 4;
        if (ld16(e) == type) return ld16(e + 2);
    }
    return kMaskNone;
}

// fopAcM_SearchByID(id, actor**): the answer goes into guest_call's own frame, every register is put back
uint32_t actor_by_id(Cpu* c, uint32_t id) {
    if (!c || !id || id == UINT32_MAX) return 0;
    const Cpu saved = *c;
    const uint32_t out = c->r[1] - 0x30;
    st32(out, 0);
    guest_call(c, GC(0x025D54C4), {id, out});
    const uint32_t actor = ld32(out);
    *c = saved;
    return reachable(actor, 0x10) && ld32(actor + kActorProcId) == id ? actor : 0;
}

// Would the game's own checks still hold for this target with the front-angle test left out? That test is what a
// player running past an object breaks; the distance, the height band, the actor's flags and the event condition are
// the game's (d_attention.cpp calcWeight: check_distace over the two attention points, and the row's limits). SCALE is
// the strength (effect / 5): it multiplies the row's radius, so 10 reaches twice as far as the game itself allows.
bool in_reach(uint32_t actor, uint32_t attention, unsigned type, double scale) {
    const uint32_t mask = action_mask(type);
    if (mask == kMaskNone || !(ld32(actor + kActorAttnFlags) & mask)) return false;
    if ((type == kTypeDoor || type == kTypeTreasure) && !(ld16(actor + kActorEventCond) & kEvtCndCanDoor))
        return false;
    const unsigned idx = ld8(actor + kActorAttnDist + type);
    if (idx >= kDistRows) return false;
    const uint32_t row = GD(kDistTable) + idx * kDistRowBytes;
    const double ymax = ldf32(row + 0x0C), ymin = ldf32(row + 0x10);
    const double radius = ldf32(row + 0x00), angle_adjust = ldf32(row + 0x08);
    const uint32_t player = ld32(attention + kAttPlayer);
    if (!player) return false;
    const double dx = ldf32(actor + kActorAttnPos + 0) - ldf32(player + kActorAttnPos + 0);
    const double dy = ldf32(actor + kActorAttnPos + 4) - ldf32(player + kActorAttnPos + 4);
    const double dz = ldf32(actor + kActorAttnPos + 8) - ldf32(player + kActorAttnPos + 8);
    if (!(dy > ymin) || !(dy < ymax)) return false;
    // the widest the row allows (angle 0), times the strength: the angle is not tested in the grace window
    const double limit = (radius + angle_adjust) * scale;
    return dx * dx + dz * dz <= limit * limit;
}

// put the latched target back at the end of the action list: the game's scan reads the entries in order, so a target
// the game itself found this frame keeps its priority. The weight is the worst, so a later sort would keep it last.
void put_back(uint32_t attention, uint32_t count, const Latch& l) {
    if (count >= kAttSlots) return;
    const uint32_t e = attention + kAttAList + count * kAttSlotBytes;
    stf32(e + 0x00, 1.0e30f);
    stf32(e + 0x04, 0.0f);
    st32(e + 0x08, l.type);
    st32(e + 0x0C, l.pid);
    st32(attention + kAttACount, count + 1);
}

void query(Cpu* c, uint32_t attention) {
    const int effect = g_effect.load(std::memory_order_relaxed);
    if (!g_relaxed_pick.load(std::memory_order_relaxed) || effect <= 0 || !reachable(attention, 0x198) ||
        !playable()) {
        g_latch = {};
        return;
    }
    const double scale = effect / (double)kEffectDefault;
    const uint32_t count = ld32(attention + kAttACount);
    if (!ld32(attention + kAttPlayer) || count > kAttSlots) {
        g_latch = {};
        return;
    }
    // the frame's own target, in the game's scan order (getActionBtnB skips only Speak entries, which are never
    // latched here)
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t e = attention + kAttAList + i * kAttSlotBytes;
        const uint32_t type = ld32(e + 0x08), pid = ld32(e + 0x0C);
        if (type < kTypeCarry || type > kTypeShip || pid == UINT32_MAX) continue;
        const Cpu saved = *c;
        const uint32_t actor = guest_call(c, GC(0x024EBA14), {e});  // dAttList_c::getActor
        *c = saved;
        if (!reachable(actor, 0x10) || ld32(actor + kActorProcId) != pid) continue;
        g_latch.pid = pid;
        g_latch.type = (uint8_t)type;
        g_latch.until = step() + (uint64_t)std::llround((double)kHoldSteps * scale);
        return;
    }
    // nothing this frame: keep what the prompt showed, while the hold lasts and the target is still in reach
    if (g_latch.pid == UINT32_MAX || step() > g_latch.until) {
        g_latch = {};
        return;
    }
    const uint32_t actor = actor_by_id(c, g_latch.pid);
    if (actor && in_reach(actor, attention, g_latch.type, scale)) put_back(attention, count, g_latch);
}

}  // namespace

bool relaxed_pick() { return g_relaxed_pick.load(std::memory_order_relaxed); }
void set_relaxed_pick(bool on) {
    if (g_relaxed_pick.exchange(on, std::memory_order_relaxed) != on) {
        g_latch = {};
        LOG("[mods] relaxed pick ups %s", on ? "on" : "off");
    }
}

// 0..10 (the slider): 0 off, 5 the default hold and reach, 10 twice both
float relaxed_pick_effect() { return float(g_effect.load(std::memory_order_relaxed)); }
void set_relaxed_pick_effect(float value) {
    long v = std::lround(value);
    if (v < 0) v = 0;
    if (v > 10) v = 10;
    if (g_effect.exchange(int(v), std::memory_order_relaxed) != int(v)) {
        g_latch = {};
        LOG("[mods] relaxed pick ups strength %ld", v);
    }
}

// the hook's body (the site below is the only caller)
void relaxed_pick_at(Cpu* c, uint32_t attention) {
    if (!c) return;
    query(c, attention);
}
}  // namespace mods

// dAttention_c::getActionBtnB, right after the prologue (tools/recomp/hooks_relaxed_pick.txt): r3 = the dAttention_c
extern "C" void site_024EE0A4(Cpu* c) { mods::relaxed_pick_at(c, c->r[3]); }
