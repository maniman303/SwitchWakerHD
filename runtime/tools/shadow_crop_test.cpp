// Tests for gfx/shadow_crop.h: full-slice crop bounds, the rotation-invariant side and the
// windowed ladder/headroom hold.
#include "gfx/shadow_crop.h"
#include "gfx/shadow_bias.h"
#include "gfx/shadow_ablate.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
using namespace render;

constexpr float kSteps = 8.0f;
constexpr float kStep = 1.0905077f;  // 2^(1/8)

bool close(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps * std::fmax(1e-6f, std::fmax(std::fabs(a), std::fabs(b)));
}
bool on_ladder(float v) { return close(shadow_crop_ladder(v, kSteps), v, 1e-5f); }

void make_corners(float corners[8][3]) {
    for (int i = 0; i < 8; i++) {
        const bool far = i >= 4;
        corners[i][0] = (i == 1 || i == 2 || i == 5 || i == 6) ? (far ? 3.0f : 0.5f) : (far ? -3.0f : -0.5f);
        corners[i][1] = (i == 2 || i == 3 || i == 6 || i == 7) ? (far ? 1.5f : 0.5f) : (far ? -1.5f : -0.5f);
        corners[i][2] = far ? 8.0f : 2.0f;
    }
}

void rotate_y(float corners[8][3], float angle) {
    const float c = std::cos(angle), s = std::sin(angle);
    for (int i = 0; i < 8; i++) {
        const float x = corners[i][0], z = corners[i][2];
        corners[i][0] = c * x + s * z;
        corners[i][2] = -s * x + c * z;
    }
}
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

    // ---- first frame: on the ladder without headroom, never below the need
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float a = shadow_crop_apply(s, 1000.0f, 100, p);
        assert(a >= 1000.0f && a <= 1000.0f * kStep + 1e-3f);
        assert(on_ladder(a));
        for (int i = 1; i < 40; i++) assert(shadow_crop_apply(s, 1000.0f, 100 + i, p) == a);
    }

    // ---- a wobbling band inside one ladder step stops resizing after at most one step up
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float base = 3000.0f;
        float held = shadow_crop_apply(s, base, 100, p);
        int changes = 0;
        for (int i = 0; i < 200; i++) {
            const float need = base * (1.0f + 0.01f * std::sin(float(i)));
            const float out = shadow_crop_apply(s, need, 100 + i, p);
            assert(out >= need);
            if (out != held) {
                changes++;
                held = out;
            }
        }
        assert(changes <= 1);
        assert(on_ladder(held));
    }

    // ---- growth headroom absorbs a boom change; exceeding the held side grows at once
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float held = shadow_crop_apply(s, 1000.0f, 100, p);
        assert(held >= 1000.0f && held <= 1000.0f * kStep + 1e-3f);
        assert(shadow_crop_apply(s, 1010.0f, 101, p) == held);
        assert(shadow_crop_apply(s, held - 1.0f, 102, p) == held);
        const float need = held + 10.0f;
        const float grown = shadow_crop_apply(s, need, 103, p);
        assert(grown > held && grown >= need * p.headroom && on_ladder(grown));
        assert(shadow_crop_apply(s, need, 104, p) == grown);
    }

    // ---- after a growth with headroom, a steady band holds the headroom side (no churn)
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float held0 = shadow_crop_apply(s, 1000.0f, 100, p);
        const float need = 1200.0f;
        const float grown = shadow_crop_apply(s, need, 101, p);
        assert(grown > held0 && grown >= need * p.headroom);
        for (uint64_t step = 102; step < 102 + 2 * p.windowSteps; step++)
            assert(shadow_crop_apply(s, need, step, p) == grown);
        // a drop past the deadband shrinks after a consecutive-low window, onto the headroom ladder
        float shrunk = grown;
        const uint64_t low_start = 102 + 2 * p.windowSteps;
        for (uint64_t step = low_start; step < low_start + 2 * p.windowSteps; step++)
            shrunk = shadow_crop_apply(s, 500.0f, step, p);
        assert(shrunk < grown && shrunk >= 500.0f && shrunk == shadow_crop_ladder(500.0f * p.headroom, kSteps));
        // a small rebound within the shrink headroom does not immediately grow it back
        assert(shadow_crop_apply(s, 520.0f, low_start + 2 * p.windowSteps, p) == shrunk);
    }

    // ---- a non-consecutive low sample does not shrink even when it crosses a window boundary
    {
        ShadowCropState s;
        ShadowCropParams p;
        p.windowSteps = 45;
        const float held = shadow_crop_apply(s, 2000.0f, 100, p);
        for (uint64_t step = 101; step < 300; step++) {
            const float need = (step % 40 == 0) ? 800.0f : 2000.0f;  // periodic dip, never 45 low steps
            assert(shadow_crop_apply(s, need, step, p) == held);
        }
        // a genuine consecutive drop past the window shrinks onto the headroom ladder
        const float shrunk = [&] {
            float out = held;
            for (uint64_t step = 300; step <= 300 + p.windowSteps; step++)
                out = shadow_crop_apply(s, 800.0f, step, p);
            return out;
        }();
        assert(shrunk < held && shrunk >= 800.0f && on_ladder(shrunk));
        assert(shrunk == shadow_crop_ladder(800.0f * p.headroom, kSteps));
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
        ShadowCropParams p;
        const float small = shadow_crop_apply(s, 1000.0f, 100, p);
        const float big = shadow_crop_apply(s, 3000.0f, 101, p);
        assert(big >= 3000.0f && big > small);
    }

    // ---- windowSteps 0: quantise each need with no window, hold or headroom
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
        ShadowCropParams p;
        const float held = shadow_crop_apply(s, 1000.0f, 100, p);
        const float after = shadow_crop_apply(s, 3000.0f, 5, p);
        assert(after >= 3000.0f && after > held);
    }

    // ---- degenerate inputs are returned unchanged
    {
        ShadowCropState s;
        ShadowCropParams p;
        assert(std::isnan(shadow_crop_apply(s, std::nanf(""), 1, p)));
        assert(shadow_crop_apply(s, 0.0f, 2, p) == 0.0f);
        assert(shadow_crop_apply(s, -10.0f, 3, p) == -10.0f);
    }

    // ---- slice bounds: projected min/max, centre, extents and depth
    {
        float corners[8][3];
        make_corners(corners);
        float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        ShadowCropBounds b;
        assert(shadow_crop_slice_bounds(corners, unit, identity, b));
        assert(b.valid);
        assert(close(b.min_x, -3.0f) && close(b.max_x, 3.0f));
        assert(close(b.min_y, -1.5f) && close(b.max_y, 1.5f));
        assert(close(b.min_z, 2.0f) && close(b.max_z, 8.0f));
        assert(close(b.center_x, 0.0f) && close(b.center_y, 0.0f));
        assert(close(b.extent_x, 6.0f) && close(b.extent_y, 3.0f) && close(b.depth, 6.0f));
        assert(close(b.diameter, shadow_crop_diameter(corners)));

        float moved[12] = {1, 0, 0, 100, 0, 1, 0, -50, 0, 0, 1, 7};
        ShadowCropBounds bm;
        assert(shadow_crop_slice_bounds(corners, moved, identity, bm));
        assert(close(bm.center_x, 100.0f) && close(bm.center_y, -50.0f));
        assert(close(bm.min_z, 9.0f) && close(bm.max_z, 15.0f));
        assert(close(bm.extent_x, b.extent_x) && close(bm.depth, b.depth));

        float scaled[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1};
        ShadowCropBounds bs;
        assert(shadow_crop_slice_bounds(corners, unit, scaled, bs));
        assert(close(bs.extent_x, 12.0f) && close(bs.extent_y, 6.0f) && close(bs.depth, 12.0f));
        assert(close(bs.diameter, 2.0f * b.diameter));

        // projected diameter is invariant under camera/light rotation for a fixed slice
        for (float angle : {0.4f, 1.2f, 2.2f}) {
            float rotated[8][3];
            std::memcpy(rotated, corners, sizeof rotated);
            rotate_y(rotated, angle);
            ShadowCropBounds br;
            assert(shadow_crop_slice_bounds(rotated, unit, identity, br));
            assert(close(br.diameter, b.diameter, 1e-3f));
            assert(br.diameter >= br.depth - 1e-3f);
        }
    }

    // ---- the tight side: the current light-axis footprint, not the 3D diagonal
    {
        float corners[8][3];
        make_corners(corners);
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
        float diagonal = shadow_crop_diameter(corners);
        assert(diagonal > side);
        corners[3][0] = std::nanf("");
        assert(shadow_crop_tight_side(corners, unit, identity, 1.06f) == 0.0f);
        corners[3][0] = 0.0f;
        assert(shadow_crop_tight_side(corners, unit, identity, 0.0f) == 0.0f);
        float no_depth[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0};
        assert(shadow_crop_tight_side(corners, unit, no_depth, 1.06f) == 0.0f);
    }

    // ---- stable side: rotation-invariant 3D diameter under yaw/pitch/roll, and >= the footprint
    {
        float corners[8][3];
        make_corners(corners);
        float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        const float stable = shadow_crop_stable_side(corners, unit, identity, 1.0f);
        assert(close(stable, shadow_crop_diameter(corners), 1e-4f));
        assert(stable >= shadow_crop_tight_side(corners, unit, identity, 1.0f));
        assert(close(shadow_crop_stable_side(corners, unit, identity, 1.06f), stable * 1.06f));

        float moved[12] = {1, 0, 0, 100, 0, 1, 0, -50, 0, 0, 1, 7};
        assert(close(shadow_crop_stable_side(corners, moved, identity, 1.0f), stable));

        for (float angle : {0.3f, 1.5707963f, 2.1f, 4.2f}) {
            float rotated[8][3];
            std::memcpy(rotated, corners, sizeof rotated);
            rotate_y(rotated, angle);
            assert(close(shadow_crop_stable_side(rotated, unit, identity, 1.0f), stable, 1e-3f));
            assert(shadow_crop_stable_side(rotated, unit, identity, 1.0f) >=
                   shadow_crop_tight_side(rotated, unit, identity, 1.0f) - 1e-3f);
        }
        // pitch about the x axis: still the same diameter
        {
            const float c = std::cos(0.7f), s = std::sin(0.7f);
            float pitched[8][3];
            std::memcpy(pitched, corners, sizeof pitched);
            for (int i = 0; i < 8; i++) {
                const float y = pitched[i][1], z = pitched[i][2];
                pitched[i][1] = c * y - s * z;
                pitched[i][2] = s * y + c * z;
            }
            assert(close(shadow_crop_stable_side(pitched, unit, identity, 1.0f), stable, 1e-3f));
        }

        // non-orthographic projection uses the same rotation-invariant 3D diameter
        float perspective[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0};
        assert(close(shadow_crop_stable_side(corners, unit, perspective, 1.0f),
                     shadow_crop_diameter(corners)));

        corners[3][0] = std::nanf("");
        assert(shadow_crop_stable_side(corners, unit, identity, 1.06f) == 0.0f);
        corners[3][0] = 0.0f;
        assert(shadow_crop_stable_side(corners, unit, identity, 0.0f) == 0.0f);
    }

    // ---- cropped projection patch: full-slice centre/side/depth and host-texel grid anchor
    {
        float corners[8][3];
        make_corners(corners);
        float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        ShadowCropBounds b;
        assert(shadow_crop_slice_bounds(corners, unit, identity, b));
        assert(close(b.near_center_x, 0.0f) && close(b.near_center_y, 0.0f));
        ShadowCropState st;
        shadow_crop_update_anchor(st, b, 8.0f, 1024.0f, 1024.0f);
        float cx, cy;
        shadow_crop_snap_center(st, b, 8.0f, 1024.0f, 1024.0f, cx, cy);
        assert(close(cx, b.center_x) && close(cy, b.center_y));
        float cp[16];
        assert(shadow_crop_patch_projection(b, identity, 8.0f, cx, cy, cp));
        assert(close(cp[0], 0.25f) && close(cp[5], 0.25f) && close(cp[10], 2.0f / 6.0f));
        assert(close(cp[3], 0.0f) && close(cp[7], 0.0f) && close(cp[11], -(8.0f + 2.0f) / 6.0f));
        assert(close(cp[15], 1.0f));

        // moved slice: centre 100,-50; translation is -2*centre/side
        float moved[12] = {1, 0, 0, 100, 0, 1, 0, -50, 0, 0, 1, 7};
        ShadowCropBounds bm;
        assert(shadow_crop_slice_bounds(corners, moved, identity, bm));
        assert(shadow_crop_patch_projection(bm, identity, 8.0f, bm.center_x, bm.center_y, cp));
        assert(close(cp[3], -2.0f * 100.0f / 8.0f) && close(cp[7], -2.0f * -50.0f / 8.0f));
        assert(close(cp[11], -(15.0f + 9.0f) / 6.0f));

        // composes with a scaled light projection (correction * projection)
        float scaled[16] = {2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 1};
        ShadowCropBounds bs;
        assert(shadow_crop_slice_bounds(corners, unit, scaled, bs));
        assert(shadow_crop_patch_projection(bs, scaled, 12.0f, bs.center_x, bs.center_y, cp));
        assert(close(cp[0], 2.0f / 12.0f * 2.0f) && close(cp[5], 2.0f / 12.0f * 2.0f));
        assert(close(cp[10], 2.0f / 12.0f * 2.0f));

        assert(!shadow_crop_patch_projection(b, identity, 0.0f, 0.0f, 0.0f, cp));
        float bad[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        bad[4] = std::nanf("");
        assert(!shadow_crop_patch_projection(b, bad, 8.0f, 0.0f, 0.0f, cp));

        // held depth span: centred on the slice, never smaller than the slice's own depth
        assert(shadow_crop_patch_projection(b, identity, 8.0f, cx, cy, cp, 12.0f));
        assert(close(cp[10], 2.0f / 12.0f));
        assert(close(cp[11], -(8.0f + 2.0f) / 12.0f));
        assert(shadow_crop_patch_projection(b, identity, 8.0f, cx, cy, cp, 3.0f));
        assert(close(cp[10], 2.0f / 6.0f));  // never below the slice depth (6)
    }

    // ---- depth span hold: same ladder/deadband, with its own headroom and consecutive-low window
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float a = shadow_crop_apply_depth(s, 800.0f, 100, p);
        assert(a >= 800.0f && a <= 800.0f * kStep + 1e-3f && on_ladder(a));
        for (int i = 1; i < 40; i++) assert(shadow_crop_apply_depth(s, 800.0f, 100 + i, p) == a);
        assert(shadow_crop_apply_depth(s, 810.0f, 141, p) == a);
        const float grown = shadow_crop_apply_depth(s, a + 10.0f, 142, p);
        assert(grown > a && grown >= (a + 10.0f) * p.depthHeadroom && on_ladder(grown));
        float shrunk = grown;
        for (uint64_t step = 143; step < 143 + 2 * p.depthWindowSteps; step++)
            shrunk = shadow_crop_apply_depth(s, 400.0f, step, p);
        assert(shrunk < grown && shrunk >= 400.0f &&
               shrunk == shadow_crop_ladder(400.0f * p.depthHeadroom, kSteps));
    }

    // ---- observed camera-yaw oscillation (4216..6152 at a fixed band): one shrink, no regrow
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float first = shadow_crop_apply_depth(s, 4216.5f, 999, p);
        const float held = shadow_crop_apply_depth(s, 6000.0f, 1000, p);
        assert(held > first && held >= 6000.0f * p.depthHeadroom * 0.999f);
        // a rejectable 4216 low for the whole window shrinks once onto the depth headroom ladder
        float shrunk = held;
        const uint64_t low_start = 1001;
        for (uint64_t step = low_start; step <= low_start + p.depthWindowSteps; step++)
            shrunk = shadow_crop_apply_depth(s, 4216.5f, step, p);
        assert(shrunk < held && shrunk == shadow_crop_ladder(4216.5f * p.depthHeadroom, kSteps));
        // the real log's rebound (4483, 6152) stays under that shrink target: no second resize
        assert(shadow_crop_apply_depth(s, 4483.2f, low_start + p.depthWindowSteps + 1, p) == shrunk);
        assert(shadow_crop_apply_depth(s, 6152.4f, low_start + p.depthWindowSteps + 2, p) == shrunk);
        // and it stays held across repeated low windows inside the same yaw range
        for (uint64_t step = low_start + 2; step < low_start + 2 + 4 * p.depthWindowSteps; step++) {
            const float need = (step / 20 % 2) ? 4216.5f : 6152.4f;
            assert(shadow_crop_apply_depth(s, need, step, p) == shrunk);
        }
    }

    // ---- near (mode 1) ortho translation snap: world-fixed texel lattice and edge margin
    {
        const float N = 1024.0f, step = 2.0f / N;
        float cp[16] = {0.002f, 0, 0, -369.72f, 0, 0.0035f, 0, -1131.31f, 0, 0, -0.0024f, -19.9f, 0, 0, 0, 1};
        const float orig_cx = -cp[3] / cp[0], orig_cy = -cp[7] / cp[5];
        assert(shadow_crop_snap_ortho_translation(cp, N, N));
        assert(close(cp[0], 0.002f / (1.0f + 2.0f / N)));
        assert(close(cp[5], 0.0035f / (1.0f + 2.0f / N)));
        assert(close(cp[3] / step, std::round(cp[3] / step), 1e-3f));
        assert(close(cp[7] / step, std::round(cp[7] / step), 1e-3f));
        // expanded rectangle still covers the original fitted rectangle after the snap
        const float new_cx = -cp[3] / cp[0], new_cy = -cp[7] / cp[5];
        const float half_w = 1.0f / std::fabs(cp[0]), half_h = 1.0f / std::fabs(cp[5]);
        assert(std::fabs(new_cx - orig_cx) + 1.0f / 0.002f <= half_w + 1e-3f);
        assert(std::fabs(new_cy - orig_cy) + 1.0f / 0.0035f <= half_h + 1e-3f);
        // moving the fit centre by a fraction of a texel keeps the same lattice phase
        float moved[16];
        std::memcpy(moved, cp, sizeof cp);
        moved[3] -= 0.0005f;
        assert(shadow_crop_snap_ortho_translation(moved, N, N));
        assert(close(moved[3] / step, std::round(moved[3] / step), 1e-3f));
        // non-diagonal / degenerate matrices fail closed
        float rot[16];
        std::memcpy(rot, cp, sizeof cp);
        rot[1] = 0.001f;
        const float rot3 = rot[3];
        assert(!shadow_crop_snap_ortho_translation(rot, N, N) && rot[3] == rot3);
        float bad[16];
        std::memcpy(bad, cp, sizeof cp);
        bad[0] = 0.0f;
        assert(!shadow_crop_snap_ortho_translation(bad, N, N));
    }

    // ---- texel-grid anchor: fixed while side is constant, boundary preserved on a resize
    {
        float corners[8][3];
        make_corners(corners);
        float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        ShadowCropBounds b;
        assert(shadow_crop_slice_bounds(corners, unit, identity, b));
        ShadowCropState st;
        const float side1 = 8.0f, snap = 1024.0f;
        shadow_crop_update_anchor(st, b, side1, snap, snap);
        assert(st.anchor_valid && close(st.anchor_x, b.near_center_x));
        // move the centre by 3.3 texels: snapped back to the same grid (anchor + 3 spacings)
        ShadowCropBounds moved = b;
        const float sp1 = side1 / snap;
        moved.center_x = b.center_x + 3.3f * sp1;
        float cx, cy;
        shadow_crop_snap_center(st, moved, side1, snap, snap, cx, cy);
        assert(close(cx - b.center_x, 3.0f * sp1, 1e-4f));
        // same side again: anchor unchanged
        const float ax = st.anchor_x, ay = st.anchor_y;
        shadow_crop_update_anchor(st, b, side1, snap, snap);
        assert(st.anchor_x == ax && st.anchor_y == ay);

        // side change: the old grid boundary nearest the new near centre is preserved
        ShadowCropBounds next = b;
        next.near_center_x = st.anchor_x + 1.2f * sp1;  // nearest old boundary is anchor + 1*sp1
        const float side2 = 10.0f;
        shadow_crop_update_anchor(st, next, side2, snap, snap);
        assert(close(st.anchor_x, ax + 1.0f * sp1, 1e-4f));
        assert(close(st.anchor_y, ay, 1e-4f));
        const float sp2 = side2 / snap;
        shadow_crop_snap_center(st, next, side2, snap, snap, cx, cy);
        const float steps = (cx - st.anchor_x) / sp2;
        assert(close(steps, std::round(steps), 1e-3f));
    }

    // ---- near mode-1 fitted x/y extent hold and rectangular xy patch
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float hx0 = shadow_crop_apply_x(s, 1000.0f, 100, p);
        const float hy0 = shadow_crop_apply_y(s, 400.0f, 100, p);
        assert(hx0 >= 1000.0f && hy0 >= 400.0f && on_ladder(hx0) && on_ladder(hy0));
        assert(shadow_crop_apply_x(s, 1010.0f, 101, p) == hx0);
        assert(shadow_crop_apply_y(s, 405.0f, 101, p) == hy0);
        const float hx1 = shadow_crop_apply_x(s, hx0 + 10.0f, 102, p);
        assert(hx1 > hx0 && hx1 >= (hx0 + 10.0f) * p.nearHeadroom && hx1 < (hx0 + 10.0f) * p.headroom &&
               on_ladder(hx1));
        assert(shadow_crop_apply_y(s, hy0 + 10.0f, 102, p) > hy0);

        float corners[8][3];
        make_corners(corners);
        float unit[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        ShadowCropBounds b;
        assert(shadow_crop_slice_bounds(corners, unit, identity, b));
        float cp[16] = {0.01f, 0, 0, 5.0f, 0, 0.02f, 0, -7.0f, 0, 0, -0.003f, -9.0f, 0, 0, 0, 1};
        const float keep10 = cp[10], keep11 = cp[11];
        assert(shadow_crop_patch_projection_xy(b, identity, 8.0f, 4.0f, 1.0f, -2.0f, cp));
        assert(close(cp[0], 0.25f) && close(cp[5], 0.5f));
        assert(close(cp[3], -0.25f) && close(cp[7], 1.0f));
        assert(cp[10] == keep10 && cp[11] == keep11);
        assert(!shadow_crop_patch_projection_xy(b, identity, 0.0f, 4.0f, 0.0f, 0.0f, cp));
        assert(!shadow_crop_patch_projection_xy(b, identity, 8.0f, std::nanf(""), 0.0f, 0.0f, cp));
    }

    // ---- a stable band holds the side; a real drop settles to the headroom ladder
    {
        ShadowCropState s;
        ShadowCropParams p;
        const float held = shadow_crop_apply(s, 10265.0f, 1000, p);
        assert(held >= 10265.0f && held <= 10265.0f * kStep + 1e-3f && on_ladder(held));
        int changes = 0;
        for (uint64_t step = 1001; step < 1001 + 45 * 8; step++) {
            const float out = shadow_crop_apply(s, 10265.0f, step, p);
            assert(out >= 10265.0f);
            if (out != held) changes++;
        }
        assert(changes == 0);
        float shrunk = held;
        const uint64_t step = 1001 + 45 * 8;
        for (int i = 0; i < 2 * 45; i++) shrunk = shadow_crop_apply(s, 5500.0f, step + uint64_t(i), p);
        assert(shrunk < held && shrunk >= 5500.0f && on_ladder(shrunk));
        assert(shrunk == shadow_crop_ladder(5500.0f * p.headroom, kSteps));
    }

    // ---- per-layer shadow map scales (near-only 2x + dev middle-2x ablation)
    {
        using render::shadow_ablation::active_bits;
        using render::shadow_ablation::kAll;
        using render::shadow_ablation::kContinuityBits;
        using render::shadow_ablation::kMiddle2x;
        using render::shadow_ablation::kStabilityBits;
        using render::shadow_ablation::layer_scales;
        assert(active_bits(false, false, kAll) == 0);
        assert(active_bits(true, false, kAll) == kStabilityBits);
        assert(active_bits(false, true, kAll) == kContinuityBits);
        assert(active_bits(true, true, kAll) == kAll);
        const auto s = layer_scales(1.0f, true, 0);
        assert(s.nearPixels == 2048 && s.middlePixels == 1024 && s.farPixels == 1024 && s.allocPixels == 2048);
        const auto m = layer_scales(1.0f, true, kMiddle2x);
        assert(m.nearPixels == 2048 && m.middlePixels == 2048 && m.farPixels == 1024 && m.allocPixels == 2048);
        const auto fast = layer_scales(0.5f, true, 0);
        assert(fast.nearPixels == 1024 && fast.middlePixels == 512 && fast.farPixels == 512 && fast.allocPixels == 1024);
        const auto fastm = layer_scales(0.5f, true, kMiddle2x);
        assert(fastm.nearPixels == 1024 && fastm.middlePixels == 1024 && fastm.farPixels == 512 && fastm.allocPixels == 1024);
        const auto high = layer_scales(2.0f, true, kMiddle2x);
        assert(high.nearPixels == 2048 && high.middlePixels == 2048 && high.farPixels == 2048 && high.allocPixels == 2048);
        const auto unst = layer_scales(1.0f, false, 0);
        assert(unst.nearPixels == 1024 && unst.middlePixels == 1024 && unst.farPixels == 1024 && unst.allocPixels == 1024);
        // shared Dev option off: the middle-2x bit is inactive too
        const auto unstm = layer_scales(1.0f, false, kMiddle2x);
        assert(unstm.nearPixels == 1024 && unstm.middlePixels == 1024 && unstm.farPixels == 1024 && unstm.allocPixels == 1024);
    }

    // ---- fixed world-space constant bias units reference
    {
        using namespace render;
        assert(close(shadow_bias_fixed_units(790.0f), 1.0f, 1e-4f));
        assert(close(shadow_bias_fixed_units(2435.5f), 790.0f / 2435.5f, 1e-4f));
        assert(close(shadow_bias_fixed_units(395.0f), 2.0f, 1e-4f));
        assert(shadow_bias_fixed_units(0.0f) == 1.0f);
    }

    std::puts("shadow_crop: ok");
    return 0;
}
