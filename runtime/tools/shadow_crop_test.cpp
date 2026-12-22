// Tests for gfx/shadow_crop.h: the always-on tight shadow crop side and its windowed hold.
#include "gfx/shadow_crop.h"

#include <cassert>
#include <cmath>
#include <cstdio>

namespace {
using namespace render;

constexpr float kSteps = 16.0f;
constexpr float kStep = 1.0442738f;  // 2^(1/16)

bool close(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps * std::fmax(1e-6f, std::fmax(std::fabs(a), std::fabs(b)));
}
bool on_ladder(float v) { return close(shadow_crop_ladder(v, kSteps), v, 1e-5f); }
}  // namespace

int main() {
    // ---- the ladder
    {
        assert(close(shadow_crop_ladder(1024.0f, kSteps), 1024.0f));
        assert(close(shadow_crop_ladder(2048.0f, kSteps), 2048.0f));
        assert(on_ladder(shadow_crop_ladder(3499.0f, kSteps)));
        assert(shadow_crop_ladder(3499.0f, kSteps) >= 3499.0f);
        float last = 0.0f;
        for (int i = 0; i < 4000; i++) {
            const float v = 100.0f + 0.9f * float(i);
            const float l = shadow_crop_ladder(v, kSteps);
            assert(l >= v);
            assert(l <= v * kStep + 1e-3f);
            assert(l >= last);
            assert(on_ladder(l));
            last = l;
        }
        assert(std::isnan(shadow_crop_ladder(std::nanf(""), kSteps)));
        assert(shadow_crop_ladder(0.0f, kSteps) == 0.0f);
        assert(shadow_crop_ladder(-3.0f, kSteps) == -3.0f);
    }

    // ---- first frame: on the ladder, never below the need
    {
        ShadowCropState s;
        const float a = shadow_crop_apply(s, 1000.0f, 100);
        assert(a >= 1000.0f && on_ladder(a));
        for (int i = 1; i < 40; i++) assert(shadow_crop_apply(s, 1000.0f, 100 + i) == a);
    }

    // ---- a wobbling band inside one ladder step stops resizing after at most one step up
    {
        ShadowCropState s;
        const float base = 3000.0f;
        float held = shadow_crop_apply(s, base, 100);
        int changes = 0;
        for (int i = 0; i < 200; i++) {
            const float need = base * (1.0f + 0.01f * std::sin(float(i)));
            const float out = shadow_crop_apply(s, need, 100 + i);
            assert(out >= need);
            if (out != held) {
                changes++;
                held = out;
            }
        }
        assert(changes <= 1);
        assert(on_ladder(held));
    }

    // ---- growth is immediate when need exceeds the held side
    {
        ShadowCropState s;
        const float held = shadow_crop_apply(s, 1000.0f, 100);
        assert(shadow_crop_apply(s, 1010.0f, 101) == held);
        const float grown = shadow_crop_apply(s, 1200.0f, 102);
        assert(grown > 1200.0f && grown > held && on_ladder(grown));
        assert(shadow_crop_apply(s, 1200.0f, 103) == grown);
    }

    // ---- the peak decays; shrink only after the window and past the 12-step deadband
    {
        ShadowCropState s;
        ShadowCropParams p;
        p.windowSteps = 45;
        const float held = shadow_crop_apply(s, 2000.0f, 100, p);
        assert(shadow_crop_apply(s, 800.0f, 110, p) == held);
        assert(shadow_crop_apply(s, 800.0f, 140, p) == held);
        assert(shadow_crop_apply(s, 1800.0f, 150, p) == held);
        const float shrunk = shadow_crop_apply(s, 800.0f, 200, p);
        assert(shrunk < held && shrunk >= 800.0f && on_ladder(shrunk));
    }

    // ---- never below the need over a random walk of a moving band
    {
        ShadowCropState s;
        ShadowCropParams p;
        uint32_t rng = 12345;
        float need = 1500.0f;
        for (uint64_t step = 1; step < 400; step++) {
            rng = rng * 1664525u + 1013904223u;
            need *= 1.0f + 0.02f * (float(int(rng >> 24) - 128) / 128.0f);
            if (need < 300.0f) need = 300.0f;
            if (need > 4000.0f) need = 4000.0f;
            const float out = shadow_crop_apply(s, need, step, p);
            assert(out >= need);
            assert(on_ladder(out));
        }
    }

    // ---- a big change is taken at once
    {
        ShadowCropState s;
        const float small = shadow_crop_apply(s, 1000.0f, 100);
        const float big = shadow_crop_apply(s, 3000.0f, 101);
        assert(big >= 3000.0f && big > small);
    }

    // ---- windowSteps 0: quantise each need with no window peak
    {
        ShadowCropState s;
        ShadowCropParams p;
        p.windowSteps = 0;
        for (int i = 0; i < 50; i++) {
            const float need = 2000.0f + 75.0f * float(i);
            assert(shadow_crop_apply(s, need, 100 + i, p) == shadow_crop_ladder(need, kSteps));
        }
    }

    // ---- a step going backwards (loaded state) starts a new window
    {
        ShadowCropState s;
        const float held = shadow_crop_apply(s, 1000.0f, 100);
        const float after = shadow_crop_apply(s, 3000.0f, 5);
        assert(after >= 3000.0f && after > held);
    }

    // ---- degenerate inputs are returned unchanged
    {
        ShadowCropState s;
        assert(std::isnan(shadow_crop_apply(s, std::nanf(""), 1)));
        assert(shadow_crop_apply(s, 0.0f, 2) == 0.0f);
        assert(shadow_crop_apply(s, -10.0f, 3) == -10.0f);
    }

    // ---- the tight side: the projected footprint, not the 3D diagonal
    {
        float corners[8][3];
        for (int i = 0; i < 8; i++) {
            const bool far = i >= 4;
            corners[i][0] = (i == 1 || i == 2 || i == 5 || i == 6) ? (far ? 3.0f : 0.5f) : (far ? -3.0f : -0.5f);
            corners[i][1] = (i == 2 || i == 3 || i == 6 || i == 7) ? (far ? 1.5f : 0.5f) : (far ? -1.5f : -0.5f);
            corners[i][2] = far ? 8.0f : 2.0f;
        }
        float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const float side = shadow_crop_tight_side(corners, unit, identity, 1.0f);
        assert(close(side, 6.0f));
        const float margin = shadow_crop_tight_side(corners, unit, identity, 1.06f);
        assert(close(margin, 6.36f));
        float moved[12] = {1, 0, 0, 100, 0, 1, 0, -50, 0, 0, 1, 7};
        assert(close(shadow_crop_tight_side(corners, moved, identity, 1.0f), side));
        float scaled[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        assert(close(shadow_crop_tight_side(corners, unit, scaled, 1.0f), 12.0f));
        float turned[16] = {0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        assert(close(shadow_crop_tight_side(corners, unit, turned, 1.0f), 6.0f));
        float diagonal = 0.0f;
        for (int a = 0; a < 8; a++)
            for (int b = a + 1; b < 8; b++) {
                const float dx = corners[a][0] - corners[b][0], dy = corners[a][1] - corners[b][1],
                            dz = corners[a][2] - corners[b][2];
                diagonal = std::max(diagonal, std::sqrt(dx * dx + dy * dy + dz * dz));
            }
        assert(diagonal > side);
        corners[3][0] = std::nanf("");
        assert(shadow_crop_tight_side(corners, unit, identity, 1.06f) == 0.0f);
        corners[3][0] = 0.0f;
        assert(shadow_crop_tight_side(corners, unit, identity, 0.0f) == 0.0f);
        float no_depth[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
        assert(shadow_crop_tight_side(corners, unit, no_depth, 1.06f) == 0.0f);
    }

    // ---- the tight footprint swings ~25% while yawing; the 12-step deadband holds it
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float held = shadow_crop_apply(s, 10265.0f, 1000, p);
        assert(held >= 10265.0f && on_ladder(held));
        int changes = 0;
        for (uint64_t step = 1001; step < 1001 + 45 * 8; step++) {
            const float phase = 6.2831853f * float((step - 1000) % 60) / 60.0f;
            const float need = 7804.0f + 0.5f * (10265.0f - 7804.0f) * (1.0f + std::sin(phase));
            const float out = shadow_crop_apply(s, need, step, p);
            assert(out >= need);
            if (out != held) changes++;
        }
        assert(changes == 0);
        for (uint64_t step = 1001 + 45 * 8; step < 1001 + 45 * 12; step++) {
            const float still = shadow_crop_apply(s, 7500.0f, step, p);
            assert(still == held);
        }
        float shrunk = held;
        const uint64_t step = 1001 + 45 * 12;
        for (int i = 0; i < 2 * 45; i++) shrunk = shadow_crop_apply(s, 5500.0f, step + uint64_t(i), p);
        assert(shrunk < held && shrunk >= 5500.0f && on_ladder(shrunk));
    }

    std::puts("shadow_crop: ok");
    return 0;
}
