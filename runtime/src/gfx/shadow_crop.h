#pragma once
// Always-on tight crop side and hold for the game's mode-2 shadow cascades (middle and actor).
//
// The game's mode-2 projection crops to a square of side mWorkspace.mDiameter, the largest
// corner-to-corner distance of the camera frustum slice (its 3D diagonal). The footprint on
// the light's two axes is smaller: shadow_crop_tight_side projects the same 8 workspace corners
// through the light's affine and projection and returns the larger 2D extent times a small
// coverage margin (1.06 covers the mask's dither and normal offset at the screen edges).
//
// The side is held with a windowed peak on a coarse geometric ladder so camera rotation and
// small band wobble do not re-rasterise the whole map every frame. The held side is never
// smaller than the frame's need, so casters and receivers cannot fall outside the crop. A
// real layout drop shrinks the side only after the peak has stayed below the 12-step deadband
// for the 1.5 s (45 logic steps) window.
//
// This is an internal Default fix, not a player option. The game's own origin quantization
// (geometry::quantizeDown with host map dimensions) stays in hook_027C8270; the game's values
// are restored after each configureProjection call.
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace render {

struct ShadowCropParams {
    float stepsPerOctave = 16.0f;  // ladder: 16 steps a doubling (at most +4.4% a step)
    float shrinkSteps = 12.0f;     // shrink only >~41% below the held side (factor 0.594)
    uint64_t windowSteps = 45;     // 1.5 s at 30 Hz; 0 = instantaneous peak
};

struct ShadowCropState {
    float held = 0.0f;        // side last written to mDiameter (0 = not set yet)
    float peak = 0.0f;        // largest need in the current window
    uint64_t window = ~0ull;  // logic step the window started at
};

inline bool shadow_crop_valid(float value) { return std::isfinite(value) && value > 0.0f; }

// The tight square side around a camera frustum slice, in the crop's units: 8 world-space
// corners, the light's 3x4 affine (row major, applied to (x,y,z,1)) and its 4x4 projection
// (row major, with homogeneous divide). Returns 0 for degenerate/non-finite input; the caller
// keeps the game's mDiameter.
inline float shadow_crop_tight_side(const float corners[8][3], const float transform[12],
                                    const float projection[16], float margin) {
    if (!(margin > 0.0f) || !std::isfinite(margin) || !corners || !transform || !projection) return 0.0f;
    float min_x = INFINITY, max_x = -INFINITY, min_y = INFINITY, max_y = -INFINITY;
    for (int i = 0; i < 8; i++) {
        const float x = corners[i][0], y = corners[i][1], z = corners[i][2];
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return 0.0f;
        const float lx = transform[0] * x + transform[1] * y + transform[2] * z + transform[3];
        const float ly = transform[4] * x + transform[5] * y + transform[6] * z + transform[7];
        const float lz = transform[8] * x + transform[9] * y + transform[10] * z + transform[11];
        const float cx = projection[0] * lx + projection[1] * ly + projection[2] * lz + projection[3];
        const float cy = projection[4] * lx + projection[5] * ly + projection[6] * lz + projection[7];
        const float cw = projection[12] * lx + projection[13] * ly + projection[14] * lz + projection[15];
        if (!(std::fabs(cw) > 1e-9f) || !std::isfinite(cw)) return 0.0f;
        const float px = cx / cw, py = cy / cw;
        if (!std::isfinite(px) || !std::isfinite(py)) return 0.0f;
        min_x = std::min(min_x, px);
        max_x = std::max(max_x, px);
        min_y = std::min(min_y, py);
        max_y = std::max(max_y, py);
    }
    const float extent = std::max(max_x - min_x, max_y - min_y);
    if (!(extent > 0.0f) || !std::isfinite(extent)) return 0.0f;
    return extent * margin;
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

// Side to write for `need` at 30 Hz logic step `step`: windowed peak on the ladder, never
// below `need`; grows immediately when need exceeds the held side, shrinks only after the peak
// falls past the 12-step deadband for the window.
inline float shadow_crop_apply(ShadowCropState& state, float need, uint64_t step,
                               const ShadowCropParams& params = {}) {
    if (!shadow_crop_valid(need)) return need;
    const uint64_t window = params.windowSteps;
    if (!window || state.window == ~0ull || step < state.window || step - state.window >= window) {
        state.window = step;
        state.peak = need;
    } else if (need > state.peak) {
        state.peak = need;
    }
    const float ladder = shadow_crop_ladder(state.peak, params.stepsPerOctave);
    const float shrinkBelow = state.held * std::exp2(-params.shrinkSteps / params.stepsPerOctave);
    if (!shadow_crop_valid(state.held)) {
        state.held = ladder;
    } else if (need > state.held) {
        state.held = ladder > need ? ladder : need;
    } else if (shadow_crop_valid(shrinkBelow) && ladder < shrinkBelow) {
        state.held = ladder;
    }
    if (!(state.held >= need)) state.held = need;  // never smaller than this frame's need
    return state.held;
}

}  // namespace render
