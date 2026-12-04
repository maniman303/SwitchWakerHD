// Tests for gfx/shadow_distance.h: the Shadow details split/fade transforms
// (docs/shadow-distance-plan.md).
#include "gfx/shadow_distance.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
bool close(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps * std::fmax(1e-6f, std::fmax(std::fabs(a), std::fabs(b)));
}
}

int main() {
    using namespace render;
    // Default: nothing changes, nothing is written.
    {
        float s[4] = {30, 1000, 3425, 14000};
        const float before[4] = {s[0], s[1], s[2], s[3]};
        assert(!shadow_distance_apply_splits(s, 3, kShadowDistanceDefault));
        for (int i = 0; i < 4; i++) assert(s[i] == before[i]);
    }
    // Detailed: the near pass is 3.5x the game's near pass (3x plus a further 0.5x of it); the middle
    // and actor passes keep their lengths and are shifted out by the extra 2.5x near span.
    {
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(s, 3, kShadowDistanceDetailed));
        assert(close(s[0], 30) && close(s[1], 3425) && close(s[2], 5850) && close(s[3], 16425));
        assert(close(s[1] - s[0], 3.5f * (1000 - 30)));  // near pass 3.5x
        assert(close(s[2] - s[1], 3425 - 1000));         // middle pass 1x
        assert(close(s[3] - s[2], 14000 - 3425));        // actor pass 1x
        // the other passes move by exactly what the near pass gained (2.5x the near span, 2425 units here)
        float d[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(d, 3, kShadowDistanceDefault) == false);
        assert(close(s[1] - d[1], 2.5f * (1000 - 30)) && close(s[2] - d[2], 2.5f * (1000 - 30)) &&
               close(s[3] - d[3], 2.5f * (1000 - 30)));  // Detailed - Default = the extra 2.5x near span
    }
    // n < 3 is left alone.
    {
        float s[3] = {30, 1000, 3425};
        const float before[3] = {s[0], s[1], s[2]};
        assert(!shadow_distance_apply_splits(s, 2, kShadowDistanceDetailed));
        for (int i = 0; i < 3; i++) assert(s[i] == before[i]);
    }
    // Degenerate and non-finite layouts are left alone.
    {
        float s[4] = {30, 30, 100, 1000};
        const float before[4] = {s[0], s[1], s[2], s[3]};
        assert(!shadow_distance_apply_splits(s, 3, kShadowDistanceDefault));
        for (int i = 0; i < 4; i++) assert(s[i] == before[i]);
        s[1] = std::nanf("");
        assert(!shadow_distance_apply_splits(s, 3, kShadowDistanceDetailed));
    }
    // The fade bands keep the game's own widths (200 / 970 units): only their positions move.
    // Detailed: the near band starts at the 3.5x near pass, the far band ends at the shifted far edge.
    {
        float f[4] = {1000, 1.0f / 200, 2455, 1.0f / 970};
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_fade(f, s, 3, kShadowDistanceDetailed));
        assert(close(f[0], 3425) && close(f[1], 1.0f / 200) && close(f[2], 4880) && close(f[3], 1.0f / 970));
    }
    // The game's no-fade/special encoding is left alone.
    {
        float f[4] = {-1, 1, -1, 1};
        float s[4] = {30, 1000, 3425, 14000};
        assert(!shadow_distance_apply_fade(f, s, 3, kShadowDistanceDetailed));
        assert(f[0] == -1 && f[1] == 1 && f[2] == -1 && f[3] == 1);
    }
    // Continuous: the near pass is gone; cascade 1 covers [near, far] - the near and middle lengths
    // together - and the actor cascade and the world range keep the game's own.
    {
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(s, 3, kShadowDistanceContinuous));
        assert(close(s[0], 30) && close(s[1], 30) && close(s[2], 3425) && close(s[3], 14000));
        assert(close(s[2] - s[1], (1000 - 30) + (3425 - 1000)));  // def near len + def middle len
        // the cascade 0 band is empty: its map is never sampled
        float d[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(d, 3, kShadowDistanceDetailed));
        assert(d[1] > d[0]);  // the other modes keep a near band
        // a layout that is already collapsed has nothing to change (the game's own layouts never are)
        float e[4] = {30, 30, 3425, 14000};
        assert(!shadow_distance_apply_splits(e, 3, kShadowDistanceContinuous));
        assert(close(e[1], 30) && close(e[2], 3425));
    }
    // Continuous+ is Continuous with the merged band one game near length longer: it ends one near
    // length beyond the game's far, and the actor band keeps its length and moves out with it.
    {
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(s, 3, kShadowDistanceContinuousPlus));
        assert(close(s[0], 30) && close(s[1], 30) && close(s[2], 4395) && close(s[3], 14970));
        assert(close(s[2] - s[1], (1000 - 30) + (3425 - 1000) + (1000 - 30)));  // near + middle + near
        assert(close(s[2], 3425 + (1000 - 30)));  // one game near length beyond the game's far
        assert(close(s[3] - s[2], 14000 - 3425));  // actor pass keeps the game's length
        assert(!shadow_distance_apply_splits(s, 3, kShadowDistanceContinuousPlus));  // already collapsed
        float e[4] = {30, 30, 3425, 14000};
        assert(!shadow_distance_apply_splits(e, 3, kShadowDistanceContinuousPlus));
    }
    // Continuous+: the near fade starts at the near plane, the far fade is the game's width ending at the
    // longer band's far edge.
    {
        float f[4] = {1000, 1.0f / 200, 2455, 1.0f / 970};
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_fade(f, s, 3, kShadowDistanceContinuousPlus));
        assert(close(f[0], 30) && close(f[1], 1.0f / 200) && close(f[2], 3425) && close(f[3], 1.0f / 970));
    }
    // Continuous fades: the near fade moves to the new middle (the near plane), the far band keeps its place.
    {
        float f[4] = {1000, 1.0f / 200, 2455, 1.0f / 970};
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_fade(f, s, 3, kShadowDistanceContinuous));
        assert(close(f[0], 30) && close(f[1], 1.0f / 200) && close(f[2], 2455) && close(f[3], 1.0f / 970));
    }
    // Names and settings (the old "low"/"veryhigh" names and numbers still read as their options; the
    // removed "high" reads as Default).
    assert(shadow_distance_from_name("continuousplus") == kShadowDistanceContinuousPlus);
    assert(shadow_distance_from_name("continuous-plus") == kShadowDistanceContinuousPlus);
    assert(shadow_distance_from_name("continuous+") == kShadowDistanceContinuousPlus);
    assert(shadow_distance_from_name("4") == kShadowDistanceContinuousPlus);
    assert(shadow_distance_from_name("continuous") == kShadowDistanceContinuous);
    assert(shadow_distance_from_name("low") == kShadowDistanceContinuous);
    assert(shadow_distance_from_name("3") == kShadowDistanceContinuous);
    assert(shadow_distance_from_name("detailed") == kShadowDistanceDetailed);
    assert(shadow_distance_from_name("veryhigh") == kShadowDistanceDetailed);
    assert(shadow_distance_from_name("very-high") == kShadowDistanceDetailed);
    assert(shadow_distance_from_name("2") == kShadowDistanceDetailed);
    assert(shadow_distance_from_name("high") == kShadowDistanceDefault);
    assert(shadow_distance_from_name("1") == kShadowDistanceDefault);
    assert(shadow_distance_from_name("default") == kShadowDistanceDefault);
    assert(shadow_distance_from_name("0") == kShadowDistanceDefault);
    assert(!std::strcmp(shadow_distance_name(kShadowDistanceContinuous), "continuous"));
    assert(!std::strcmp(shadow_distance_name(kShadowDistanceContinuousPlus), "continuousplus"));
    assert(shadow_distance_merged(kShadowDistanceContinuous) && shadow_distance_merged(kShadowDistanceContinuousPlus));
    assert(!shadow_distance_merged(kShadowDistanceDefault) && !shadow_distance_merged(kShadowDistanceDetailed));
    assert(shadow_distance_from_name("") == -1);
    assert(shadow_distance_from_name(nullptr) == -1);
    assert(!std::strcmp(shadow_distance_name(kShadowDistanceDefault), "default"));
    assert(!std::strcmp(shadow_distance_name(kShadowDistanceDetailed), "detailed"));
    std::puts("shadow_distance: ok");
    return 0;
}
