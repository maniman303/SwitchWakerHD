// Tests for gfx/shadow_fit.h: the mode-2 shadow crop's side hold (docs/shadow-middle-pass-plan.md, 4 A).
//
// What must hold for every input, because a smaller side than the game's own would clip casters and
// receivers out of the shadow map:
//   - the quantised mode never returns less than the frame's need,
//   - the ladder is monotone, on the ladder, and at most one step coarser than what it is given,
//   - a peak holds (no resize inside the window, no resize until the peak has decayed past the deadband),
//   - hold does not grow, off is the game's own value, and a mode change starts over.
#include "gfx/shadow_fit.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
using namespace render;

constexpr float kSteps = 16.0f;
constexpr float kStep = 1.0442738f;  // 2^(1/16)

bool close(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps * std::fmax(1e-6f, std::fmax(std::fabs(a), std::fabs(b)));
}
// the value is on the ladder: the ladder returns it back
bool on_ladder(float v) { return close(shadow_fit_ladder(v, kSteps), v, 1e-5f); }
}  // namespace

int main() {
    // ---- the ladder
    {
        assert(close(shadow_fit_ladder(1024.0f, kSteps), 1024.0f));  // an exact power of two, an exact step
        assert(close(shadow_fit_ladder(2048.0f, kSteps), 2048.0f));
        assert(on_ladder(shadow_fit_ladder(3499.0f, kSteps)));
        assert(shadow_fit_ladder(3499.0f, kSteps) >= 3499.0f);
        // monotone and at most one step coarser than the input
        float last = 0.0f;
        for (int i = 0; i < 4000; i++) {
            const float v = 100.0f + 0.9f * float(i);  // 100 .. ~3700, the crop's range
            const float l = shadow_fit_ladder(v, kSteps);
            assert(l >= v);
            assert(l <= v * kStep + 1e-3f);
            assert(l >= last);
            assert(on_ladder(l));
            last = l;
        }
        // not finite/positive: unchanged
        assert(std::isnan(shadow_fit_ladder(std::nanf(""), kSteps)));
        assert(shadow_fit_ladder(0.0f, kSteps) == 0.0f);
        assert(shadow_fit_ladder(-3.0f, kSteps) == -3.0f);
    }

    // ---- off: the game's own value, always
    {
        ShadowFitState s;
        for (int i = 0; i < 10; i++) assert(shadow_fit_apply(s, 3499.0f + float(i), 100 + i, kShadowFitOff) == 3499.0f + float(i));
    }

    // ---- quantize: the first frame puts the side on the ladder, never below the need
    {
        ShadowFitState s;
        const uint64_t step = 100;
        const float a = shadow_fit_apply(s, 1000.0f, step, kShadowFitQuantize);
        assert(a >= 1000.0f && on_ladder(a));
        // the same band, frame after frame: the side does not move at all
        for (int i = 1; i < 40; i++) assert(shadow_fit_apply(s, 1000.0f, step + i, kShadowFitQuantize) == a);
    }

    // ---- quantize: a wobbling band inside one ladder step stops resizing the map after the first round
    {
        ShadowFitState s;
        const float base = 3000.0f;
        float held = shadow_fit_apply(s, base, 100, kShadowFitQuantize);
        int changes = 0;
        for (int i = 0; i < 200; i++) {
            const float need = base * (1.0f + 0.01f * std::sin(float(i)));  // +/-1 % every frame
            const float out = shadow_fit_apply(s, need, 100 + i, kShadowFitQuantize);
            assert(out >= need);
            if (out != held) {
                changes++;
                held = out;
            }
        }
        // the first side's headroom over the need can be small (anywhere in one ladder step), so the wobble
        // may take one step up; after that it sits inside the step and nothing moves again
        assert(changes <= 1);
        assert(on_ladder(held));
    }

    // ---- quantize: a band that climbs past the held side grows at once (and only then)
    {
        ShadowFitState s;
        const float held = shadow_fit_apply(s, 1000.0f, 100, kShadowFitQuantize);
        assert(shadow_fit_apply(s, 1010.0f, 101, kShadowFitQuantize) == held);  // 1010 <= held
        const float grown = shadow_fit_apply(s, 1200.0f, 102, kShadowFitQuantize);
        assert(grown > 1200.0f && grown > held && on_ladder(grown));
        assert(shadow_fit_apply(s, 1200.0f, 103, kShadowFitQuantize) == grown);
    }

    // ---- quantize: the peak decays; the coarser density comes back only past the deadband
    {
        ShadowFitState s;
        ShadowFitParams p;
        p.windowSteps = 45;
        const float held = shadow_fit_apply(s, 2000.0f, 100, kShadowFitQuantize, p);
        // inside the window the peak keeps the side, whatever the need does
        assert(shadow_fit_apply(s, 800.0f, 110, kShadowFitQuantize, p) == held);
        assert(shadow_fit_apply(s, 800.0f, 140, kShadowFitQuantize, p) == held);
        // a small decay (one ladder step or two) does not resize either
        assert(shadow_fit_apply(s, 1800.0f, 150, kShadowFitQuantize, p) == held);
        // a real drop, a window later, takes the coarser density back, still never below the need
        const float shrunk = shadow_fit_apply(s, 800.0f, 200, kShadowFitQuantize, p);
        assert(shrunk < held && shrunk >= 800.0f && on_ladder(shrunk));
    }

    // ---- quantize: never below the need, over a random walk of a moving band
    {
        ShadowFitState s;
        ShadowFitParams p;
        uint32_t rng = 12345;
        float need = 1500.0f;
        for (uint64_t step = 1; step < 400; step++) {
            rng = rng * 1664525u + 1013904223u;
            need *= 1.0f + 0.02f * (float(int(rng >> 24) - 128) / 128.0f);  // +/-2 % a frame
            if (need < 300.0f) need = 300.0f;
            if (need > 4000.0f) need = 4000.0f;
            const float out = shadow_fit_apply(s, need, step, kShadowFitQuantize, p);
            assert(out >= need);  // the one guarantee the crop cannot do without
            assert(on_ladder(out));
        }
    }

    // ---- quantize: a big change (a stage, a camera cut) is taken now, not held
    {
        ShadowFitState s;
        const float small = shadow_fit_apply(s, 1000.0f, 100, kShadowFitQuantize);
        const float big = shadow_fit_apply(s, 3000.0f, 101, kShadowFitQuantize);
        assert(big >= 3000.0f && big > small);
    }

    // ---- windowSteps 0: quantise each need with no peak; a rising need grows at once (the 12-step deadband
    // still holds the side against small drops, covered by the deadband test below)
    {
        ShadowFitState s;
        ShadowFitParams p;
        p.windowSteps = 0;
        for (int i = 0; i < 50; i++) {
            const float need = 2000.0f + 75.0f * float(i);
            assert(shadow_fit_apply(s, need, 100 + i, kShadowFitQuantize, p) == shadow_fit_ladder(need, kSteps));
        }
    }

    // ---- a step going backwards (a loaded state) starts a new window rather than holding a stale peak
    {
        ShadowFitState s;
        const float held = shadow_fit_apply(s, 1000.0f, 100, kShadowFitQuantize);
        const float after = shadow_fit_apply(s, 3000.0f, 5, kShadowFitQuantize);
        assert(after >= 3000.0f && after > held);
    }

    // ---- a mode change starts over
    {
        ShadowFitState s;
        const float held = shadow_fit_apply(s, 3000.0f, 100, kShadowFitQuantize);
        assert(shadow_fit_apply(s, 1000.0f, 101, kShadowFitOff) == 1000.0f);
        const float fresh = shadow_fit_apply(s, 1000.0f, 102, kShadowFitQuantize);
        assert(fresh < held && fresh >= 1000.0f && on_ladder(fresh));
    }

    // ---- degenerate inputs are the game's own value
    {
        ShadowFitState s;
        assert(std::isnan(shadow_fit_apply(s, std::nanf(""), 1, kShadowFitQuantize)));
        assert(shadow_fit_apply(s, 0.0f, 2, kShadowFitQuantize) == 0.0f);
        assert(shadow_fit_apply(s, -10.0f, 3, kShadowFitQuantize) == -10.0f);
    }

    // ---- the tight side: the slice's footprint, not its diagonal
    {
        // a frustum slab: near plane 1 x 1 at z = 2, far plane 6 x 3 at z = 8, world space
        float corners[8][3];
        for (int i = 0; i < 8; i++) {
            const bool far = i >= 4;
            corners[i][0] = (i == 1 || i == 2 || i == 5 || i == 6) ? (far ? 3.0f : 0.5f) : (far ? -3.0f : -0.5f);
            corners[i][1] = (i == 2 || i == 3 || i == 6 || i == 7) ? (far ? 1.5f : 0.5f) : (far ? -1.5f : -0.5f);
            corners[i][2] = far ? 8.0f : 2.0f;
        }
        float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const float side = shadow_fit_tight_side(corners, unit, identity, 1.0f);
        assert(close(side, 6.0f));  // the far plane's width (6) is the longer axis
        const float margin = shadow_fit_tight_side(corners, unit, identity, 1.06f);
        assert(close(margin, 6.36f));
        // the light's transform moves the footprint, not its size
        float moved[12] = {1, 0, 0, 100, 0, 1, 0, -50, 0, 0, 1, 7};
        assert(close(shadow_fit_tight_side(corners, moved, identity, 1.0f), side));
        // the projection's x/y scale is applied, and a projection that turns the slab (x and y swapped)
        // gives the same larger axis
        float scaled[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        assert(close(shadow_fit_tight_side(corners, unit, scaled, 1.0f), 12.0f));
        float turned[16] = {0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        assert(close(shadow_fit_tight_side(corners, unit, turned, 1.0f), 6.0f));
        // the diagonal of the same slab is the game's own side: always at least the footprint
        float diagonal = 0.0f;
        for (int a = 0; a < 8; a++)
            for (int b = a + 1; b < 8; b++) {
                const float dx = corners[a][0] - corners[b][0], dy = corners[a][1] - corners[b][1],
                            dz = corners[a][2] - corners[b][2];
                diagonal = std::max(diagonal, std::sqrt(dx * dx + dy * dy + dz * dz));
            }
        assert(diagonal > side);
        // degenerate input: the caller keeps the game's own side
        corners[3][0] = std::nanf("");
        assert(shadow_fit_tight_side(corners, unit, identity, 1.06f) == 0.0f);
        corners[3][0] = 0.0f;
        assert(shadow_fit_tight_side(corners, unit, identity, 0.0f) == 0.0f);
        float no_depth[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};  // w = 0 everywhere
        assert(shadow_fit_tight_side(corners, unit, no_depth, 1.06f) == 0.0f);
    }

    // ---- the gate: only with Shadow filtering on (any level but 0), and never with the mode off
    {
        assert(shadow_fit_enabled(kShadowFitQuantize, 1));
        assert(shadow_fit_enabled(kShadowFitQuantize, 4));
        assert(shadow_fit_enabled(kShadowFitTight, 2));
        assert(!shadow_fit_enabled(kShadowFitQuantize, 0));  // the setting's default: the game's own crop
        assert(!shadow_fit_enabled(kShadowFitTight, 0));
        assert(!shadow_fit_enabled(kShadowFitOff, 3));
        assert(!shadow_fit_enabled(-1, 3) && !shadow_fit_enabled(kShadowFitCount, 3));
    }

    // ---- the raw windowed-peak shape is tested through the modes above; the near cascade's crop is not
    // held any more (docs/shadow-middle-pass-plan.md, 4 B), so no crop-row helper remains.

    // ---- tight uses the same hold as quantize (the hook hands it the tighter need)
    {
        ShadowFitState s;
        const float held = shadow_fit_apply(s, 1000.0f, 100, kShadowFitTight);
        assert(held >= 1000.0f && on_ladder(held));
        for (int i = 1; i < 40; i++) assert(shadow_fit_apply(s, 1000.0f, 100 + i, kShadowFitTight) == held);
        const float back = shadow_fit_apply(s, 900.0f, 200, kShadowFitQuantize);  // a mode change starts over
        assert(back >= 900.0f && on_ladder(back));
    }

    // ---- the tight footprint swings ~25 % as the camera turns around the sun (Continuous+ log: need
    // 7804..10265 at a constant 4395 band). The 12-step deadband must hold the crop through the turn;
    // only a real drop (>~41 %) may shrink it. See docs/shadow-middle-pass-plan.md section 8.5a.
    {
        ShadowFitState s;
        ShadowFitParams p;
        const float held = shadow_fit_apply(s, 10265.0f, 1000, kShadowFitTight, p);
        assert(held >= 10265.0f && on_ladder(held));
        int changes = 0;
        for (uint64_t step = 1001; step < 1001 + 45 * 8; step++) {
            const float phase = 6.2831853f * float((step - 1000) % 60) / 60.0f;  // 2 s yaw cycle
            const float need = 7804.0f + 0.5f * (10265.0f - 7804.0f) * (1.0f + std::sin(phase));
            const float out = shadow_fit_apply(s, need, step, kShadowFitTight, p);
            assert(out >= need);
            if (out != held) changes++;
        }
        assert(changes == 0);
        // ~25 % below the held side is inside the 12-step deadband: it stays held through the window
        float still = held;
        for (uint64_t step = 1001 + 45 * 8; step < 1001 + 45 * 12; step++) {
            still = shadow_fit_apply(s, 7500.0f, step, kShadowFitTight, p);
            assert(still == held);
        }
        // a real drop (>41 % below held) shrinks after the peak window decays
        float shrunk = still;
        uint64_t step = 1001 + 45 * 12;
        for (int i = 0; i < 2 * 45; i++) shrunk = shadow_fit_apply(s, 5500.0f, step + uint64_t(i), kShadowFitTight, p);
        assert(shrunk < held && shrunk >= 5500.0f && on_ladder(shrunk));
    }

    // ---- names
    assert(shadow_fit_from_name("tight") == kShadowFitTight);
    assert(shadow_fit_from_name("2") == kShadowFitTight);
    assert(shadow_fit_from_name("quantize") == kShadowFitQuantize);
    assert(shadow_fit_from_name("quantise") == kShadowFitQuantize);
    assert(shadow_fit_from_name("1") == kShadowFitQuantize);
    assert(shadow_fit_from_name("off") == kShadowFitOff);
    assert(shadow_fit_from_name("0") == kShadowFitOff);
    assert(shadow_fit_from_name("hold") == -1);
    assert(shadow_fit_from_name("wide") == -1);
    assert(shadow_fit_from_name("") == -1);
    assert(shadow_fit_from_name(nullptr) == -1);
    assert(!std::strcmp(shadow_fit_name(kShadowFitOff), "off"));
    assert(!std::strcmp(shadow_fit_name(kShadowFitQuantize), "quantize"));
    assert(!std::strcmp(shadow_fit_name(kShadowFitTight), "tight"));

    std::puts("shadow_fit: ok");
    return 0;
}
