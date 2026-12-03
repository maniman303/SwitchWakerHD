// Shadow distance (Picture tab): the pure transforms that turn the game's three cascade split distances
// (near, middle, far, depth) and the cascade fade ranges into the chosen layout. interp_fx.cpp applies
// them to the HD shadow pass (drawShadowPass 02736C10); the notes are docs/shadow-distance-plan.md.
//
// The game's normal layout covers [near, middle] with cascade 0, [middle, far] with cascade 1 and
// [far, depth] with cascade 2 (models only).
//   Low removes the near pass: cascade 1 starts at near and covers the game's near + middle lengths
//   (cascade 0's band is empty, its map never sampled, and its pass is skipped). The far cascade and
//   the world range are the game's own.
//   High makes the near pass 1.5x the game's near pass; the middle and actor passes keep their game
//   lengths (so only the extra 0.5x near span shifts them out).
//   Very high makes the near pass 3.5x the game's near pass; the middle and actor passes keep
//   their game lengths (shifted out by the extra 2.5x near span).
// The maps are rendered larger for Low/High/Very high so their texel density stays close to Default's
// (deko/surfaces.cpp): Low at 4x (its one world pass covers the near and middle bands and there is no near
// pass to spend the map budget on), High 1.5x, Very high 4x.
#pragma once

#include <cmath>
#include <cstring>

namespace render {

enum ShadowDistance : int {
    kShadowDistanceDefault = 0,   // the game's own distances
    kShadowDistanceHigh = 1,      // near pass 1.5x, the other passes' lengths kept
    kShadowDistanceVeryHigh = 2,  // near pass 3.5x, the other passes' lengths kept
    kShadowDistanceLow = 3,       // no near pass: the middle pass covers [near, far]
    kShadowDistanceCount = 4,
};

inline const char* shadow_distance_name(int mode) {
    return mode == kShadowDistanceLow        ? "low"
           : mode == kShadowDistanceVeryHigh ? "veryhigh"
           : mode == kShadowDistanceHigh     ? "high"
                                             : "default";
}

// "low"/"veryhigh"/"high"/"default" (also 3/2/1/0); -1 when the text is not a distance setting. "low" was
// the old single setting and then the removed passes setting; it is this layout again (see below).
inline int shadow_distance_from_name(const char* value) {
    if (!value) return -1;
    if (!std::strcmp(value, "low") || !std::strcmp(value, "3")) return kShadowDistanceLow;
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
    const float nearLen = s[1] - near;
    const float middleLen = s[2] - s[1];
    // n is the cascade count, so s[0..n] has n+1 entries: with n == 3 the depth is s[3].
    const float actorLen = (std::isfinite(s[3]) && s[3] > s[2]) ? s[3] - s[2] : 0.0f;
    if (distance == kShadowDistanceLow) {
        // no near pass: cascade 1 starts at the near plane and covers the game's near and middle lengths
        // (near + nearLen + middleLen = far); the far cascade and the world range are unchanged. Cascade 0's
        // band is empty - its map is never sampled, and the port skips its draw lists (interp_fx.cpp).
        if (!(s[2] > near) || !std::isfinite(s[2])) return false;
        s[1] = near;
        return true;
    }
    // Only the near pass grows: 1.5x on High, 3.5x on Very high (3x plus a further 0.5x of the game's
    // near span). The middle and actor passes keep the game's own lengths and are simply shifted out by
    // the extra near span, so they move by exactly what the near pass gained.
    const float factor = distance == kShadowDistanceVeryHigh ? 3.5f : 1.5f;
    const float middle = near + factor * nearLen;
    const float far = middle + middleLen;
    if (!(middle > near) || !(far > middle) || !std::isfinite(far)) return false;
    s[1] = middle;
    s[2] = far;
    if (actorLen > 0.0f) {
        const float depth = far + actorLen;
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
    // the near pass grows (1.5x / 3.5x), the middle pass keeps the game's length, and the far band ends
    // at the shifted far edge; the widths stay the game's own.
    const float factor = distance == kShadowDistanceVeryHigh ? 3.5f : 1.5f;
    const float newMiddle = distance == kShadowDistanceLow ? near : near + factor * (original[1] - near);
    const float newFar = distance == kShadowDistanceLow ? original[2] : newMiddle + (original[2] - original[1]);
    const float farStart = newFar - farWidth;
    if (!(farStart >= 0.0f) || !(farStart < newFar)) return false;
    f[0] = newMiddle;
    f[2] = farStart;
    return true;
}

}  // namespace render
