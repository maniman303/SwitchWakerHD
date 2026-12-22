#pragma once
// Stable crop geometry and side hold for the game's mode-2 shadow cascades (middle and actor).
//
// The game's mode-2 projection crops to a square of side mWorkspace.mDiameter, the largest
// corner-to-corner distance of the camera frustum slice (its 3D diagonal), centred on the
// projected bounds of the *clipped* workspace (scene caster bounds). The port keeps the game's
// origin quantization (geometry::quantizeDown with the host map dimensions in hook_027C8270),
// but computes the crop geometry from the unclipped frustum slice (mWorkspace.mCorners) so
// scene caster bounds cannot move the crop centre/depth or cut the slice edge.
//
// The side is the 3D diameter of the frustum slice (its largest corner-to-corner distance),
// times a small coverage margin. That is invariant under all camera rotations (yaw, pitch and
// roll) for a fixed slice shape: camera orientation no longer changes the side. A coarse
// geometric ladder with growth headroom and a two-sided deadband keeps band changes from
// re-rasterising the map every step; the held side is never smaller than this frame's need.
// The light-space depth span is held the same way, centred on the current slice, so D16
// quantisation and the normalized caster bias do not breathe with camera orientation/band.
//
// This is an internal Default fix, not a player option. The game's mDiameter is restored after
// each configureProjection call.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace render {

struct ShadowCropBounds {
    bool valid = false;
    float min_x = 0.0f, max_x = 0.0f, min_y = 0.0f, max_y = 0.0f, min_z = 0.0f, max_z = 0.0f;
    float center_x = 0.0f, center_y = 0.0f;
    float near_center_x = 0.0f, near_center_y = 0.0f;  // near plane of the slice (closest receivers)
    float extent_x = 0.0f, extent_y = 0.0f, depth = 0.0f;
};

struct ShadowCropParams {
    float stepsPerOctave = 8.0f;  // ladder: 8 steps a doubling (9.1% a step)
    float shrinkSteps = 6.0f;     // shrink only >~41% below the held side (factor 0.594)
    float headroom = 1.25f;       // growth target ladder(peak * headroom): absorbs a boom change
    uint64_t windowSteps = 45;    // 1.5 s at 30 Hz; 0 = instantaneous peak
};

struct ShadowCropState {
    float held = 0.0f;        // side last written to mDiameter (0 = not set yet)
    float peak = 0.0f;        // largest need in the current window
    uint64_t window = ~0ull;  // logic step the window started at
    // Held light-space depth span (mode-2 projection z row); same ladder/headroom/deadband.
    float held_depth = 0.0f;
    float peak_depth = 0.0f;
    uint64_t window_depth = ~0ull;
    // Texel-grid anchor (projected clip space, world-fixed while the side is constant): a grid
    // boundary near the slice's near plane; on a side change the old boundary nearest the new
    // near-plane centre is kept so a resize does not jump the grid at the near/middle seam.
    bool anchor_valid = false;
    float anchor_x = 0.0f, anchor_y = 0.0f;
    float anchor_side = 0.0f;
};

inline bool shadow_crop_valid(float value) { return std::isfinite(value) && value > 0.0f; }

// Projects the 8 world-space frustum-slice corners through the light's 3x4 affine (row major,
// applied to (x,y,z,1)) and 4x4 projection (row major, homogeneous divide). Returns false for
// degenerate/non-finite input.
inline bool shadow_crop_slice_bounds(const float corners[8][3], const float transform[12],
                                     const float projection[16], ShadowCropBounds& out) {
    out = ShadowCropBounds{};
    if (!corners || !transform || !projection) return false;
    float min_x = INFINITY, max_x = -INFINITY, min_y = INFINITY, max_y = -INFINITY;
    float min_z = INFINITY, max_z = -INFINITY;
    float near_x = 0.0f, near_y = 0.0f;
    for (int i = 0; i < 8; i++) {
        const float x = corners[i][0], y = corners[i][1], z = corners[i][2];
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
        const float lx = transform[0] * x + transform[1] * y + transform[2] * z + transform[3];
        const float ly = transform[4] * x + transform[5] * y + transform[6] * z + transform[7];
        const float lz = transform[8] * x + transform[9] * y + transform[10] * z + transform[11];
        const float cx = projection[0] * lx + projection[1] * ly + projection[2] * lz + projection[3];
        const float cy = projection[4] * lx + projection[5] * ly + projection[6] * lz + projection[7];
        const float cz = projection[8] * lx + projection[9] * ly + projection[10] * lz + projection[11];
        const float cw = projection[12] * lx + projection[13] * ly + projection[14] * lz + projection[15];
        if (!(std::fabs(cw) > 1e-9f) || !std::isfinite(cw)) return false;
        const float px = cx / cw, py = cy / cw, pz = cz / cw;
        if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) return false;
        if (i < 4) { near_x += px; near_y += py; }  // initializeGeometryFrustum: 0..3 near, 4..7 far
        min_x = std::min(min_x, px); max_x = std::max(max_x, px);
        min_y = std::min(min_y, py); max_y = std::max(max_y, py);
        min_z = std::min(min_z, pz); max_z = std::max(max_z, pz);
    }
    out.valid = true;
    out.min_x = min_x; out.max_x = max_x;
    out.min_y = min_y; out.max_y = max_y;
    out.min_z = min_z; out.max_z = max_z;
    out.center_x = 0.5f * (min_x + max_x);
    out.center_y = 0.5f * (min_y + max_y);
    out.near_center_x = 0.25f * near_x;
    out.near_center_y = 0.25f * near_y;
    out.extent_x = max_x - min_x;
    out.extent_y = max_y - min_y;
    out.depth = max_z - min_z;
    return true;
}

