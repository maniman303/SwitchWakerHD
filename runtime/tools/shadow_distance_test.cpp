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
    // Distance High: the near and middle spans 1.5x, the actor span kept.
    {
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(s, 3, kShadowDistanceHigh));
        assert(close(s[0], 30) && close(s[1], 1485) && close(s[2], 5122.5f) && close(s[3], 15697.5f));
    }
    // Very High: near = 3.5x the near span, middle until High's far edge (near + 1.5 * the whole range),
    // actor span kept.
    {
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_splits(s, 3, kShadowDistanceVeryHigh));
        assert(close(s[0], 30) && close(s[1], 3425) && close(s[2], 5122.5f) && close(s[3], 15697.5f));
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
    // High: near starts at the new middle, the far band ends at the new far edge.
    {
        float f[4] = {1000, 1.0f / 200, 2455, 1.0f / 970};
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_fade(f, s, 3, kShadowDistanceHigh));
        assert(close(f[0], 1485) && close(f[1], 1.0f / 200) && close(f[2], 4152.5f) && close(f[3], 1.0f / 970));
    }
    // Very High: same widths; the near band starts where the near pass ends, the far band ends where
    // the middle pass ends (High's far edge).
    {
        float f[4] = {1000, 1.0f / 200, 2455, 1.0f / 970};
        float s[4] = {30, 1000, 3425, 14000};
        assert(shadow_distance_apply_fade(f, s, 3, kShadowDistanceVeryHigh));
        assert(close(f[0], 3425) && close(f[1], 1.0f / 200) && close(f[2], 4152.5f) && close(f[3], 1.0f / 970));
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
