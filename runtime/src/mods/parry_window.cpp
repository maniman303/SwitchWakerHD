// Built-in mod "Earlier parry prompt" (mods/manager.cpp, off by default): docs/parry-prompt-mod.md.
//
// The parry opening is a locked-on enemy's fopEn_enemy_c parry fields: setSpecialBattle (023EC370)
// turns them into play.mDoStatus = 0x1A (the flashing A prompt, its sound and the green sword glow),
// and changeSpecialBattle (023E5400) turns the A press into procBtJump / procBtRoll /
// procBtVerticalJump. The document has the full picture.
//
// The mod moves the *start* of that opportunity earlier and keeps its end:
//  - timeline enemies (Bokoblin, Darknut, Floormaster, Orca) publish a frame number (or an animation
//    frame) in mBtNowFrame and a start/end in the same unit. The two player-side compares are shifted
//    by the mod's lead, scaled by the enemy's animation rate, so the slider is in real seconds. The
//    rate is measured from successive mBtNowFrame values (the Bokoblin's is hand-stepped by the
//    animation speed; Darknut/Floormaster/Orca use the morf frame);
//  - Moblin, ChuChu, Mothula, Magtail and final Ganondorf publish only a boolean "in the opening"
//    (mBtNowFrame is a constant while it is on), so their own window start is moved earlier at the
//    point their execute opens it. Those counters/timers are 30 Hz.
// Ganondorf's opening starts at a guard reaction (not a comparison); extending its timer only moves
// the end, so it is deliberately left vanilla here (the document flags it as a separate decision).
//
// Switches: the mod switch (WWHD_MOD_PARRY_WINDOW) and the lead in seconds (WWHD_MOD_PARRY_LEAD,
// 0..1, default 0.5). WWHD_PARRY_LOG=1 logs the adjustments. Off or 0: the game's own code exactly.
// Hooks: tools/recomp/hooks_parry_window.txt (canonical/USA instruction addresses; the recompiler
// translates them for every build). The decompilation submodule is not touched.
#include <atomic>
#include <cmath>
#include <cstdlib>

#include "mods.h"
#include "runtime.h"
#include "ppc.h"