inline bool shadow_crop_inputs_valid(const float corners[8][3], const float transform[12],
                                     const float projection[16]) {
    if (!corners || !transform || !projection) return false;
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 3; j++)
            if (!std::isfinite(corners[i][j])) return false;
    for (int i = 0; i < 12; i++)
        if (!std::isfinite(transform[i])) return false;
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(projection[i])) return false;
    return true;
}

// Largest corner-to-corner distance of the slice (the game's mWorkspace.mDiameter); invariant
// under camera yaw/pitch for a fixed slice shape.
inline float shadow_crop_diameter(const float corners[8][3]) {
    if (!corners) return 0.0f;
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 3; j++)
            if (!std::isfinite(corners[i][j])) return 0.0f;
    float diameter = 0.0f;
    for (int a = 0; a < 8; a++) {
        for (int b = a + 1; b < 8; b++) {
            const float dx = corners[a][0] - corners[b][0];
            const float dy = corners[a][1] - corners[b][1];
            const float dz = corners[a][2] - corners[b][2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (std::isfinite(d2)) diameter = std::max(diameter, std::sqrt(d2));
        }
    }
    return std::isfinite(diameter) ? diameter : 0.0f;
}

// Rotation-invariant crop side for the current slice shape: the slice's 3D diameter (largest
// corner-to-corner distance), times `margin`. Any projected slice width along any light axis is
// at most this diameter, and a square of this side centred on the projected slice's AABB centre
// covers the whole slice. Camera yaw, pitch and roll do not change it. Returns 0 for
// degenerate/non-finite input; the caller keeps the game's mDiameter.
inline float shadow_crop_stable_side(const float corners[8][3], const float transform[12],
                                     const float projection[16], float margin) {
    if (!(margin > 0.0f) || !std::isfinite(margin) || !shadow_crop_inputs_valid(corners, transform, projection))
        return 0.0f;
    const float diameter = shadow_crop_diameter(corners);
    return diameter > 0.0f ? diameter * margin : 0.0f;
}

// The current light-axis-aligned footprint extent (kept for diagnostics/tests; not used as the
// shipped middle side because it changes with camera yaw).
inline float shadow_crop_tight_side(const float corners[8][3], const float transform[12],
                                    const float projection[16], float margin) {
    if (!(margin > 0.0f) || !std::isfinite(margin) || !corners || !transform || !projection) return 0.0f;
    ShadowCropBounds b;
    if (!shadow_crop_slice_bounds(corners, transform, projection, b)) return 0.0f;
    const float extent = std::max(b.extent_x, b.extent_y);
    if (!(extent > 0.0f) || !std::isfinite(extent)) return 0.0f;
    return extent * margin;
}

// Update the texel-grid anchor for `side`: first use anchors at the slice's near-plane centre;
// on a side change, keep the old grid boundary nearest the new near-plane centre, so a resize
// does not shift the grid at the near/middle seam (the rest of the grid scales from there).
inline void shadow_crop_update_anchor(ShadowCropState& state, const ShadowCropBounds& b, float side,
                                      float snap_w, float snap_h) {
    if (!b.valid || !shadow_crop_valid(side)) return;
    if (!state.anchor_valid || !shadow_crop_valid(state.anchor_side)) {
        state.anchor_x = b.near_center_x;
        state.anchor_y = b.near_center_y;
    } else if (state.anchor_side != side) {
        const float old_sx = state.anchor_side / snap_w;
        const float old_sy = state.anchor_side / snap_h;
        if (old_sx > 0.0f && old_sy > 0.0f && std::isfinite(old_sx) && std::isfinite(old_sy)) {
            state.anchor_x += std::round((b.near_center_x - state.anchor_x) / old_sx) * old_sx;
            state.anchor_y += std::round((b.near_center_y - state.anchor_y) / old_sy) * old_sy;
        } else {
            state.anchor_x = b.near_center_x;
            state.anchor_y = b.near_center_y;
        }
    }
    state.anchor_side = side;
    state.anchor_valid = true;
}

