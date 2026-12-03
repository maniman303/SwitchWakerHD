// Tests for gfx/shadow_distance.h: the Shadow distance split/fade transforms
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
    // Distance High: the near pass is 1.5x the game's near pass; the middle and actor passes keep
    // their lengths and are shifted out by the extra 0.5x near span.
    {
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(s, 3, kShadowDistanceHigh));
        assert(close(s[0], 30) && close(s[1], 1485) && close(s[2], 3910) && close(s[3], 14485));
        assert(close(s[1] - s[0], 1.5f * (1000 - 30)));  // near pass 1.5x
        assert(close(s[2] - s[1], 3425 - 1000));         // middle pass 1x
        assert(close(s[3] - s[2], 14000 - 3425));        // actor pass 1x
    }
    // Very High: the near pass is 3.5x the game's near pass (3x plus a further 0.5x of it); the middle
    // and actor passes keep their lengths and are shifted out by the extra 2.5x near span.
    {
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(s, 3, kShadowDistanceVeryHigh));
        assert(close(s[0], 30) && close(s[1], 3425) && close(s[2], 5850) && close(s[3], 16425));
        assert(close(s[1] - s[0], 3.5f * (1000 - 30)));  // near pass 3.5x
        assert(close(s[2] - s[1], 3425 - 1000));         // middle pass 1x
        assert(close(s[3] - s[2], 14000 - 3425));        // actor pass 1x
        // the other passes move by exactly what the near pass gained (2.5x the near span, 2425 units here)
        float d[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(d, 3, kShadowDistanceHigh));
        assert(close(s[1] - d[1], 2.0f * (1000 - 30)) && close(s[2] - d[2], 2.0f * (1000 - 30)) &&
               close(s[3] - d[3], 2.0f * (1000 - 30)));  // Very high - High = the extra 2x near span
    }
    // n < 3 is left alone.
    {
        float s[3] = {30, 1000, 3425};
        const float before[3] = {s[0], s[1], s[2]};
        assert(!shadow_distance_apply_splits(s, 2, kShadowDistanceHigh));
        for (int i = 0; i < 3; i++) assert(s[i] == before[i]);
    }
    // Degenerate and non-finite layouts are left alone.
    {
        float s[4] = {30, 30, 100, 1000};
        const float before[4] = {s[0], s[1], s[2], s[3]};
        assert(!shadow_distance_apply_splits(s, 3, kShadowDistanceDefault));
        for (int i = 0; i < 4; i++) assert(s[i] == before[i]);
        s[1] = std::nanf("");
        assert(!shadow_distance_apply_splits(s, 3, kShadowDistanceHigh));
    }
    // The fade bands keep the game's own widths (200 / 970 units): only their positions move.
    // High: the near band starts at the 1.5x near pass, the far band ends at the shifted far edge.
    {
        float f[4] = {1000, 1.0f / 200, 2455, 1.0f / 970};
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_fade(f, s, 3, kShadowDistanceHigh));
        assert(close(f[0], 1485) && close(f[1], 1.0f / 200) && close(f[2], 2940) && close(f[3], 1.0f / 970));
    }
    // Very High: same widths; the near band starts at the 3.5x near pass, the far band at the shifted far edge.
    {
        float f[4] = {1000, 1.0f / 200, 2455, 1.0f / 970};
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_fade(f, s, 3, kShadowDistanceVeryHigh));
        assert(close(f[0], 3425) && close(f[1], 1.0f / 200) && close(f[2], 4880) && close(f[3], 1.0f / 970));
    }
    // The game's no-fade/special encoding is left alone.
    {
        float f[4] = {-1, 1, -1, 1};
        float s[4] = {30, 1000, 3425, 14000};
        assert(!shadow_distance_apply_fade(f, s, 3, kShadowDistanceHigh));
        assert(f[0] == -1 && f[1] == 1 && f[2] == -1 && f[3] == 1);
    }
    // Names and settings.
    assert(shadow_distance_from_name("veryhigh") == kShadowDistanceVeryHigh);
    assert(shadow_distance_from_name("very-high") == kShadowDistanceVeryHigh);
    assert(shadow_distance_from_name("2") == kShadowDistanceVeryHigh);
    assert(shadow_distance_from_name("high") == kShadowDistanceHigh);
    assert(shadow_distance_from_name("1") == kShadowDistanceHigh);
    assert(shadow_distance_from_name("default") == kShadowDistanceDefault);
    assert(shadow_distance_from_name("0") == kShadowDistanceDefault);
    assert(shadow_distance_from_name("low") == -1);  // the removed setting/mode reads as Default
    assert(shadow_distance_from_name("") == -1);
    assert(shadow_distance_from_name(nullptr) == -1);
    assert(!std::strcmp(shadow_distance_name(kShadowDistanceDefault), "default"));
    assert(!std::strcmp(shadow_distance_name(kShadowDistanceHigh), "high"));
    assert(!std::strcmp(shadow_distance_name(kShadowDistanceVeryHigh), "veryhigh"));
    std::puts("shadow_distance: ok");
    return 0;
}
