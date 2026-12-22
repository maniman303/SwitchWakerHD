#pragma once
// The middle/actor shadow cascades' cropped projection: holding its size still.
//
// Cascades 1 and 2 use the game's mode 2 projection (the port set retail's mOtherMode to get it:
// stabilize_far_cascades in interp_fx.cpp), whose crop is a square of side
// agl::shadow::ShadowContext::mWorkspace.mDiameter - the camera frustum slice's largest corner-to-corner
// distance, i.e. its far plane's diagonal, recomputed by aglShadowPopulateWorkspace (0x027D85E8) every
// shadow pass from the cascade band the camera gave. The band follows the camera's boom and height, so
// while the camera moves the square's side changes, every map texel covers a different piece of the world
// next frame, and a thin caster's coverage is re-quantised every frame: the middle pass's boil in motion
// (docs/shadow-middle-pass-plan.md). Mode 2's origin is already put on whole texels (geometry::quantizeDown);
// the size is what moves.
//
// This holds that side: a windowed peak (so a wobbling band does not resize the map), put on a coarse
// ladder (so the peak creeping does not either), and never below what the slice needs for the frame (so no
// caster and no receiver can fall outside the crop). A resize becomes a rare one-frame re-quantisation
// instead of one per frame. The band, the fades, the seams, the cull bands and the bias stay the game's.
//
// The tight side (`kShadowFitTight`, the denser of the two holds) is smaller than the game's square: the game sizes it from
// the slice's farthest corner pair (the 3D diagonal), while the footprint on the light's two axes is what the
// crop has to contain (shadow_fit_tight_side). That is about a third more texels a unit of area for the
// middle and actor cascades at no GPU cost, and finer texels also mean less shimmer.
//
// It is the companion of the Picture tab's Shadow filtering: the hook runs it only while that setting is on
// (any level but 0, which is its default). With the game's own lookup the game's own crop stays, so a fresh
// install's picture is exactly the game's.
//
// Cascade 0 (the near pass) uses mode 1: no square crop, no per-frame size (the port's measurement has its
// origin and scale at 0.0 ppm while walking). The hook only acts on mode 2 with the crop enabled, so the
// near pass is never touched.
//
// The hook is in interp_fx.cpp (hook_027C8270); the levers are render::shadow_fit() and
// render::shadow_fit_active() below.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace render {

enum ShadowFit : int {
    kShadowFitOff = 0,       // the game's own crop side, every frame (the A/B)
    kShadowFitQuantize = 1,  // hold the windowed peak of the game's own side on a ladder
    kShadowFitTight = 2,     // hold the windowed peak of the tight side (the slice's footprint, not its diagonal)
    kShadowFitCount = 3,
};

inline const char* shadow_fit_name(int mode) {
    return mode == kShadowFitTight ? "tight" : mode == kShadowFitQuantize ? "quantize" : "off";
}

// "off"/"quantize"/"tight" (also 0/1/2); -1 when the text is not a shadow fit value.
inline int shadow_fit_from_name(const char* value) {
    if (!value) return -1;
    if (!std::strcmp(value, "tight") || !std::strcmp(value, "2")) return kShadowFitTight;
    if (!std::strcmp(value, "quantize") || !std::strcmp(value, "quantise") || !std::strcmp(value, "1"))
        return kShadowFitQuantize;
    if (!std::strcmp(value, "off") || !std::strcmp(value, "0")) return kShadowFitOff;
    return -1;
}

struct ShadowFitParams {
    float stepsPerOctave = 16.0f;  // the ladder: 16 steps a doubling, at most +4.4 % each
    // Shrink only once the peak's ladder is this many steps below the held side. 12 steps = the held side is
    // more than ~41 % above the peak (factor 2^(-12/16) = 0.59). The tight footprint is the slice's extent on
    // the light's two axes; as the camera turns around the sun that extent varies by up to ~sqrt(2) (29 % down,
    // e.g. Continuous+ log: need 10265..7804 at a constant 4395 band). A 2-step (8 %) deadband resized the map
    // back and forth every time the camera turned (61 [shadow-fit] lines in one session); 12 keeps it held
    // through a turn and still returns to a coarser density after a real layout/band drop (docs/shadow-middle-pass-plan.md section 8.5a).
    float shrinkSteps = 12.0f;
    uint64_t windowSteps = 45;     // the peak's window, in 30 Hz logic steps (1.5 s); 0 = the instantaneous value
};