// Crop centre snapped to the held texel grid: `anchor + round((centre - anchor) / spacing) *
// spacing`, spacing = side / mapPixels. The world grid stays fixed while side is constant.
inline void shadow_crop_snap_center(const ShadowCropState& state, const ShadowCropBounds& b, float side,
                                    float snap_w, float snap_h, float& out_x, float& out_y) {
    out_x = b.center_x;
    out_y = b.center_y;
    if (!state.anchor_valid || !b.valid || !(side > 0.0f) || !(snap_w > 0.0f) || !(snap_h > 0.0f)) return;
    const float sx = side / snap_w, sy = side / snap_h;
    if (!(sx > 0.0f) || !(sy > 0.0f) || !std::isfinite(sx) || !std::isfinite(sy)) return;
    const float cx = state.anchor_x + std::round((b.center_x - state.anchor_x) / sx) * sx;
    const float cy = state.anchor_y + std::round((b.center_y - state.anchor_y) / sy) * sy;
    if (std::isfinite(cx) && std::isfinite(cy)) {
        out_x = cx;
        out_y = cy;
    }
}

// Patch the cropped projection (correction * light projection, row-major 4x4) to the full-slice
// crop: centre (already snapped by shadow_crop_snap_center), side in clip x/y, depth centred on
// the full-slice z bounds with `depth_span` (or the slice's own depth when 0/invalid). The span
// is never allowed below the slice's current depth, so the slice is always covered.
inline bool shadow_crop_patch_projection(const ShadowCropBounds& b, const float projection[16],
                                         float side, float center_x, float center_y, float out[16],
                                         float depth_span = 0.0f) {
    if (!b.valid || !projection || !out || !(side > 0.0f) || !std::isfinite(side) ||
        !std::isfinite(center_x) || !std::isfinite(center_y))
        return false;
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(projection[i])) return false;
    const float scale_xy = 2.0f / side;
    const float trans_x = -2.0f * center_x / side;
    const float trans_y = -2.0f * center_y / side;
    const bool have_z = b.depth > 1e-9f && std::isfinite(b.depth) && std::isfinite(b.min_z) &&
                        std::isfinite(b.max_z);
    float span = b.depth;
    if (have_z && depth_span > 0.0f && std::isfinite(depth_span)) span = std::max(b.depth, depth_span);
    const float scale_z = have_z ? 2.0f / span : 1.0f;
    const float trans_z = have_z ? -(b.max_z + b.min_z) / span : 0.0f;
    for (int c = 0; c < 4; c++) {
        out[0 * 4 + c] = scale_xy * projection[0 * 4 + c] + trans_x * projection[3 * 4 + c];
        out[1 * 4 + c] = scale_xy * projection[1 * 4 + c] + trans_y * projection[3 * 4 + c];
        out[2 * 4 + c] = have_z ? scale_z * projection[2 * 4 + c] + trans_z * projection[3 * 4 + c]
                                : projection[2 * 4 + c];
        out[3 * 4 + c] = projection[3 * 4 + c];
    }
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(out[i])) return false;
    return true;
}