namespace mods {
namespace {

std::atomic<bool> g_on{[] {
    const char* e = getenv("WWHD_MOD_PARRY_WINDOW");
    return e && atoi(e) != 0;
}()};

std::atomic<float> g_lead{[] {
    const char* e = getenv("WWHD_MOD_PARRY_LEAD");
    if (!e) return 0.5f;
    char* end = nullptr;
    const float v = strtof(e, &end);
    return end != e && *end == '\0' && std::isfinite(v) && v >= 0.f && v <= 1.f ? v : 0.5f;
}()};

bool log_on() {
    static const bool on = getenv("WWHD_PARRY_LOG") != nullptr;
    return on;
}

bool actor_ok(uint32_t p) {
    return p >= mem::kMem2Start && p <= mem::kMem2End - 0x3C8;
}

// The lead in 30 Hz frames (the boolean-window families count 30 Hz frames).
int lead30() {
    if (!g_on.load(std::memory_order_relaxed)) return 0;
    const float s = g_lead.load(std::memory_order_relaxed);
    if (!(s > 0.f)) return 0;
    int f = int(std::lround(double(s) * 30.0));
    return f > 0 ? f : 1;
}

// Timeline frame rate: mBtNowFrame units per 30 Hz frame (the mod's seconds -> its frames). The
// player hooks see the enemy's raw now; successive values give the animation rate (1.0, 1.2, 0.5...).
struct RateState {
    uint32_t enemy = 0;
    uint64_t step = 0;
    float now = 0;
    float scale = 1;
};
RateState g_rate;  // game thread only

float rate_for(uint32_t enemy, float now) {
    if (!actor_ok(enemy)) {
        g_rate = {};
        return 1;
    }
    const uint64_t s = step();
    if (g_rate.enemy != enemy) {
        g_rate = {enemy, s, now, 1};
        return 1;
    }
    if (s > g_rate.step) {
        const float dt = float(s - g_rate.step);
        const float d = now - g_rate.now;
        if (now + 2.0f < g_rate.now) {
            g_rate.scale = 1;  // a new attack (the frame reset)
        } else if (std::isfinite(d) && std::fabs(d) >= 0.02f && std::fabs(d) <= 4.0f * dt) {
            const float r = std::fabs(d) / dt;
            if (r >= 0.1f && r <= 3.0f) g_rate.scale = r;
        }
        g_rate.step = s;
        g_rate.now = now;
    }
    return g_rate.scale;
}

int lead_frames_for(uint32_t enemy, float now) {
    if (!g_on.load(std::memory_order_relaxed)) return 0;
    const float s = g_lead.load(std::memory_order_relaxed);
    if (!(s > 0.f)) return 0;
    const float rate = rate_for(enemy, now);
    int f = int(std::lround(double(s) * 30.0 * double(rate)));
    return f > 0 ? f : 1;
}

// One log line per logic step at most: the sites run every frame, the log is a diagnostic.
void log_site(const char* what, uint32_t enemy, int a = 0, int b = 0, int c = 0) {
    if (!log_on()) return;
    static uint64_t last = 0;
    const uint64_t s = step();
    if (s == last) return;
    last = s;
    LOG("[parry] %s enemy %08X ctx %d %d %d step %llu", what, enemy, a, b, c,
        (unsigned long long)s);
}

// f0 = mBtStartFrame - 1.5 at 023EC448 (setSpecialBattle); f13 = mBtStartFrame at 023E545C
// (changeSpecialBattle). Both are the fcmp's operands; change only the lower bound.
void shift_start_fpr(Cpu* c, int reg, uint32_t enemy, float now) {
    const int f = lead_frames_for(enemy, now);
    if (f <= 0) return;
    c->f[reg].ps0 -= double(f);
    c->f[reg].ps1 = c->f[reg].ps0;
    log_site(reg == 0 ? "setSpecialBattle" : "changeSpecialBattle", enemy, f, int(g_rate.scale * 100 + 0.5f), 0);
}

// A comparison threshold in r[reg] (ChuChu/Mothula/Magtail/final Ganondorf): lower it, clamped at 0.
void lower_threshold(Cpu* c, int reg, const char* what) {
    const int f = lead30();
    if (f <= 0) return;
    const int32_t v = int32_t(c->r[reg]) - f;
    c->r[reg] = uint32_t(v < 0 ? 0 : v);
    log_site(what, 0, f, 0, 0);
}

// Moblin (daMo2_Execute): mBtCounter counts 30 Hz frames; mBtWindow1Start/2Start open the timer.
// mBtCounter 0x2D4C, start1 0x2D4E, len1 0x2D50, start2 0x2D52, len2 0x2D54, timer 0x2D56.
// mBtNowFrame 0x3C0. Runs at the end of both paths of the window block, after the original's
// now=100/now=5 store; opening here keeps the original closing counter.
void moblin_early(uint32_t actor) {
    const int f = lead30();
    if (f <= 0 || !actor_ok(actor)) return;
    const int counter = int16_t(ld16(actor + 0x2D4C));
    if (counter < 0) return;
    const int s1 = int16_t(ld16(actor + 0x2D4E)), l1 = int16_t(ld16(actor + 0x2D50));
    const int s2 = int16_t(ld16(actor + 0x2D52)), l2 = int16_t(ld16(actor + 0x2D54));
    int best = 0;
    if (counter >= s1 - f && counter < s1 && l1 > 0) best = l1 + (s1 - counter);
    if (counter >= s2 - f && counter < s2 && l2 > 0) {
        const int t = l2 + (s2 - counter);
        if (t > best) best = t;
    }
    if (best <= 0) return;
    const int timer = int16_t(ld16(actor + 0x2D56));
    if (best > timer) st16(actor + 0x2D56, uint16_t(best));
    stf32(actor + 0x3C0, 5.0);  // mBtNowFrame: in the opening
    log_site("moblin", actor, counter, best, s1);
}

}  // namespace

bool parry_window() { return g_on.load(std::memory_order_relaxed); }
void set_parry_window(bool on) {
    if (g_on.exchange(on, std::memory_order_relaxed) != on) LOG("[parry] earlier parry prompt %s", on ? "on" : "off");
}
float parry_lead() { return g_lead.load(std::memory_order_relaxed); }
void set_parry_lead(float seconds) {
    if (!std::isfinite(seconds) || seconds < 0.f) seconds = 0.f;
    if (seconds > 1.f) seconds = 1.f;
    if (g_lead.exchange(seconds, std::memory_order_relaxed) != seconds)
        LOG("[parry] lead %.1f s", double(seconds));
}

// ---- timeline family: the two player comparisons ------------------------------------------------
// setSpecialBattle 023EC44C (EU) / 023EC448 (canonical): fcmpu (start - 1.5), now; r31 = enemy.
extern "C" void site_023EC448(Cpu* c) {
    if (!g_on.load(std::memory_order_relaxed)) return;
    shift_start_fpr(c, 0, c->r[31], float(c->f[12].ps0));
}
// changeSpecialBattle 023E5460 (EU) / 023E545C (canonical): fcmpu start, now; r4 = enemy.
extern "C" void site_023E545C(Cpu* c) {
    if (!g_on.load(std::memory_order_relaxed)) return;
    shift_start_fpr(c, 13, c->r[4], float(c->f[0].ps0));
}

// ---- boolean-window family: move each enemy's own window start earlier --------------------------
// Moblin: the two exits of the window block (now=5 path and now=100 path), r31 = actor.
extern "C" void site_021CC378(Cpu* c) { moblin_early(c->r[31]); }
extern "C" void site_021CC3E0(Cpu* c) { moblin_early(c->r[31]); }
// ChuChu daCC_Execute: r9 = REG_F(8,7), the lower mAttackFrame threshold.
extern "C" void site_0210F014(Cpu* c) { lower_threshold(c, 9, "chuchu"); }
// Mothula daGM_Execute: the two window paths, r7 = mAttackStartFrame.
extern "C" void site_0214F068(Cpu* c) { lower_threshold(c, 7, "mothula"); }
extern "C" void site_0214F0C4(Cpu* c) { lower_threshold(c, 7, "mothula2"); }
// Magtail daMt_Execute: r9 = mAttackStartFrame.
extern "C" void site_021DAC84(Cpu* c) { lower_threshold(c, 9, "magtail"); }
// final Ganondorf: the two mSwingHitFrame set points; r9 = mSwingHitFrame, used both for the trigger
// compare and for mSwingHitEndFrame - r9 (so lowering it moves the trigger earlier and keeps the
// original end frame).
extern "C" void site_02139590(Cpu* c) { lower_threshold(c, 9, "fganon"); }
extern "C" void site_0213CDF4(Cpu* c) { lower_threshold(c, 9, "fganon2"); }

}  // namespace mods