struct ShadowFitState {
    float held = 0.0f;             // the side written into mDiameter (0: not set yet)
    float peak = 0.0f;             // the largest need this window
    uint64_t window = ~0ull;       // the logic step the window started at
    int mode = -1;                 // the mode the state was built for
};

inline bool shadow_fit_valid(float value) { return std::isfinite(value) && value > 0.0f; }

// The tight square side around a camera frustum slice, in the crop's units (the same units
// mWorkspace.mDiameter is in): the eight slice corners in world space, the light's affine transform (3x4,
// row major, applied to (x, y, z, 1)) and its projection (4x4, row major, with the homogeneous divide),
// i.e. what aglShadowPopWorkspace (027D9FD4, growProjectedGeometryBounds) does with the same points. The
// game's own side is the slice's *diagonal* (the farthest corner pair); the footprint on the light's axes
// is smaller - the square loses about a quarter of the texels that way (the note on the mode-2 square).
// `margin` scales the result up (the mask's dither and its normal offset read slightly outside the crop at
// the screen's edges: 1.06 is 3 % a side). Returns 0 for a degenerate input (the caller keeps the game's).
inline float shadow_fit_tight_side(const float corners[8][3], const float transform[12],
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
    // a square of this side, whatever its centre is inside the footprint, covers the footprint (the game
    // centres its square on the *clipped* slice's bounds, i.e. anywhere within it): side/2 = 0.53 extents
    return extent * margin;
}

// Whether the hold really runs: the mode is not off and the Picture tab's Shadow filtering is not off (any
// level but 0; the setting defaults to 0, so a fresh install keeps the game's own crop).
inline bool shadow_fit_enabled(int mode, int shadowFiltering) {
    return mode > kShadowFitOff && mode < kShadowFitCount && shadowFiltering > 0;
}

// The smallest ladder value at or above `value` (a ladder with `stepsPerOctave` steps a doubling). Values
// that are not finite/positive are returned unchanged.
inline float shadow_fit_ladder(float value, float stepsPerOctave) {
    if (!shadow_fit_valid(value) || !(stepsPerOctave > 0.0f) || !std::isfinite(stepsPerOctave)) return value;
    const double steps = double(stepsPerOctave);
    // the epsilon: a value that already sits on a step must not round up one step (float log noise)
    const double exponent = std::ceil(std::log2(double(value)) * steps - 1e-6) / steps;
    float const ladder = float(std::exp2(exponent));
    // and never below the input, whatever the rounding did
    return ladder >= value ? ladder : std::nextafter(ladder, INFINITY);
}

// The side to write for `need` (the game's mDiameter this frame) at logic step `step`.
// mode off: `need`. quantize/tight: the windowed peak on the ladder, never below `need` (grow at once;
// shrink only after the peak decayed past the deadband).
inline float shadow_fit_apply(ShadowFitState& state, float need, uint64_t step, int mode,
                             const ShadowFitParams& params = {}) {
    if (state.mode != mode) {
        state = ShadowFitState{};
        state.mode = mode;
    }
    if (!shadow_fit_valid(need) || mode == kShadowFitOff || mode < 0 || mode >= kShadowFitCount) return need;
    // the window: a new one takes this frame's need as its peak, the old one's peak does not follow it down
    const uint64_t window = params.windowSteps;
    if (!window || state.window == ~0ull || step < state.window || step - state.window >= window) {
        state.window = step;
        state.peak = need;
    } else if (need > state.peak) {
        state.peak = need;
    }
    const float ladder = shadow_fit_ladder(state.peak, params.stepsPerOctave);
    const float shrinkBelow = state.held * std::exp2(-params.shrinkSteps / params.stepsPerOctave);
    if (!shadow_fit_valid(state.held)) {
        state.held = ladder;  // the first frame of this mode
    } else if (need > state.held) {
        state.held = ladder > need ? ladder : need;  // the peak climbed past the held side: grow now
    } else if (shadow_fit_valid(shrinkBelow) && ladder < shrinkBelow) {
        state.held = ladder;  // the peak has decayed past the deadband: take the coarser density back
    }
    if (!(state.held >= need)) state.held = need;  // never smaller than the game's own side this frame
    return state.held;
}

}  // namespace render
