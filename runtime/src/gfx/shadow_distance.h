// Shadow details (Picture tab): the pure transforms that turn the game's three cascade split distances
// (near, middle, far, depth) and the cascade fade ranges into the chosen layout. interp_fx.cpp applies
// them to the HD shadow pass (drawShadowPass 02736C10); the notes are docs/shadow-distance-plan.md.
//
// The game's normal layout covers [near, middle] with cascade 0, [middle, far] with cascade 1 and
// [far, depth] with cascade 2 (models only).
//   Continuous removes the near pass: cascade 1 starts at near and covers the game's near + middle
//   lengths (cascade 0's band is empty, its map never sampled, and its pass is skipped). The far
//   cascade and the world range are the game's own; the merged cascade is cropped to its footprint.
//   Continuous+ is Continuous with the merged band one game near length longer (so it ends a game near
//   length beyond the game's far); the actor pass keeps its length and moves out with it. Its map is
//   4.5x, the factor that keeps Continuous's texel density over the wider band.
//   Detailed makes the near pass 3.5x the game's near pass; the middle and actor passes keep their
//   game lengths (shifted out by the extra 2.5x near span).
//   Default is the game's own layout.
// The maps are rendered larger for Continuous, Continuous+ and Detailed so their texel density stays
// close to Default's (deko/surfaces.cpp): Continuous 3.5x (its one world pass covers the near and middle
// bands, cropped to the slice's footprint), Continuous+ 4.5x (the same density over its longer band),
// Detailed 4x.
#pragma once

#include <cmath>
#include <cstring>

namespace render {

enum ShadowDistance : int {
    kShadowDistanceDefault = 0,         // the game's own distances
    kShadowDistanceContinuous = 1,      // no near pass: the middle pass covers [near, far]
    kShadowDistanceContinuousPlus = 2,  // ... and one game near length further
    kShadowDistanceDetailed = 3,        // near pass 3.5x, the other passes' lengths kept
    kShadowDistanceCount = 4,
};

// Both Continuous modes have no near pass: cascade 0's band is empty, its pass is skipped, its map layer
// is not cleared, and the merged cascade (1) gets the tight footprint crop.
inline bool shadow_distance_merged(int mode) {
    return mode == kShadowDistanceContinuous || mode == kShadowDistanceContinuousPlus;
}

inline const char* shadow_distance_name(int mode) {
    return mode == kShadowDistanceContinuous     ? "continuous"
           : mode == kShadowDistanceContinuousPlus ? "continuousplus"
           : mode == kShadowDistanceDetailed       ? "detailed"
                                                   : "default";
}

// "continuous"/"continuousplus"/"default"/"detailed" (also the old "low"/"veryhigh"/"3"/"2" and "0");
// "high"/"1" is the removed High option and reads as Default. -1 when the text is not a details setting.
inline int shadow_distance_from_name(const char* value) {
    if (!value) return -1;
    if (!std::strcmp(value, "continuousplus") || !std::strcmp(value, "continuous-plus") ||
        !std::strcmp(value, "continuous+") || !std::strcmp(value, "4"))
        return kShadowDistanceContinuousPlus;
    if (!std::strcmp(value, "continuous") || !std::strcmp(value, "low") || !std::strcmp(value, "3"))
        return kShadowDistanceContinuous;
    if (!std::strcmp(value, "detailed") || !std::strcmp(value, "veryhigh") || !std::strcmp(value, "very-high") ||
        !std::strcmp(value, "2"))
        return kShadowDistanceDetailed;
    if (!std::strcmp(value, "default") || !std::strcmp(value, "0")) return kShadowDistanceDefault;
    if (!std::strcmp(value, "high") || !std::strcmp(value, "1")) return kShadowDistanceDefault;  // removed option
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
    if (distance == kShadowDistanceContinuousPlus) {
        // Continuous with the merged band one game near length longer: it still starts at the near plane
        // and keeps the game's near + middle lengths, then gains the game's near length (so it ends that
        // far beyond the game's far). The actor band keeps its length and moves out with it; the world
        // range is that much longer too.
        if (!(s[2] > near) || !std::isfinite(s[2]) || !std::isfinite(nearLen) || !(nearLen > 0.0f)) return false;
        const float newFar = s[2] + nearLen;  // one game near length beyond the game's far
        if (!std::isfinite(newFar) || !(newFar > s[2])) return false;
        s[1] = near;
        s[2] = newFar;
        if (actorLen > 0.0f) {
            const float depth = newFar + actorLen;
            if (std::isfinite(depth) && depth > newFar) s[3] = depth;
        }
        return true;
    }
    if (distance == kShadowDistanceContinuous) {
        // no near pass: cascade 1 starts at the near plane and covers the game's near and middle lengths
        // (near + nearLen + middleLen = far); the far cascade and the world range are unchanged. Cascade 0's
        // band is empty - its map is never sampled, and the port skips its draw lists (interp_fx.cpp).
        if (!(s[2] > near) || !std::isfinite(s[2])) return false;
        s[1] = near;
        return true;
    }
    // Detailed: only the near pass grows, 3.5x (3x plus a further 0.5x of the game's near span). The
    // middle and actor passes keep the game's own lengths and are simply shifted out by the extra near
    // span, so they move by exactly what the near pass gained.
    const float factor = 3.5f;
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
// normal camera). Scaling them with the pass made the near transition ~1050 units wide on Detailed,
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
    // Continuous: the near fade starts at the near plane (the old Low's layout; its merged cascade has
    // no near/middle seam). Continuous+: the same near fade, and the far band starts where the longer
    // merged band ends. Detailed: the near pass grows 3.5x, the middle pass keeps the game's length,
    // and the far band ends at the shifted far edge; the widths stay the game's own.
    if (distance == kShadowDistanceContinuousPlus) {
        const float newFar = original[2] + (original[1] - near);
        const float farStart = newFar - farWidth;
        if (!std::isfinite(newFar) || !(farStart >= 0.0f) || !(farStart < newFar)) return false;
        f[0] = near;
        f[2] = farStart;
        return true;
    }
    if (distance == kShadowDistanceContinuous) {
        f[0] = near;
        return true;
    }
    const float factor = 3.5f;
    const float newMiddle = near + factor * (original[1] - near);
    const float newFar = newMiddle + (original[2] - original[1]);
    const float farStart = newFar - farWidth;
    if (!(farStart >= 0.0f) || !(farStart < newFar)) return false;
    f[0] = newMiddle;
    f[2] = farStart;
    return true;
}

}  // namespace render
