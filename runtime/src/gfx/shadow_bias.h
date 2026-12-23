#pragma once
// Per-cascade caster polygon-offset normalization for the shadow-map draws, gated by the Picture
// tab's "Consistent shadow detail" option (render::shadow_uniform()).
//
// The game applies one polygon offset (units 3, slope 80) for all three cascades, in normalized
// depth. Its world-space reach scales with the cascade's light-space depth span (constant term)
// and projected texel size (slope term); the middle map's texels/depth span are several times the
// near map's, so middle casters are pushed several times farther along the light. That suppresses
// middle self-shadowing/wall contact shadows while the near cascade keeps them, producing the
// close-range self-shadow pop. The middle slice's deko depth-bias terms are scaled by the
// near/middle span and texel ratios, so its world-space caster bias matches the near cascade.
// When the near map renders at a different effective width than 1024 (near-only 2x), the near
// slice's slope scale is compensated by nearPixels/1024 and the middle scale matches that near
// world reach, keeping the game's 1024-map world bias in both layers (without the compensation
// the middle slope bias halved at Original and showed self-shadow acne on lit middle surfaces).
//
// The shadow-pass hook runs on the game thread and deko draw recording on the render thread, so the
// handoff is atomics (the render thread is the only reader during a shadow pass).
#include <atomic>
namespace render {

struct ShadowBiasScale {
    float units = 1.0f;  // multiplies the constant polygon-offset units
    float slope = 1.0f;  // multiplies the depth-slope polygon-offset factor
};

inline std::atomic<float> g_shadowBiasUnits[3] = {1.0f, 1.0f, 1.0f};
inline std::atomic<float> g_shadowBiasSlope[3] = {1.0f, 1.0f, 1.0f};

inline void set_shadow_bias_scale(int slice, float units, float slope) {
    if (slice < 0 || slice >= 3) return;
    g_shadowBiasUnits[slice].store(units, std::memory_order_relaxed);
    g_shadowBiasSlope[slice].store(slope, std::memory_order_relaxed);
}

inline ShadowBiasScale shadow_bias_scale(int slice) {
    if (slice < 0 || slice >= 3) return {};
    return {g_shadowBiasUnits[slice].load(std::memory_order_relaxed),
            g_shadowBiasSlope[slice].load(std::memory_order_relaxed)};
}

inline void reset_shadow_bias_scales() {
    for (int i = 0; i < 3; ++i) set_shadow_bias_scale(i, 1.0f, 1.0f);
}

}  // namespace render
