#pragma once
// Dev-only diagnostic ablation bits for the sun shadow pipeline
// (docs/shadow-pivot-implementation-plan.md). Off (0) is the shipped picture; every bit is a
// test control only, read from WWHD_SHADOW_ABLATE at start or the debug server's shadowablate
// command, never saved in settings.ini.
//
// Bits 0-5 change the sun mask shader source (shader variant key + invalidate_shader_variants):
//   0 receiver-own       [continuity] primary mask uses wwhdOwnDepth/wwhdOwnNormal (farthest-of-4 off)
//   1 normal-off         [continuity] mask normal offset PV0ix = 0
//   2 normal-clamp       [continuity] cap the normal offset scalar at 2 world units
//   3 lookup-single      [stability] mask lookup forces the game's single 2x2 compare for every layer/pixel
//   4 lookup-3x3         [stability] mask lookup forces the fixed 3x3-host-texel box for every layer/pixel
//   5 lookup-footprint   [stability] run the SVD footprint kernel above smax 0.5 (no coarse box/blend)
// Bit 6 changes the middle cascade's effective map width inside the existing allocation:
//   6 middle-2x          [stability] middle cascade renders at min(2, base*2), far stays at base
// Two single shared options gate the groups (no extra Dev or player switches):
//   - stability bits (lookup/filter, map resolution) require the Dev tab option **Shadow
//     stability improvements** (render::shadow_stability());
//   - continuity bits (receiver reconstruction, normal offset) require **Consistent shadow
//     detail** (render::shadow_uniform(), the shared shadow continuity option).
// When a group's option is off that group's active bits are 0.
// Bit 7 (mask target resolution) is not implemented until bits 0-6 show it is the remaining share.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace render::shadow_ablation {

inline constexpr uint32_t kReceiverOwn = 1u << 0;
inline constexpr uint32_t kNormalOffsetOff = 1u << 1;
inline constexpr uint32_t kNormalClamp = 1u << 2;
inline constexpr uint32_t kLookupSingle = 1u << 3;
inline constexpr uint32_t kLookup3x3 = 1u << 4;
inline constexpr uint32_t kLookupFootprint = 1u << 5;
inline constexpr uint32_t kMiddle2x = 1u << 6;
inline constexpr uint32_t kContinuityBits = kReceiverOwn | kNormalOffsetOff | kNormalClamp;
inline constexpr uint32_t kLookupBits = kLookupSingle | kLookup3x3 | kLookupFootprint;
inline constexpr uint32_t kStabilityBits = kLookupBits | kMiddle2x;
inline constexpr uint32_t kMaskBits = kContinuityBits | kLookupBits;
inline constexpr uint32_t kAll = kStabilityBits | kContinuityBits;

struct BitName {
    uint32_t bit;
    const char* name;
};
inline constexpr BitName kNames[] = {
    {kReceiverOwn, "receiver-own"},       {kNormalOffsetOff, "normal-off"},
    {kNormalClamp, "normal-clamp"},       {kLookupSingle, "lookup-single"},
    {kLookup3x3, "lookup-3x3"},           {kLookupFootprint, "lookup-footprint"},
    {kMiddle2x, "middle-2x"},
};

inline std::string describe(uint32_t bits) {
    if (!bits) return "none";
    std::string out;
    for (const BitName& b : kNames)
        if (bits & b.bit) {
            if (!out.empty()) out += "+";
            out += b.name;
        }
    const uint32_t unknown = bits & ~kAll;
    if (unknown) {
        char buf[32];
        std::snprintf(buf, sizeof buf, "%s0x%X", out.empty() ? "" : "+", unknown);
        out += buf;
    }
    return out;
}

// "0", "none", a hex/decimal number, or names joined by '+', ',' or whitespace.
inline bool parse(const std::string& text, uint32_t& bits) {
    bits = 0;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() &&
               (std::isspace(static_cast<unsigned char>(text[i])) || text[i] == '+' || text[i] == ','))
            i++;
        if (i >= text.size()) break;
        size_t j = i;
        while (j < text.size() && !std::isspace(static_cast<unsigned char>(text[j])) && text[j] != '+' &&
               text[j] != ',')
            j++;
        const std::string tok = text.substr(i, j - i);
        i = j;
        if (tok == "none" || tok == "off") continue;
        bool matched = false;
        for (const BitName& b : kNames)
            if (tok == b.name) {
                bits |= b.bit;
                matched = true;
                break;
            }
        if (matched) continue;
        char* end = nullptr;
        unsigned long v = std::strtoul(tok.c_str(), &end, 0);
        if (end != tok.c_str() && *end == '\0') {
            bits |= uint32_t(v);
            continue;
        }
        bool hex = true;
        for (char ch : tok)
            if (!std::isxdigit(static_cast<unsigned char>(ch))) hex = false;
        if (hex) {
            v = std::strtoul(tok.c_str(), &end, 16);
            if (end != tok.c_str() && *end == '\0') {
                bits |= uint32_t(v);
                continue;
            }
        }
        return false;
    }
    return true;
}

inline uint32_t active_bits(bool stability, bool continuity, uint32_t requested) {
    return (stability ? requested & kStabilityBits : 0u) | (continuity ? requested & kContinuityBits : 0u);
}

// Per-layer effective shadow map scales/pixels for a player Shadow maps factor, the Dev tab's
// shared shadow_stability() option and the middle-2x stability bit (only while that option is
// on). The array allocation takes the largest layer; near uses the full allocation at
// Original/High unless stability is off.
struct ShadowLayerScales {
    float nearScale = 1.0f, middleScale = 1.0f, farScale = 1.0f, allocScale = 1.0f;
    int nearPixels = 1024, middlePixels = 1024, farPixels = 1024, allocPixels = 1024;
};

inline ShadowLayerScales layer_scales(float player_scale, bool stability, uint32_t ablate) {
    const uint32_t active = active_bits(stability, false, ablate);
    const float base = std::clamp(player_scale, 0.5f, 2.0f);
    const float nearScale = stability ? std::min(2.0f, base * 2.0f) : base;
    const float middleScale = (active & kMiddle2x) ? std::min(2.0f, base * 2.0f) : base;
    const float farScale = base;
    const float allocScale = std::max(base, std::max(nearScale, middleScale));
    const auto px = [](float s) { return int(1024.0f * s + 0.5f); };
    return {nearScale, middleScale, farScale, allocScale, px(nearScale), px(middleScale), px(farScale),
            px(allocScale)};
}

}  // namespace render::shadow_ablation
