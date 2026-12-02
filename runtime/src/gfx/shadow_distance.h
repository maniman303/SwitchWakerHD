// Shadow distance (Picture tab): the pure transforms that turn the game's three cascade split distances
// (near, middle, far, depth) and the cascade fade ranges into the chosen layout. interp_fx.cpp applies
// them to the HD shadow pass (drawShadowPass 02736C10); the notes are docs/shadow-distance-plan.md.
//
// The game's normal layout covers [near, middle] with cascade 0, [middle, far] with cascade 1 and
// [far, depth] with cascade 2 (models only).
//   High scales the near and middle spans by 1.5 with `near` fixed and keeps the actor span.
//   Very high moves the near/middle split to 3.5x the default near span and ends the middle pass where
//   High ends (near + 1.5 * the whole range); the actor span is kept.
// The maps are rendered larger for those modes so the texel density stays close to Default's.
#pragma once

#include <cmath>
#include <cstring>

namespace render {

enum ShadowDistance : int {
    kShadowDistanceDefault = 0,   // the game's own distances
    kShadowDistanceHigh = 1,      // near and middle 1.5x, actor span kept
    kShadowDistanceVeryHigh = 2,  // near 3.5x the near span, middle to High's far edge, actor span kept
    kShadowDistanceCount = 3,
};

inline const char* shadow_distance_name(int mode) {
    return mode == kShadowDistanceVeryHigh ? "veryhigh" : mode == kShadowDistanceHigh ? "high" : "default";
}

// "veryhigh"/"high"/"default" (also 2/1/0); -1 when the text is not a distance setting. The removed
// "low" value (the old single setting, then the separate passes setting) is not accepted: the settings
// reader falls back to Default.
inline int shadow_distance_from_name(const char* value) {
    if (!value) return -1;
    if (!std::strcmp(value, "veryhigh") || !std::strcmp(value, "very-high") || !std::strcmp(value, "2"))
        return kShadowDistanceVeryHigh;
    if (!std::strcmp(value, "high") || !std::strcmp(value, "1")) return kShadowDistanceHigh;
    if (!std::strcmp(value, "default") || !std::strcmp(value, "0")) return kShadowDistanceDefault;
    return -1;
}

// s[0..n] = near, middle, far[, depth] (the surface's mCascadeCount + 1 floats). True when a value was
// written; false for Default, an unsupported count, or a degenerate/non-finite layout (the game's event
// and demo ranges can be small but must still be ordered).
inline bool shadow_distance_apply_splits(float* s, int n, int distance) {
    if (!s || n < 3 || distance == kShadowDistanceDefault) return false;
    if (!std::isfinite(s[0]) || !std::isfinite(s[1]) || !std::isfinite(s[2])) return false;
    const float near = s[0];
    if (!(near >= 0.0f) || !(s[1] > near) || !(s[2] > s[1])) return false;
    const float oldFar = s[2];
    const float span0 = s[1] - near;
    // n is the cascade count, so s[0..n] has n+1 entries: with n == 3 the depth is s[3].
    const float span2 = (std::isfinite(s[3]) && s[3] > oldFar) ? s[3] - oldFar : 0.0f;
    // High and Very high both end the world's shadows at High's far edge, near + 1.5 * the whole range;
    // they differ in the near/middle split: High 1.5x the near span, Very high 3.5x, so Very high's
    // middle pass is 1.5*(near+middle) - 3.5*near long and reaches that edge.
    const float far = near + 1.5f * (oldFar - near);
    float middle = near + (distance == kShadowDistanceVeryHigh ? 3.5f : 1.5f) * span0;
    if (!(middle < far)) middle = near + 1.5f * span0;  // bands too uneven for 3.5x: keep High's split
    if (!(middle > near) || !(far > middle) || !std::isfinite(far)) return false;
    // the world range must still leave the actor cascade something to cover
    if (span2 > 0.0f && !(far < oldFar + span2)) return false;
    s[1] = middle;
    s[2] = far;
    if (span2 > 0.0f) {
        const float depth = far + span2;
        if (std::isfinite(depth) && depth > far) s[3] = depth;
    }
    return true;
}

// f[0..3] = near start, 1/(near end - start), far start, 1/(far end - start). `original` is the split
// array as the game wrote it (near, middle, far, depth), captured before apply_splits. True when a value
// was written. Only the band *positions* move: the widths stay the game's own (200 and 970 units at a
// normal camera). Scaling them with the pass made the near transition ~1050 units wide on Very high,
// which reads as a blurred shadow that no shadow-map size fixes (seen on Eden, 2026-12-02). The game's
// own special-stage "no fade" encoding (negative starts) is left alone.
inline bool shadow_distance_apply_fade(float* f, const float* original, int n, int distance) {
    if (!f || !original || n < 3 || distance == kShadowDistanceDefault) return false;
    if (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]) || !std::isfinite(f[3])) return false;
    if (!(f[0] >= 0.0f) || !(f[1] > 0.0f) || !(f[2] >= 0.0f) || !(f[3] > 0.0f)) return false;
    if (!std::isfinite(original[0]) || !std::isfinite(original[1]) || !std::isfinite(original[2])) return false;
    const float near = original[0];
    if (!(near >= 0.0f) || !(original[1] > near) || !(original[2] > original[1])) return false;
    const float nearWidth = 1.0f / f[1];
    const float farWidth = 1.0f / f[3];
    if (!(nearWidth > 0.0f) || !(farWidth > 0.0f) || !std::isfinite(nearWidth) || !std::isfinite(farWidth)) return false;
    const float newFar = near + 1.5f * (original[2] - near);
    float newMiddle = near + (distance == kShadowDistanceVeryHigh ? 3.5f : 1.5f) * (original[1] - near);
    if (!(newMiddle < newFar)) newMiddle = near + 1.5f * (original[1] - near);
    const float farStart = newFar - farWidth;
    if (!(farStart >= 0.0f) || !(farStart < newFar)) return false;
    f[0] = newMiddle;
    f[2] = farStart;
    return true;
}

}  // namespace render