// Snap a mode-1 fitted projection's x/y translation to whole host map texels so the near
// cascade's world texel grid stops sliding while walking. The fitted projection maps its
// rectangle tightly to [-1, 1]; expand both sides by two texels (margin 1 + 2/N) so the
// nearest-texel snap cannot clip the fitted workspace at an edge, then round the translation
// to a multiple of the host texel step 2/N. Depth and off-diagonal terms are left untouched;
// non-diagonal or degenerate matrices are left unchanged (returns false).
inline bool shadow_crop_snap_ortho_translation(float cp[16], float map_w, float map_h) {
    if (!cp || !(map_w > 0.0f) || !(map_h > 0.0f) || !std::isfinite(map_w) || !std::isfinite(map_h)) return false;
    for (int i = 0; i < 16; i++)
        if (!std::isfinite(cp[i])) return false;
    if (!(std::fabs(cp[0]) > 1e-12f) || !(std::fabs(cp[5]) > 1e-12f)) return false;
    const float eps = 1e-4f;
    if (std::fabs(cp[1]) > eps * std::fabs(cp[0]) || std::fabs(cp[2]) > eps * std::fabs(cp[0]) ||
        std::fabs(cp[4]) > eps * std::fabs(cp[5]) || std::fabs(cp[6]) > eps * std::fabs(cp[5]) ||
        std::fabs(cp[12]) > 1e-6f || std::fabs(cp[13]) > 1e-6f || std::fabs(cp[14]) > 1e-6f ||
        std::fabs(cp[15] - 1.0f) > 1e-5f)
        return false;
    const float half_w = map_w * 0.5f, half_h = map_h * 0.5f;
    const float margin_x = 1.0f + 2.0f / map_w, margin_y = 1.0f + 2.0f / map_h;
    const float sx = cp[0] / margin_x, sy = cp[5] / margin_y;
    if (!(std::fabs(sx) > 1e-12f) || !(std::fabs(sy) > 1e-12f) || !std::isfinite(sx) || !std::isfinite(sy))
        return false;
    // Centre in projected light coords (where the linear map equals 0), then re-express the
    // expanded scale at a whole-texel translation (cp3/cp7 multiples of 2/N).
    const float cx = -cp[3] / cp[0], cy = -cp[7] / cp[5];
    if (!std::isfinite(cx) || !std::isfinite(cy)) return false;
    const float tx = -sx * cx, ty = -sy * cy;
    const float qx = std::round(tx * half_w) / half_w;
    const float qy = std::round(ty * half_h) / half_h;
    if (!std::isfinite(qx) || !std::isfinite(qy)) return false;
    cp[0] = sx; cp[3] = qx;
    cp[5] = sy; cp[7] = qy;
    return true;
}

// Smallest ladder value at or above `value` (stepsPerOctave steps per doubling).
inline float shadow_crop_ladder(float value, float stepsPerOctave) {
    if (!shadow_crop_valid(value) || !(stepsPerOctave > 0.0f) || !std::isfinite(stepsPerOctave)) return value;
    const double steps = double(stepsPerOctave);
    // A value already on a step must not round up one step from float log noise.
    const double exponent = std::ceil(std::log2(double(value)) * steps - 1e-6) / steps;
    const float ladder = float(std::exp2(exponent));
    return ladder >= value ? ladder : std::nextafter(ladder, INFINITY);
}

// Windowed ladder/headroom/deadband hold for one value (side or depth span). First use and
// shrink use the tight ladder (keeps density); growth when need exceeds the held value uses the
// headroom target so small band changes are absorbed; shrink waits for the peak to fall past
// the shrink deadband for the window. Never below `need`.
inline float shadow_crop_hold_value(float& held, float& peak, uint64_t& window, float need, uint64_t step,
                                    const ShadowCropParams& params) {
    if (!shadow_crop_valid(need)) return need;
    const uint64_t window_steps = params.windowSteps;
    if (!window_steps) return shadow_crop_ladder(need, params.stepsPerOctave);  // no window: no hold/headroom
    const float headroom = (params.headroom > 1.0f && std::isfinite(params.headroom)) ? params.headroom : 1.0f;
    bool new_window = false;
    if (window == ~0ull || step < window || step - window >= window_steps) {
        window = step;
        peak = need;
        new_window = true;
    } else if (need > peak) {
        peak = need;
    }
    const float ladder = shadow_crop_ladder(peak, params.stepsPerOctave);
    const float grow_ladder = shadow_crop_ladder(peak * headroom, params.stepsPerOctave);
    const float shrinkBelow = held * std::exp2(-params.shrinkSteps / params.stepsPerOctave);
    if (!shadow_crop_valid(held)) {
        held = ladder;
    } else if (need > held) {
        held = grow_ladder > need ? grow_ladder : need;
        window = step;  // a growth starts the settle window; do not shrink it right away
        peak = need;
    } else if (new_window && shadow_crop_valid(shrinkBelow) && ladder < shrinkBelow) {
        held = ladder;
    }
    if (!(held >= need)) held = need;  // never smaller than this frame's need
    return held;
}

// Side to write for `need` at 30 Hz logic step `step`: windowed peak on the ladder, never below
// `need`.
inline float shadow_crop_apply(ShadowCropState& state, float need, uint64_t step,
                               const ShadowCropParams& params = {}) {
    return shadow_crop_hold_value(state.held, state.peak, state.window, need, step, params);
}

// Held light-space depth span for `need` (the current slice's light-space z extent).
inline float shadow_crop_apply_depth(ShadowCropState& state, float need, uint64_t step,
                                     const ShadowCropParams& params = {}) {
    return shadow_crop_hold_value(state.held_depth, state.peak_depth, state.window_depth, need, step, params);
}

}  // namespace render
