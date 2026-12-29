#pragma once
// Pixel-shader fixes for upscaled render targets, shared by the Metal, the Vulkan and the deko3d (Switch)
// renderer: blur taps on the console's grid (issues #66, #67, #307) and the shadow mask's gather spacing
// (issue #135).
//
// deko3d applies the same rewrites (runtime/src/gfx/deko/shaders_dk.cpp): the decompiler emits Cemu's GLSL
// (both dialect branches), glsl_to_deko compiles its Vulkan branch, and the same units are marked in
// LatteDecompilerOptions::areaSampledTextures, so a program's source and its DKSH cache key change together
// (tools/switch/dksh_cache/translate.cpp mirrors it for the offline cache).
//
// Blur taps on the console's grid.
//
// The game blurs its light buffer (ambient occlusion in R, the sun shadow mask in G; 960x540) and
// its bloom chain with a separable Gaussian: PS 44B3AB00 (horizontal) and 44B39A00 (vertical),
// three bilinear taps at 0 and +-1.36 texels, weights 0.29 / 0.35 / 0.35. At the console's size a
// tap 1.36 texels out blends two neighbours, so the taps cover five texels and the 4x4 noise of the
// occlusion pass (and the random offsets of the shadow lookups) average out. On a target scaled by
// the internal resolution the taps stay 1.36 *guest* texels apart, which is 2.7 pixels at 2x: the
// pixels in between get no weight, and the filter passes detail with a period near the tap spacing
// unchanged. The third harmonic of the occlusion noise sits right there, so the blurred buffer kept
// a fine grid that the scene lighting showed around everything standing on the ground (issue #66).
//
// The taps go through the console-grid helper (as the bloom extract's, below), which reads what the
// console's bilinear tap reads: the two guest texels around it, each the average of the pixels under
// it. The first fix averaged one guest texel's worth of pixels around each tap instead (the area
// helper). That keeps the taps' footprint but not their grid: per axis a one-texel box at +-1.36
// texels, which passes about a third of the occlusion noise at a period near 2.7 guest texels (8
// pixels at 3x) where the console's filter passes about 3%, so a fainter grid stayed in the AO. The
// light buffer has one mip level, so its taps read level 0 directly (Fix::GuestTapsLevel0): the
// explicit gradients the bloom extract's taps need made the blur about 0.3 ms slower at 3x. On one
// level a sampler's LOD bias only picks the minification or the magnification filter, and the blur's
// sampler has no bias and filters linearly both ways, so the level-0 reads leave it out. At scale 1
// (or for buffers that are not scaled) the helper takes the one sample the game asked for, so the
// native picture is unchanged. The console's grid is only exact when every guest texel covers k x k
// whole host texels; otherwise (fractional scales, or a size rounded up from a scale just off a whole
// number, where the grid would drift by texels across the screen) it falls back to the area helper.
//
// The bloom extract (PS 44F91200, issue #307) reads the scene with four bilinear taps on guest texel
// corners, each the average of a 2x2 block, so together they cover the 4x4 block under an output
// texel. On the upscaled scene those taps read single pixels: small bright things (rupees, eyes)
// glowed only where a tap landed. Its taps go through the console-grid helper instead, which reads
// exactly what the console's bilinear tap reads, from the pixels under those guest texels. The rest
// of the chain keeps the console's size (gfx::ProgramKind::BloomChain, target_scale in the
// renderers): its blur's taps are sparse lumps that the final bilinear upscale blends into a soft
// glow, while on an upscaled chain every lump got its own pixels and lights glowed as blocks.
//
// The decompiler declares uf_texNScale (texture pixels per guest pixel, filled from the surface's
// sx/sy by both renderers) for the units named in LatteDecompilerOptions::areaSampledTextures; the
// sample calls of those units are then rewritten here to go through the helper.
//
// Gather spacing of the sun shadow mask (issue #135). PS 68048F00 / 44D3BF00 (the address depends on
// where the game loads it) writes the shadow mask into the light buffer. For each pixel it gathers
// the 2x2 quad of the 1280x720 scene depth around it (tex0) and rebuilds view-space positions from
// those depths and three view rays its vertex shader passes in: the pixel's own (R0), one a guest
// texel further in y (R1) and one a guest texel further in x (R2). Their cross product is the
// surface normal, which sets the normal-offset bias of the shadow lookup and the softness term the
// later passes read (B, from 1 - |N.L|). On a depth buffer scaled by the internal resolution the
// gather returns texels 1/scale guest texels apart, but the rays stay one guest texel apart: the
// depth steps come out `scale` times too small for the lateral step, so every rebuilt normal leans
// towards the camera. How far |N.L| is then off depends on the angle between the view and the sun,
// so turning the camera switched the shadows between sharp and very soft at 2x/3x, with a halo
// around Link where the quad straddles his silhouette; at 1x everything matched. The fix moves the
// two offset rays to host-texel spacing (R0 + (Rn - R0) / scale), so the depths and the rays agree
// again and the normals come out as on the console, at the higher resolution.
//
// Grid of the half-size light buffer. Scenes with point lights (torches) are lit into a 640x360
// buffer next to a 640x360 copy of the depth, and every lit material reads the light back with a
// depth-aware upsample: from a uniform (2w, 2h, 1/2w, 1/2h), the screen's size for a w x h buffer,
// it puts the pixel on the buffer's grid, gathers the four depths around it and nudges one bilinear
// read of the light towards the texels whose depth matches its own. On upscaled buffers the gather
// returns texels a fraction of a grid cell apart while the grid stays the console's, so the light
// along silhouettes (a torch against the wall it lights) came out in console-sized blocks. For the
// units a shader gathers from, the renderers scale that uniform to the buffer's real size, so the
// grid is the upscaled buffer's texels (scale_gather_grid). With Full-size torchlight (on by default,
// off on Android, render::full_light) the buffer and its depth copy also get as many pixels as the screen
// (a gfx::TargetSize::Light claim by gfx::ProgramKind::PointLight, target_scale in the renderers): at half size a pixel on an object's
// edge often has no depth texel of its own and takes the light meant for the wall behind it, so with
// the flame's flicker lit objects had a blocky, flickering outline, at 1x too. Off keeps
// the console's half size.
//
// Shadow blur, depth-aware or hybrid (render::shadow_edges, off by default; Vulkan). The game softens
// the sun shadow mask (G of the 960x540 light buffer) with the Gaussian above, in place, then shrinks it to 240x135 (the
// copy 44B43800), blurs it again and enlarges it to 480x270 as the buffer's second mip level; the lit
// materials take the shadow from that level. None of it looks at depth, so a sunlit object in front of
// a shadowed wall or floor spread its "lit" a few console pixels onto it: the shadow stopped short of
// the object, with a lit border, at 1x as on the console. The mask itself also placed each pixel at
// the farthest of the four depths it gathers, so the edge pixels of every object took the shadow of the
// background behind them (a lit line along a wall's top against the sky). With the option on, the
// renderers follow which targets hold the mask and its chain (gfx::ProgramKind::SunChain) and draw every
// step a second time into a private twin of its target, the full-size steps at kShadowTwinScale of the
// scene's resolution (the smaller ones at most 4 pixels per console texel), so each pixel has its own depth
// and the shrink does not mix an object into its background. Those draws use a translation of the mask of
// their own, which uses each pixel's own depth and writes a depth key into A (detail::shadow_key; every twin
// draw writes A; the game's draw keeps the game's mask), and get a negative tex0 scale, with which the
// Gaussian weighs every sample by how close its key is to the pixel's own surface (rewrite_edge_blur). Each
// of the game's targets then takes its twin's shadow (G, B) once, from its last step; their size, ambient
// occlusion (R) and A stay as the game drew them. Hybrid (render::shadow_rims) makes the blur one-sided: an
// object's edge still takes the light or shadow of the background behind it, close to the game's blur, but
// the background takes nothing from the object. Off, or wherever else these programs run, the scale stays
// positive and the original sums are used.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <utility>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gfx::area_sample {

// The shadow twins of the chain's full-size steps (the mask and its Gaussian) at this fraction of the scene's
// resolution: 3 twin pixels to 4 scene pixels, 0.75 being exact in binary (shadow_key's mapping relies on it).
inline constexpr float kShadowTwinScale = 0.75f;

// Cemu's program hash (graphic_pack_hash.h): the program's words, wherever it was loaded.
inline uint64_t program_hash(const void* bytes, uint32_t size) {
    uint64_t a = 0, b = 0;
    for (uint32_t i = 0; i < size / 4; i++) {
        uint32_t word;
        std::memcpy(&word, static_cast<const uint8_t*>(bytes) + i * 4, 4);
        a = std::rotl(a + word, 3);
        b = std::rotr(b ^ word, 7);
    }
    return a + b;
}

// What a pixel shader needs on upscaled render targets: the texture units whose uf_texNScale the
// decompiler must declare (bit n = unit n) and how its source is rewritten.
enum class Fix : uint8_t { None, GuestTaps, GuestTapsLevel0, GatherRays, AoContact };
struct Program {
    uint32_t units = 0;
    Fix fix = Fix::None;
};
struct KnownProgram {
    uint32_t size;
    uint64_t hash;
    Program program;
};
inline constexpr KnownProgram kPrograms[] = {
    {448, 0x51a7ccdf69184627ull, {1u, Fix::GuestTapsLevel0}},  // PS 44B3AB00, horizontal Gaussian
    {448, 0x16285301a96cbf8dull, {1u, Fix::GuestTapsLevel0}},  // PS 44B39A00, vertical Gaussian
    {656, 0x3a8d0f3808f1501bull, {3u, Fix::GuestTaps}},        // PS 44F91200, bloom extract
    {2112, 0x62ae9ab4cb625546ull, {1u, Fix::GatherRays}},      // sun shadow mask
    {1584, 0xc2cae30e906b6255ull, {0u, Fix::AoContact}},       // SSAO occlusion pass (PS 44BDFD00)
};
inline Program pixel_program_for(uint32_t size, uint64_t hash) {
    for (const KnownProgram& known : kPrograms)
        if (known.size == size && known.hash == hash) return known.program;
    return {};
}
// Hashes only programs of a size in the table.
inline Program pixel_program(const void* bytes, uint32_t size) {
    if (!bytes) return {};
    for (const KnownProgram& known : kPrograms)
        if (known.size == size) return pixel_program_for(size, program_hash(bytes, size));
    return {};
}

// Whether an upscaled w x h texture, sx x sy host texels per guest texel, takes the console's grid:
// k x k whole host texels under every guest texel, exactly. The same test is in the shader helpers
// below; other sizes take the area helper, and scale 1 the game's own sample.
inline bool on_console_grid(uint32_t w, uint32_t h, float sx, float sy) {
    const float kx = std::floor(sx + 0.5f), ky = std::floor(sy + 0.5f);
    if (kx <= 1.0f && ky <= 1.0f) return false;
    return std::round(float(w) / sx) * kx == float(w) && std::round(float(h) / sy) * ky == float(h);
}
inline uint32_t units_for_pixel_shader(const void* bytes, uint32_t size) { return pixel_program(bytes, size).units; }

// The texture units a decompiled pixel shader (MSL or Vulkan GLSL) gathers from (bit n = unit n).
inline uint32_t gathered_units(const std::string& src, bool msl) {
    uint32_t units = 0;
    for (uint32_t unit = 0; unit < 32; unit++) {
        const std::string n = std::to_string(unit);
        if (src.find(msl ? "tex" + n + ".gather(" : "textureGather(textureUnitPS" + n + ",") != std::string::npos)
            units |= 1u << unit;
    }
    return units;
}

// The half-size light buffer's grid (see above): scales each vec4 of `uniforms` (count vec4s) that is
// (2w, 2h, 1/2w, 1/2h) for a gathered texture of guest size w x h to the texture's sx/sy texels per
// guest texel. Returns the number of vec4s scaled.
inline int scale_gather_grid(float* uniforms, size_t count, uint32_t w, uint32_t h, float sx, float sy) {
    if (!uniforms || !w || !h || (sx == 1.0f && sy == 1.0f)) return 0;
    const float gw = 2.0f * float(w), gh = 2.0f * float(h);
    int scaled = 0;
    for (size_t i = 0; i < count; i++) {
        float* v = uniforms + i * 4;
        if (v[0] != gw || v[1] != gh || v[2] * gw < 0.9999f || v[2] * gw > 1.0001f || v[3] * gh < 0.9999f ||
            v[3] * gh > 1.0001f)
            continue;
        v[0] *= sx; v[1] *= sy; v[2] /= sx; v[3] /= sy;
        scaled++;
    }
    return scaled;
}

// The shadow mask's offset view rays at host-texel spacing (see above): `scale` is the depth
// texture's pixels per guest pixel. The same formula is in the shader helpers below.
struct Ray { float x, y, z, w; };
inline Ray gather_ray(Ray centre, Ray ray, float scale_x, float scale_y) {
    if (scale_x == 1.0f && scale_y == 1.0f) return ray;
    return {centre.x + (ray.x - centre.x) / scale_x, centre.y + (ray.y - centre.y) / scale_y, ray.z, ray.w};
}

// Rewrites the sample calls of `units` in a decompiled pixel shader (MSL or Vulkan GLSL) to the
// console-grid helper (Fix::GuestTaps) or, with level0, its variant that reads level 0 directly
// (Fix::GuestTapsLevel0), and inserts the helpers, the area helper among them as their fallback.
// Returns the number of calls rewritten (0: source left unchanged).
inline int rewrite_area_taps(std::string& src, uint32_t units, bool msl, bool level0 = false) {
    const size_t entry = src.find(msl ? "fragment FragmentOut main0" : "void main(");
    if (!units || entry == std::string::npos) return 0;
    int count = 0;
    for (uint32_t unit = 0; unit < 32; unit++) {
        if (!(units >> unit & 1)) continue;
        const std::string n = std::to_string(unit);
        const std::string from = msl ? "tex" + n + ".sample(samplr" + n + ", " : "texture(textureUnitPS" + n + ", ";
        const std::string fn = msl ? (level0 ? "wwhd_guest_sample_level0(" : "wwhd_guest_sample(")
                                   : (level0 ? "wwhdGuestSampleLevel0(" : "wwhdGuestSample(");
        const std::string to = msl ? fn + "tex" + n + ", samplr" + n + ", supportBuffer.tex" + n + "Scale, "
                                   : fn + "textureUnitPS" + n + ", uf_tex" + n + "Scale, ";
        int calls = 0;
        for (size_t at = src.find(from); at != std::string::npos; at = src.find(from, at + to.size())) {
            src.replace(at, from.size(), to);
            calls++;
        }
        // Metal's bias() can't be read back as a number, so the helpers take the support buffer's
        // float (as in GLSL), which the sample calls of this unit wrap in bias()
        const std::string lodBias = "supportBuffer.tex" + n + "LodBias", wrapped = "bias(" + lodBias + ")";
        if (msl && calls)
            for (size_t at = src.find(wrapped); at != std::string::npos; at = src.find(wrapped, at))
                src.replace(at, wrapped.size(), lodBias);
        count += calls;
    }
    if (!count) return 0;
    static const char* const kMsl =
        "// area-sampled tap for upscaled render targets (runtime/src/gfx/area_sample.h)\n"
        "static float4 wwhd_area_sample(texture2d<float> t, sampler s, float2 scale, float2 uv) {\n"
        "    float2 k = ceil(scale - 0.001);\n"
        "    if (k.x <= 1.0 && k.y <= 1.0) return t.sample(s, uv);\n"
        "    float2 step = scale / (float2(t.get_width(), t.get_height()) * k);\n"
        "    float4 sum = float4(0.0);\n"
        "    for (float j = 0.5; j < k.y; j += 1.0)\n"
        "        for (float i = 0.5; i < k.x; i += 1.0) sum += t.sample(s, uv + (float2(i, j) - 0.5 * k) * step);\n"
        "    return sum / (k.x * k.y);\n"
        "}\n"
        "// with the sampler's LOD bias (runtime/src/gfx/sampler_lod_bias.h)\n"
        "static float4 wwhd_area_sample(texture2d<float> t, sampler s, float2 scale, float2 uv, float lodBias) {\n"
        "    float2 k = ceil(scale - 0.001);\n"
        "    if (k.x <= 1.0 && k.y <= 1.0) return t.sample(s, uv, bias(lodBias));\n"
        "    float2 step = scale / (float2(t.get_width(), t.get_height()) * k);\n"
        "    float4 sum = float4(0.0);\n"
        "    for (float j = 0.5; j < k.y; j += 1.0)\n"
        "        for (float i = 0.5; i < k.x; i += 1.0) sum += t.sample(s, uv + (float2(i, j) - 0.5 * k) * step, bias(lodBias));\n"
        "    return sum / (k.x * k.y);\n"
        "}\n"
        "// a bilinear tap on the console's texel grid, read from a texture k (whole) times larger per axis:\n"
        "// per axis the two console texels around uv cover 2k host texels weighted (1-f)/k and f/k, fetched\n"
        "// in pairs with one bilinear sample each (runtime/src/gfx/area_sample.h)\n"
        "#define WWHD_GUEST_SAMPLE(FETCH)                                                                        \\\n"
        "    float2 k = floor(scale + 0.5);                                                                     \\\n"
        "    float2 host = float2(t.get_width(), t.get_height());                                               \\\n"
        "    float2 g = uv * host / k - 0.5;                                                                    \\\n"
        "    float2 i0 = floor(g);                                                                              \\\n"
        "    float2 f = g - i0;                                                                                 \\\n"
        "    float4 sum = float4(0.0);                                                                          \\\n"
        "    for (float m = 0.0; m < k.y; m += 1.0) {                                                           \\\n"
        "        float2 wy = float2(2.0 * m < k.y ? 1.0 - f.y : f.y, 2.0 * m + 1.0 < k.y ? 1.0 - f.y : f.y);    \\\n"
        "        float y = i0.y * k.y + 2.0 * m + 0.5 + wy.y / max(wy.x + wy.y, 1e-6);                         \\\n"
        "        for (float n = 0.0; n < k.x; n += 1.0) {                                                       \\\n"
        "            float2 wx = float2(2.0 * n < k.x ? 1.0 - f.x : f.x, 2.0 * n + 1.0 < k.x ? 1.0 - f.x : f.x);\\\n"
        "            float x = i0.x * k.x + 2.0 * n + 0.5 + wx.y / max(wx.x + wx.y, 1e-6);                     \\\n"
        "            sum += (wx.x + wx.y) * (wy.x + wy.y) * FETCH(float2(x, y) / host);                        \\\n"
        "        }                                                                                              \\\n"
        "    }                                                                                                  \\\n"
        "    return sum / (k.x * k.y);\n"
        "static float4 wwhd_guest_sample(texture2d<float> t, sampler s, float2 scale, float2 uv) {\n"
        "    float2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return t.sample(s, uv);\n"
        "    float2 size = float2(t.get_width(), t.get_height());  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(round(size / scale) * r != size)) return wwhd_area_sample(t, s, scale, uv);\n"
        "    float2 dx = dfdx(uv), dy = dfdy(uv);  // the tap's own footprint: the fetch positions jump between console texels\n"
        "#define WWHD_FETCH(p) t.sample(s, p, gradient2d(dx, dy))\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n"
        "static float4 wwhd_guest_sample(texture2d<float> t, sampler s, float2 scale, float2 uv, float lodBias) {\n"
        "    float2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return t.sample(s, uv, bias(lodBias));\n"
        "    float2 size = float2(t.get_width(), t.get_height());  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(round(size / scale) * r != size)) return wwhd_area_sample(t, s, scale, uv, lodBias);\n"
        "    float2 dx = dfdx(uv) * exp2(lodBias), dy = dfdy(uv) * exp2(lodBias);\n"
        "#define WWHD_FETCH(p) t.sample(s, p, gradient2d(dx, dy))\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n"
        "// the console-grid tap reading level 0 directly, for one-level textures with no LOD bias to apply\n"
        "// (runtime/src/gfx/area_sample.h)\n"
        "static float4 wwhd_guest_sample_level0(texture2d<float> t, sampler s, float2 scale, float2 uv) {\n"
        "    float2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return t.sample(s, uv);\n"
        "    float2 size = float2(t.get_width(), t.get_height());  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(round(size / scale) * r != size)) return wwhd_area_sample(t, s, scale, uv);\n"
        "#define WWHD_FETCH(p) t.sample(s, p, level(0.0))\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n"
        "static float4 wwhd_guest_sample_level0(texture2d<float> t, sampler s, float2 scale, float2 uv, float lodBias) {\n"
        "    float2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return t.sample(s, uv, bias(lodBias));\n"
        "    float2 size = float2(t.get_width(), t.get_height());  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(round(size / scale) * r != size)) return wwhd_area_sample(t, s, scale, uv, lodBias);\n"
        "#define WWHD_FETCH(p) t.sample(s, p, level(0.0))\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n";
    static const char* const kGlsl =
        "// area-sampled tap for upscaled render targets (runtime/src/gfx/area_sample.h)\n"
        "vec4 wwhdAreaSample(sampler2D t, vec2 scale, vec2 uv) {\n"
        "    vec2 k = ceil(scale - 0.001);\n"
        "    if (k.x <= 1.0 && k.y <= 1.0) return texture(t, uv);\n"
        "    vec2 step = scale / (vec2(textureSize(t, 0)) * k);\n"
        "    vec4 sum = vec4(0.0);\n"
        "    for (float j = 0.5; j < k.y; j += 1.0)\n"
        "        for (float i = 0.5; i < k.x; i += 1.0) sum += texture(t, uv + (vec2(i, j) - 0.5 * k) * step);\n"
        "    return sum / (k.x * k.y);\n"
        "}\n"
        "// with the sampler's LOD bias (runtime/src/gfx/sampler_lod_bias.h)\n"
        "vec4 wwhdAreaSample(sampler2D t, vec2 scale, vec2 uv, float lodBias) {\n"
        "    vec2 k = ceil(scale - 0.001);\n"
        "    if (k.x <= 1.0 && k.y <= 1.0) return texture(t, uv, lodBias);\n"
        "    vec2 step = scale / (vec2(textureSize(t, 0)) * k);\n"
        "    vec4 sum = vec4(0.0);\n"
        "    for (float j = 0.5; j < k.y; j += 1.0)\n"
        "        for (float i = 0.5; i < k.x; i += 1.0) sum += texture(t, uv + (vec2(i, j) - 0.5 * k) * step, lodBias);\n"
        "    return sum / (k.x * k.y);\n"
        "}\n"
        "// a bilinear tap on the console's texel grid, read from a texture k (whole) times larger per axis:\n"
        "// per axis the two console texels around uv cover 2k host texels weighted (1-f)/k and f/k, fetched\n"
        "// in pairs with one bilinear sample each (runtime/src/gfx/area_sample.h)\n"
        "#define WWHD_GUEST_SAMPLE(FETCH)                                                                        \\\n"
        "    vec2 k = floor(scale + 0.5);                                                                       \\\n"
        "    vec2 host = vec2(textureSize(t, 0));                                                               \\\n"
        "    vec2 g = uv * host / k - 0.5;                                                                      \\\n"
        "    vec2 i0 = floor(g);                                                                                \\\n"
        "    vec2 f = g - i0;                                                                                   \\\n"
        "    vec4 sum = vec4(0.0);                                                                              \\\n"
        "    for (float m = 0.0; m < k.y; m += 1.0) {                                                           \\\n"
        "        vec2 wy = vec2(2.0 * m < k.y ? 1.0 - f.y : f.y, 2.0 * m + 1.0 < k.y ? 1.0 - f.y : f.y);        \\\n"
        "        float y = i0.y * k.y + 2.0 * m + 0.5 + wy.y / max(wy.x + wy.y, 1e-6);                         \\\n"
        "        for (float n = 0.0; n < k.x; n += 1.0) {                                                       \\\n"
        "            vec2 wx = vec2(2.0 * n < k.x ? 1.0 - f.x : f.x, 2.0 * n + 1.0 < k.x ? 1.0 - f.x : f.x);    \\\n"
        "            float x = i0.x * k.x + 2.0 * n + 0.5 + wx.y / max(wx.x + wx.y, 1e-6);                     \\\n"
        "            sum += (wx.x + wx.y) * (wy.x + wy.y) * FETCH(vec2(x, y) / host);                          \\\n"
        "        }                                                                                              \\\n"
        "    }                                                                                                  \\\n"
        "    return sum / (k.x * k.y);\n"
        "vec4 wwhdGuestSample(sampler2D t, vec2 scale, vec2 uv) {\n"
        "    vec2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return texture(t, uv);\n"
        "    vec2 size = vec2(textureSize(t, 0));  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(notEqual(round(size / scale) * r, size))) return wwhdAreaSample(t, scale, uv);\n"
        "    vec2 dx = dFdx(uv), dy = dFdy(uv);  // the tap's own footprint: the fetch positions jump between console texels\n"
        "#define WWHD_FETCH(p) textureGrad(t, p, dx, dy)\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n"
        "vec4 wwhdGuestSample(sampler2D t, vec2 scale, vec2 uv, float lodBias) {\n"
        "    vec2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return texture(t, uv, lodBias);\n"
        "    vec2 size = vec2(textureSize(t, 0));  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(notEqual(round(size / scale) * r, size))) return wwhdAreaSample(t, scale, uv, lodBias);\n"
        "    vec2 dx = dFdx(uv) * exp2(lodBias), dy = dFdy(uv) * exp2(lodBias);\n"
        "#define WWHD_FETCH(p) textureGrad(t, p, dx, dy)\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n"
        "// the console-grid tap reading level 0 directly, for one-level textures with no LOD bias to apply\n"
        "// (runtime/src/gfx/area_sample.h)\n"
        "vec4 wwhdGuestSampleLevel0(sampler2D t, vec2 scale, vec2 uv) {\n"
        "    vec2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return texture(t, uv);\n"
        "    vec2 size = vec2(textureSize(t, 0));  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(notEqual(round(size / scale) * r, size))) return wwhdAreaSample(t, scale, uv);\n"
        "#define WWHD_FETCH(p) textureLod(t, p, 0.0)\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n"
        "vec4 wwhdGuestSampleLevel0(sampler2D t, vec2 scale, vec2 uv, float lodBias) {\n"
        "    vec2 r = floor(scale + 0.5);\n"
        "    if (r.x <= 1.0 && r.y <= 1.0) return texture(t, uv, lodBias);\n"
        "    vec2 size = vec2(textureSize(t, 0));  // k x k whole host texels per guest texel, exactly\n"
        "    if (any(notEqual(round(size / scale) * r, size))) return wwhdAreaSample(t, scale, uv, lodBias);\n"
        "#define WWHD_FETCH(p) textureLod(t, p, 0.0)\n"
        "    WWHD_GUEST_SAMPLE(WWHD_FETCH)\n"
        "#undef WWHD_FETCH\n"
        "}\n";
    src.insert(src.find(msl ? "fragment FragmentOut main0" : "void main("), msl ? kMsl : kGlsl);
    return count;
}

namespace detail {
// the varying that the line "R<reg>i = ..." (or R<reg>f) in main reads: its position and name
inline bool find_varying(const std::string& src, size_t entry, int reg, bool msl, size_t& at, std::string& name) {
    const std::string r = "\nR" + std::to_string(reg);
    for (const char* type : {"i = ", "f = "}) {
        size_t line = src.find(r + type, entry);
        if (line == std::string::npos) continue;
        size_t end = src.find(';', line);
        size_t v = src.find(msl ? "in.passParameterSem" : "passParameterSem", line);
        if (end == std::string::npos || v == std::string::npos || v > end) return false;
        size_t e = src.find_first_not_of("0123456789", v + (msl ? 19 : 16));
        if (e == std::string::npos || e > end || e == v + (msl ? 19 : 16)) return false;
        at = v;
        name = src.substr(v, e - v);
        return true;
    }
    return false;
}

// "passPixelColor0 = <value>;" as decompiled, plain or in the NaN guard's wwhd_finite() (LatteDecompiler.h
// finiteColorOutputs): its position and length, and whether the guard wraps it
struct ColourOutput {
    size_t at = std::string::npos, size = 0;
    bool finite = false;
};
inline ColourOutput find_colour_output(const std::string& src, const std::string& value) {
    const std::string plain = "passPixelColor0 = " + value + ";", guarded = "passPixelColor0 = wwhd_finite(" + value + ");";
    if (size_t at = src.find(plain); at != std::string::npos) return {at, plain.size(), false};
    if (size_t at = src.find(guarded); at != std::string::npos) return {at, guarded.size(), true};
    return {};
}
// the replacement export, guarded as the one it replaces
inline std::string colour_output(const std::string& value, bool finite) {
    return "passPixelColor0 = " + (finite ? "wwhd_finite(" + value + ")" : value) + ";";
}

// Depth-aware shadow softening (render::shadow_edges): in the twins' own translation of the mask
// (rewrite_gather_rays with twin; the game's draw keeps the game's mask, unchanged), the shadow mask
// places each pixel at its own depth (the depth texel under it: the renderers give the mask the scene's
// size) instead of the farthest of the four depths it gathers, which put the edge pixels of every
// object on the background behind them (a lit line along a wall's top against the sky). Its normal,
// N = cross(P2 - P0, P1 - P0) over three of the gathered depths (P1, P2 along the rays R1, R2), mixed an
// object's depth into the background's beside it. N sets both the normal offset of the shadow lookup and
// B, (1 - |N.L|)^p, a grazing-light term the materials read, so the background pixels along a silhouette
// could come out lit (a thin lit ring on the ground around Link seen from above). With the option on,
// the normal is rebuilt from the pixel's own depth and its neighbours along the same two directions,
// each edge from the side whose depth matches (the forward one, as the game, unless it is the
// discontinuity). The mask also writes a depth key into its twin: log2 of that view distance,
// (log2(d) + 4) / 24, at 16 bits: its 8-bit steps (1/10 of an octave each, 7% of the distance) in A, the
// fraction of a step in R (the twins' R is never merged into the game's). At 8 bits an object standing on
// the ground and the ground just behind its outline often fell in neighbouring steps, a whole step apart
// however close they were (Link's boots, which then lit a strip of the shadowed sand behind them).
// The view distance is rebuilt as the mask itself does: -c0.x / (1 - z c0.y).
// The twin of the mask has kShadowTwinScale of a scene pixel per scene pixel (the renderers' shadow_twin), so each
// of its pixels takes its depth from one scene pixel. Positions divide by the scale (0.75 is exact), as the
// renderers' mapping does: a product with its rounded inverse put some pixels a scene pixel off, across an outline
// from the depth the full-resolution read matches them by.
inline const std::string& twin_scale() {
    static const std::string scale = std::to_string(kShadowTwinScale);
    return scale;
}
inline bool shadow_key(std::string& src) {
    const size_t entry = src.find("void main(");
    const std::string farthest = "R2i.z = floatBitsToInt(mul_nonIEEE1(intBitsToFloat(backupReg1i), -(intBitsToFloat(uf_remappedPS[0].x))));";
    const std::string normal = "R126i.z = floatBitsToInt(mul_nonIEEE(intBitsToFloat(R126i.z), intBitsToFloat(PS0i)));";
    const ColourOutput out = find_colour_output(src, "vec4(intBitsToFloat(R4i.x), intBitsToFloat(R4i.y), intBitsToFloat(R4i.z), "
                                                     "intBitsToFloat(R4i.x))");
    const size_t f = src.find(farthest), n = src.find(normal), ex = out.at;
    if (entry == std::string::npos || f == std::string::npos || ex == std::string::npos || ex < f) return false;
    const bool ownNormal = n != std::string::npos && n > f && n < ex;
    // the later places first, so the earlier positions stay valid
    src.replace(ex, out.size,
                "vec2 wwhdKey = wwhdShadowKey(intBitsToFloat(R2i.z));\n" +
                    colour_output("vec4(wwhdKey.x, intBitsToFloat(R4i.y), intBitsToFloat(R4i.z), wwhdKey.y)", out.finite));
    if (ownNormal)  // the normalized N is (R127i.x, R127i.y, R126i.z) after this line
        src.insert(n + normal.size(),
                   "\n{\n"
                   "vec3 wwhdN = wwhdOwnNormal(textureUnitPS0, intBitsToFloat(uf_remappedPS[0].x), intBitsToFloat(uf_remappedPS[0].y), "
                   "passParameterSem0.xy, intBitsToFloat(R1i.xy), intBitsToFloat(R2i.xy), "
                   "vec3(intBitsToFloat(R127i.x), intBitsToFloat(R127i.y), intBitsToFloat(R126i.z)));\n"
                   "R127i.x = floatBitsToInt(wwhdN.x); R127i.y = floatBitsToInt(wwhdN.y); R126i.z = floatBitsToInt(wwhdN.z);\n"
                   "}");
    src.insert(f + farthest.size(),
               "\nR2i.z = floatBitsToInt(wwhdOwnDepth(textureUnitPS0, intBitsToFloat(uf_remappedPS[0].x),"
               " intBitsToFloat(uf_remappedPS[0].y)));");
    src.insert(entry,
               "// own depth, normal and depth key for the edge-aware shadow softening (runtime/src/gfx/area_sample.h)\n"
               "float wwhdViewZ(sampler2D depth, ivec2 p, float c0x, float c0y) {\n"
               "    p = clamp(p, ivec2(0), textureSize(depth, 0) - 1);\n"
               "    return (1.0 / (1.0 - texelFetch(depth, p, 0).x * c0y)) * -c0x;\n"
               "}\n"
               "float wwhdOwnDepth(sampler2D depth, float c0x, float c0y) {\n"
               "    return wwhdViewZ(depth, ivec2(gl_FragCoord.xy / " + twin_scale() + " + 0.001), c0x, c0y);\n"
               "}\n"
               "// the edge from P0 along one ray direction: forward, or backward where the forward neighbour is the\n"
               "// discontinuity (its depth twice as far from P0's as the backward one's)\n"
               "vec3 wwhdOwnEdge(sampler2D depth, ivec2 p, ivec2 o, vec2 r0, vec2 dr, float z0, float c0x, float c0y) {\n"
               "    float zf = wwhdViewZ(depth, p + o, c0x, c0y), zb = wwhdViewZ(depth, p - o, c0x, c0y);\n"
               "    vec3 p0 = vec3(r0 * z0, z0);\n"
               "    if (abs(zf - z0) > 2.0 * abs(zb - z0)) return p0 - vec3((r0 - dr) * zb, zb);\n"
               "    return vec3((r0 + dr) * zf, zf) - p0;\n"
               "}\n"
               "// N = cross(P2 - P0, P1 - P0) as the game builds it, from the pixel's own side of any silhouette\n"
               "vec3 wwhdOwnNormal(sampler2D depth, float c0x, float c0y, vec2 r0, vec2 r1, vec2 r2, vec3 game) {\n"
               // the change of the unmoved ray (the moved one, wwhdSem0, steps by a different amount per pixel)
               "    mat2 j = mat2(dFdx(passParameterSem0.xy), dFdy(passParameterSem0.xy)) * " + twin_scale() +
               ";  // the view ray's change per depth pixel\n"
               "    if (abs(determinant(j)) < 1e-20) return game;\n"
               "    mat2 ji = inverse(j);\n"
               "    ivec2 o1 = ivec2(round(ji * (r1 - r0))), o2 = ivec2(round(ji * (r2 - r0)));\n"
               "    if (o1 == ivec2(0) || o2 == ivec2(0) || o1 == o2) return game;\n"
               "    ivec2 p = ivec2(gl_FragCoord.xy / " + twin_scale() + " + 0.001);\n"
               "    float z0 = wwhdViewZ(depth, p, c0x, c0y);\n"
               "    vec3 e1 = wwhdOwnEdge(depth, p, o1, r0, j * vec2(o1), z0, c0x, c0y);\n"
               "    vec3 e2 = wwhdOwnEdge(depth, p, o2, r0, j * vec2(o2), z0, c0x, c0y);\n"
               "    vec3 n = cross(e2, e1);\n"
               "    float l = length(n);\n"
               "    return l > 1e-12 ? n / l : game;\n"
               "}\n"
               "// the depth key at 16 bits: (the fraction of a step for R, the 8-bit steps for A)\n"
               "vec2 wwhdShadowKey(float z) {\n"
               "    float k = clamp((log2(max(abs(z), 1e-6)) + 4.0) / 24.0, 0.0, 1.0) * 255.0;\n"
               "    float steps = floor(k);\n"
               "    return vec2(k - steps, steps / 255.0);\n"
               "}\n");
    // the pixel takes its depth from one scene pixel (wwhdOwnDepth): its rays (every varying) move to that pixel's
    // centre, so the position they rebuild lies on the surface that depth came from (off it, at an outline, the
    // pixel took the shadow of a point beside the object: a lit speck along a wall's top against the sky)
    const size_t open = src.find('{', src.find("void main("));
    if (open != std::string::npos) {
        std::string body = src.substr(open + 1), header =
            "\nvec2 wwhdShift = (floor(gl_FragCoord.xy / " + twin_scale() + " + 0.001) + 0.5) * " + twin_scale() +
            " - gl_FragCoord.xy;\n";
        for (int i = 0; i < 8; i++) {
            const std::string name = "passParameterSem" + std::to_string(i), moved = "wwhdSem" + std::to_string(i);
            bool used = false;
            for (size_t at = body.find(name); at != std::string::npos; at = body.find(name, at + moved.size())) {
                body.replace(at, name.size(), moved);
                used = true;
            }
            if (used)
                header += "vec4 " + moved + " = " + name + " + dFdx(" + name + ") * wwhdShift.x + dFdy(" + name +
                          ") * wwhdShift.y;\n";
        }
        src = src.substr(0, open + 1) + header + body;
    }
    return true;
}
}  // namespace detail

// The softening chain's Gaussian (44B3AB00, 44B39A00) with the tex0 scale negated: every sample of its
// three taps (one at the console's size, a footprint of up to 8x8 texels on upscaled buffers) keeps its
// weight only while its depth key (A and R, see detail::shadow_key) is within an 8-bit step of the pixel's
// own or of the pixel's surface continued to it (the key's slope from the neighbours on the side that
// is not a silhouette), falling to nothing at three steps (about 0.3 octave), so the mask of a lit
// foreground object does not spread onto the shadowed ground and walls behind it (and the reverse),
// even a wall only half as far again, while slanted ground still blurs along itself. The samples are
// whole texels: a filtered read straddling a silhouette mixes both keys into one that matches neither.
// The pixel's key passes on unchanged; the renderers let these draws write A and R (the game masks A off
// on some steps, which left the vertical passes without a key, and R off the mask, which left the key at
// 8 bits). This is the twins' translation only (rewrite with twin); the game's own is the console-grid
// taps alone (Fix::GuestTapsLevel0), as before the option, so Original runs none of it.
//
// Hybrid shadow blur (render::shadow_rims): a sample behind the pixel's surface keeps part of its weight, the
// value the renderers write into the 16 bytes of padding the decompiler puts before uf_tex0Scale
// (uf_fragCoordScaleCompatPadding, which nothing else uses; rims_offset). An object's edge then takes the
// light or shadow of the background behind it much as the game's blur gave it (the inner halo): a shaded
// rim the character materials turn into their rounded shading (a white hood stays lit where it faces the
// sun and turns blue where it curves away), or a lit edge against the sky. The background still takes
// nothing from the object in front of it: no lit border on it (the outer halo).
// Only part of the weight, because the game's background beside an object had already taken some of the
// object's light in the passes before; at full weight the rims come out wider than the game's. With no
// weight (depth-aware, or no padding) the blur keeps to the pixel's own surface both ways and objects are
// lit right up to their outline.
inline int rewrite_edge_blur(std::string& src, bool msl) {
    int count = rewrite_area_taps(src, 1u, msl, true);
    if (!count || msl) return count;
    const std::string call = "wwhdGuestSampleLevel0(textureUnitPS0, uf_tex0Scale, ";
    const detail::ColourOutput out = detail::find_colour_output(src, "vec4(R0f.x, R0f.y, R0f.z, R0f.w)");
    const size_t ex = out.at;
    int taps = 0;
    for (size_t at = src.find(call); at != std::string::npos; at = src.find(call, at + 1)) taps++;
    if (ex == std::string::npos || taps != 3) return count;  // another body: the console-grid taps only
    // the hybrid weight comes in the decompiler's padding before uf_tex0Scale (rims_offset)
    const bool padding = src.find("uniform vec4 uf_fragCoordScaleCompatPadding;") != std::string::npos;
    src.replace(ex, out.size,
                detail::colour_output(std::string("uf_tex0Scale.x < 0.0 ? wwhdEdgeBlur(textureUnitPS0, abs(uf_tex0Scale), ") +
                                          (padding ? "clamp(uf_fragCoordScaleCompatPadding.x, 0.0, 1.0)" : "0.0") +
                                          ") : vec4(R0f.x, R0f.y, R0f.z, R0f.w)",
                                      out.finite));
    int tap = 0;  // the taps in program order: the centre (weight 0.29), then the two outer ones (0.35)
    for (size_t at = src.find(call); at != std::string::npos; at = src.find(call, at + 1), tap++)
        src.replace(at, call.size(), "wwhdEdgeTap(textureUnitPS0, uf_tex0Scale, " + std::to_string(tap) + ", ");
    src.insert(src.find("void main("),
               "// edge-aware Gaussian for the shadow softening (runtime/src/gfx/area_sample.h)\n"
               "vec2 wwhdTapUv[3];\n"
               "// the edge blur reads its own texels: with the scale negated the game's tap is never used\n"
               "vec4 wwhdEdgeTap(sampler2D t, vec2 scale, int i, vec2 uv) {\n"
               "    wwhdTapUv[i] = uv;\n"
               "    if (scale.x < 0.0) return vec4(0.0);\n"
               "    return wwhdGuestSampleLevel0(t, abs(scale), uv);\n"
               "}\n"
               "// with the sampler's LOD bias (runtime/src/gfx/sampler_lod_bias.h)\n"
               "vec4 wwhdEdgeTap(sampler2D t, vec2 scale, int i, vec2 uv, float lodBias) {\n"
               "    wwhdTapUv[i] = uv;\n"
               "    if (scale.x < 0.0) return vec4(0.0);\n"
               "    return wwhdGuestSampleLevel0(t, abs(scale), uv, lodBias);\n"
               "}\n"
               "// the depth key at 16 bits (detail::shadow_key): its 8-bit steps in A, the fraction of one in R\n"
               "float wwhdKeyOf(vec4 v) {\n"
               "    return v.w + v.x / 255.0;\n"
               "}\n"
               "// the depth key's change per texel along o, from the side that continues the pixel's surface\n"
               "// (none at a ridge or a groove, where both neighbours are nearer or both farther)\n"
               "float wwhdKeySlope(sampler2D t, ivec2 p, ivec2 o, float own) {\n"
               "    ivec2 last = textureSize(t, 0) - 1;\n"
               "    float f = wwhdKeyOf(texelFetch(t, clamp(p + o, ivec2(0), last), 0)) - own;\n"
               "    float b = own - wwhdKeyOf(texelFetch(t, clamp(p - o, ivec2(0), last), 0));\n"
               "    return f * b <= 0.0 ? 0.0 : (abs(f) < abs(b) ? f : b) / float(o.x + o.y);\n"
               "}\n"
               "// one texel of the blur, weighted by how well its key continues the pixel's own surface (within a\n"
               "// 8-bit step of it, nothing from 3 steps); a texel behind that surface keeps at least the rims weight\n"
               "void wwhdEdgeAdd(sampler2D t, ivec2 q, float w, float own, vec2 slope, float rims, inout vec4 sum, inout float total) {\n"
               "    vec4 v = texelFetch(t, clamp(q, ivec2(0), textureSize(t, 0) - 1), 0);\n"
               "    float plain = wwhdKeyOf(v) - own, cont = plain - dot(slope, vec2(q - ivec2(gl_FragCoord.xy)));\n"
               "    float keep = clamp(1.5 - 127.5 * min(abs(plain), abs(cont)), 0.0, 1.0);\n"
               "    w *= plain > 0.0 && cont > 0.0 ? max(keep, rims) : keep;\n"
               "    sum += v * w;\n"
               "    total += w;\n"
               "}\n"
               "vec4 wwhdEdgeBlur(sampler2D t, vec2 scale, float rims) {\n"
               "    ivec2 p = ivec2(gl_FragCoord.xy);\n"
               "    vec4 own = texelFetch(t, p, 0);\n"
               "    float key = wwhdKeyOf(own);\n"
               "    vec2 size = vec2(textureSize(t, 0));\n"
               "    vec2 k = min(ceil(scale - 0.001), vec2(8.0));\n"
               "    vec2 step = scale / (size * k);\n"
               "    int reach = int(clamp(k.x, 2.0, 8.0));\n"
               "    vec2 slope = vec2(wwhdKeySlope(t, p, ivec2(reach, 0), key), wwhdKeySlope(t, p, ivec2(0, reach), key));\n"
               "    const float tapWeight[3] = float[3](0.29411766, 0.3529412, 0.3529412);\n"
               "    vec4 sum = vec4(0.0);\n"
               "    float total = 0.0;\n"
               "    // whole texels: a filtered read between an object and the background behind it would mix both\n"
               "    // keys into one that matches neither, and bring the object's shadow along\n"
               "    for (int i = 0; i < 3; i++)\n"
               "        for (float y = 0.5; y < k.y; y += 1.0)\n"
               "            for (float x = 0.5; x < k.x; x += 1.0) {\n"
               "                vec2 f = (wwhdTapUv[i] + (vec2(x, y) - 0.5 * k) * step) * size - 0.5;\n"
               "                if (k.x * k.y > 1.0) {  // at least a sample per texel\n"
               "                    wwhdEdgeAdd(t, ivec2(floor(f + 0.5)), tapWeight[i], key, slope, rims, sum, total);\n"
               "                } else {  // the console's spacing: the bilinear tap, texel by texel\n"
               "                    ivec2 q = ivec2(floor(f));\n"
               "                    vec2 a = f - floor(f);\n"
               "                    wwhdEdgeAdd(t, q, tapWeight[i] * (1.0 - a.x) * (1.0 - a.y), key, slope, rims, sum, total);\n"
               "                    wwhdEdgeAdd(t, q + ivec2(1, 0), tapWeight[i] * a.x * (1.0 - a.y), key, slope, rims, sum, total);\n"
               "                    wwhdEdgeAdd(t, q + ivec2(0, 1), tapWeight[i] * (1.0 - a.x) * a.y, key, slope, rims, sum, total);\n"
               "                    wwhdEdgeAdd(t, q + ivec2(1, 1), tapWeight[i] * a.x * a.y, key, slope, rims, sum, total);\n"
               "                }\n"
               "            }\n"
               "    vec4 r = total > 1e-4 ? sum / total : own;\n"
               "    r.xw = own.xw;  // the key passes on unchanged\n"
               "    return r;\n"
               "}\n");
    return count;
}

// Rewrites the shadow mask's reads of the offset rays R1 and R2 to go through the helper (unit 0 is
// the gathered depth). twin: the translation for the twins' draws, with the depth key (detail::shadow_key).
// Returns the number of reads rewritten (0: source left unchanged).
inline int rewrite_gather_rays(std::string& src, bool msl, bool twin = false) {
    const size_t entry = src.find(msl ? "fragment FragmentOut main0" : "void main(");
    if (entry == std::string::npos) return 0;
    std::string centre, ray1, ray2;
    size_t at, at1, at2;
    if (!detail::find_varying(src, entry, 0, msl, at, centre) || !detail::find_varying(src, entry, 1, msl, at1, ray1) ||
        !detail::find_varying(src, entry, 2, msl, at2, ray2) || centre == ray1 || centre == ray2 || ray1 == ray2)
        return 0;
    // abs: the twins' draws get a negative scale (rewrite_edge_blur); leave the game's own translation untouched
    const std::string scale = msl ? "supportBuffer.tex0Scale" : (twin ? "abs(uf_tex0Scale)" : "uf_tex0Scale");
    const std::string fn = msl ? "wwhd_gather_ray(" : "wwhdGatherRay(";
    // the later read first, so the earlier position stays valid
    std::pair<size_t, std::string> reads[2] = {{at1, ray1}, {at2, ray2}};
    if (reads[0].first < reads[1].first) std::swap(reads[0], reads[1]);
    for (auto& [pos, name] : reads) src.replace(pos, name.size(), fn + centre + ", " + name + ", " + scale + ")");
    if (!msl && twin) detail::shadow_key(src);
    static const char* const kMsl =
        "// shadow-mask view ray at host-texel spacing (runtime/src/gfx/area_sample.h, issue #135)\n"
        "static float4 wwhd_gather_ray(float4 centre, float4 ray, float2 scale) {\n"
        "    if (all(scale == float2(1.0))) return ray;\n"
        "    return float4(centre.xy + (ray.xy - centre.xy) / scale, ray.zw);\n"
        "}\n";
    static const char* const kGlsl =
        "// shadow-mask view ray at host-texel spacing (runtime/src/gfx/area_sample.h, issue #135)\n"
        "vec4 wwhdGatherRay(vec4 centre, vec4 ray, vec2 scale) {\n"
        "    if (all(equal(scale, vec2(1.0)))) return ray;\n"
        "    return vec4(centre.xy + (ray.xy - centre.xy) / scale, ray.zw);\n"
        "}\n";
    src.insert(entry, msl ? kMsl : kGlsl);
    return 2;
}

// Where the renderer writes the hybrid shadow blur weight for a rewritten pixel shader (rewrite_edge_blur):
// the padding the decompiler declares just before uf_tex0Scale. -1: the shader has none.
inline int rims_offset(const std::string& glsl, int tex0ScaleOffset) {
    if (tex0ScaleOffset < 16 || glsl.find("uf_fragCoordScaleCompatPadding.x") == std::string::npos) return -1;
    if (glsl.find("uniform vec4 uf_fragCoordScaleCompatPadding;\nuniform vec2 uf_tex0Scale;") == std::string::npos &&
        glsl.find("uniform vec4 uf_fragCoordScaleCompatPadding;\r\nuniform vec2 uf_tex0Scale;") == std::string::npos)
        return -1;
    return tex0ScaleOffset - 16;
}

// Whether the twins' translation of this rewritten mask (Vulkan GLSL) gets the depth key.
inline bool shadow_keyable(const std::string& glsl) {
    std::string probe = glsl;
    return detail::shadow_key(probe);
}

// Shadow stability (Dev > Shadow stability improvements): the mask draws at 960x540 while the
// scene depth is 1280x720, so a mask pixel's center is not a depth texel center. The game takes
// one corner of the 2x2 textureGather quad (R4i.x; the other corners pair with the offset rays
// R1/R2) and feeds it to the center ray R0. The corner is up to one depth texel away from R0,
// which on grazing ground is tens of world units along the view ray (a fixed three-row/column
// pattern from the 4/3 grid ratio). The normal is built from the same mismatched corner/ray
// pairs, and the receiver/cascade depth uses the farthest of the four corners. As the camera
// moves, the world shadow edge sweeps across that screen-fixed error field and visibly waves.
//
// Fix: fetch the 3x3 depth neighborhood with exact texelFetch coordinates, interpolate the depth
// at the mask pixel's own UV for PV1iz (receiver position and cascade depth), and rebuild the
// surface normal from that center and the +u/+v one-texel samples with their exact rays. Keeps
// the game's normal-offset/softness/cascade math. Fails closed: source left unchanged when the
// mask shape differs.
inline bool rewrite_shadow_receiver(std::string& src, bool analytic = true) {
    const size_t entry = src.find("void main(");
    const size_t decl = src.find("ivec4 R4i = ivec4(0);");
    const size_t gather = src.find("textureGather(textureUnitPS0,");
    const size_t semi = gather != std::string::npos ? src.find(';', gather) : std::string::npos;
    const std::string maxLine = "PV1iz = floatBitsToInt(max(intBitsToFloat(PV0iz), intBitsToFloat(PS0i)));";
    const size_t maxAt = src.find(maxLine);
    const std::string lightAnchor = "intBitsToFloat(uf_remappedPS[4].x)";
    const size_t lightAt = src.find(lightAnchor);
    const size_t lightLine = lightAt != std::string::npos ? src.rfind('\n', lightAt) : std::string::npos;
    if (entry == std::string::npos || decl == std::string::npos || gather == std::string::npos ||
        semi == std::string::npos || maxAt == std::string::npos || lightLine == std::string::npos ||
        lightLine < entry)
        return false;
    if (lightAt < maxAt) return false;
    std::string work = src;
    // later places first, so the earlier positions stay valid
    work.insert(lightLine + 1, "\n{\n"
        "    vec3 wwhdGameN = vec3(intBitsToFloat(R127i.x), intBitsToFloat(R127i.y), intBitsToFloat(R126i.z));\n"
        "    if (wwhdReceiverValid > 0.5) {\n"
        "        vec3 wwhdN = wwhdReceiverN;\n"
        "        if (length(wwhdGameN) > 1e-9 && dot(wwhdN, wwhdGameN) < 0.0) wwhdN = -wwhdN;\n"
        "        R127i.x = floatBitsToInt(wwhdN.x);\n"
        "        R127i.y = floatBitsToInt(wwhdN.y);\n"
        "        R126i.z = floatBitsToInt(wwhdN.z);\n"
        "    }\n"
        "}\n");
    work.replace(maxAt, maxLine.size(), "PV1iz = floatBitsToInt(wwhdCenterDepth);");
    std::string capture = R"GLSL(
{
    vec2 wwhdUV = vec2(intBitsToFloat(R3i.x), intBitsToFloat(R3i.y));
    vec2 wwhdSz = vec2(textureSize(textureUnitPS0, 0));
    vec2 wwhdP = wwhdUV * wwhdSz - 0.5;
    vec2 wwhdF = wwhdP - floor(wwhdP);
    ivec2 wwhdBase = ivec2(floor(wwhdP));
    ivec2 wwhdMaxI = ivec2(wwhdSz) - 1;
    float wd00 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(0, 0), ivec2(0), wwhdMaxI), 0).x;
    float wd10 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(1, 0), ivec2(0), wwhdMaxI), 0).x;
    float wd20 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(2, 0), ivec2(0), wwhdMaxI), 0).x;
    float wd01 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(0, 1), ivec2(0), wwhdMaxI), 0).x;
    float wd11 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(1, 1), ivec2(0), wwhdMaxI), 0).x;
    float wd21 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(2, 1), ivec2(0), wwhdMaxI), 0).x;
    float wd02 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(0, 2), ivec2(0), wwhdMaxI), 0).x;
    float wd12 = texelFetch(textureUnitPS0, clamp(wwhdBase + ivec2(1, 2), ivec2(0), wwhdMaxI), 0).x;
    float wwhdDx = mix(mix(wd10, wd20, wwhdF.x), mix(wd11, wd21, wwhdF.x), wwhdF.y);
    float wwhdDy = mix(mix(wd01, wd11, wwhdF.x), mix(wd02, wd12, wwhdF.x), wwhdF.y);
    wwhdCenterDepth = mix(mix(wd00, wd10, wwhdF.x), mix(wd01, wd11, wwhdF.x), wwhdF.y);
    float wwhdC0x = intBitsToFloat(uf_remappedPS[0].x);
    float wwhdC0y = intBitsToFloat(uf_remappedPS[0].y);
    float wwhdZ0 = -wwhdC0x / (1.0 - wwhdCenterDepth * wwhdC0y);
    float wwhdZx = -wwhdC0x / (1.0 - wwhdDx * wwhdC0y);
    float wwhdZy = -wwhdC0x / (1.0 - wwhdDy * wwhdC0y);
    vec2 wwhdR0 = vec2(intBitsToFloat(R0i.x), intBitsToFloat(R0i.y));
    vec2 wwhdUvDx = dFdx(wwhdUV);
    vec2 wwhdUvDy = dFdy(wwhdUV);
    if (abs(wwhdUvDx.x) > 1e-9 && abs(wwhdUvDy.y) > 1e-9) {
        vec2 wwhdRayU = dFdx(wwhdR0) * (1.0 / wwhdSz.x) / wwhdUvDx.x;
        vec2 wwhdRayV = dFdy(wwhdR0) * (1.0 / wwhdSz.y) / wwhdUvDy.y;
        vec3 wwhdP0 = vec3(wwhdR0 * wwhdZ0, wwhdZ0);
        vec3 wwhdPu = vec3((wwhdR0 + wwhdRayU) * wwhdZx, wwhdZx);
        vec3 wwhdPv = vec3((wwhdR0 + wwhdRayV) * wwhdZy, wwhdZy);
        vec3 wwhdN = cross(wwhdPu - wwhdP0, wwhdPv - wwhdP0);
        float wwhdLen = length(wwhdN);
        if (wwhdLen > 1e-9) {
            vec3 wwhdNn = wwhdN / wwhdLen;
            wwhdReceiverN = wwhdNn;
            wwhdReceiverValid = 1.0;
)GLSL";
    if (analytic) {
        capture += R"GLSL(
            // Analytic receiver-plane world derivatives per screen pixel (NEW-1): the
            // shadow-map footprint is then continuous per pixel instead of per 2x2 quad.
            // Ray parameterization matches the receiver reconstruction above: P = ray * z.
            vec3 wwhdRay3 = vec3(wwhdR0, 1.0);
            float wwhdDen = dot(wwhdNn, wwhdRay3);
            if (abs(wwhdDen) > 1e-5) {
                vec3 wwhdRdx = vec3(dFdx(wwhdR0), 0.0);
                vec3 wwhdRdy = vec3(dFdy(wwhdR0), 0.0);
                wwhdReceiverPdX = wwhdZ0 * (wwhdRdx - wwhdRay3 * (dot(wwhdNn, wwhdRdx) / wwhdDen));
                wwhdReceiverPdY = wwhdZ0 * (wwhdRdy - wwhdRay3 * (dot(wwhdNn, wwhdRdy) / wwhdDen));
                wwhdReceiverPlane = 1.0;
            }
)GLSL";
    }
    capture += R"GLSL(
        }
    }
}
)GLSL";
    work.insert(semi + 1, capture);
    const std::string declLine = "ivec4 R4i = ivec4(0);";
    std::string decls = "\nfloat wwhdCenterDepth = 0.0; vec3 wwhdReceiverN = vec3(0.0); float wwhdReceiverValid = 0.0;";
    if (analytic)
        decls += " vec3 wwhdReceiverPdX = vec3(0.0); vec3 wwhdReceiverPdY = vec3(0.0); float wwhdReceiverPlane = 0.0;";
    work.insert(decl + declLine.size(), decls);
    src.swap(work);
    return true;
}

// Diagnostic switch (render::kShadowDiagNormalOffsetOff): remove the receiver normal-offset
// lookup shift (20 * (1 - |N.L|)^9 world units) while keeping the softness term and lookup.
inline bool rewrite_shadow_normal_offset_off(std::string& src) {
    const std::string from = "PV0ix = floatBitsToInt(20.0 * intBitsToFloat(R2i.w));";
    const size_t at = src.find(from);
    if (at == std::string::npos) return false;
    src.replace(at, from.size(), "PV0ix = 0;");
    return true;
}

// Diagnostic switch (render::kShadowDiagNoMaskBlur): the sun mask's 3-tap Gaussian (PS
// 44B3AB00 / 44B39A00) outputs its center tap unchanged (R1f is the center sample in the
// decompiled body; the two outer taps and weights are skipped by returning R1f).
inline bool rewrite_shadow_blur_off(std::string& src) {
    const std::string out = "passPixelColor0 = vec4(R0f.x, R0f.y, R0f.z, R0f.w);";
    if (src.find("R1f.xyzw = (wwhdGuestSampleLevel0") == std::string::npos) return false;
    const size_t at = src.find(out);
    if (at == std::string::npos) return false;
    src.replace(at, out.size(), "passPixelColor0 = R1f;");
    return true;
}

// P3 prefiltered middle/far shadows (docs/shadow-system-rewrite.md): replace the coarse
// (middle/far) compare kernel with one anisotropic lookup of a clear-aware 2-moment variance
// shadow map (sum z, sum z^2, coverage in RGBA32F; 512 cap) using Chebyshev visibility. Clear
// texels (depth 1.0) are excluded from the moments: the fill stores them with coverage 0, so
// normalized filtering does not wash small casters out against the empty shadow map. RGBA32F
// 1024 4-moment MSM cost ~6 ms GPU at 1024; this stays at 512. Near keeps D16 hardware compare.
// Adds a sampler2DArray wwhdSunMoments at Vulkan binding 3 (set 1; PS0=0, PS1=1, ufBlock=2),
// sampled with the receiver's analytic footprint gradients. `moment_texels` is the moment
// chain's effective resolution (capped 512). Fails closed if the generated shape is missing.
inline bool rewrite_shadow_moments(std::string& src, float moment_texels = 512.0f) {
    const std::string samplerOld = "uniform sampler2DArrayShadow textureUnitPS";
    const size_t sp = src.find(samplerOld);
    if (sp == std::string::npos) return false;
    const size_t spLineEnd = src.find('\n', sp);
    if (spLineEnd == std::string::npos) return false;
    const std::string layerUv = "    if (p.z > 0.5) p.xy *= wwhdCoarseUvRatio;";
    if (src.find(layerUv) == std::string::npos) return false;
    const std::string from = "if (p.z > 0.5) return wwhdShadowKernelCoarse(t, p, dUvX, dUvY, dwdx, dwdy);";
    const size_t at = src.find(from);
    if (at == std::string::npos) return false;
    const size_t kernel = src.find("float wwhdShadowKernel(sampler2DArrayShadow");
    if (kernel == std::string::npos) return false;
    src.replace(at, from.size(), "if (p.z > 0.5) return wwhdShadowMomentLookup(p, dUvX, dUvY, dwdx, dwdy);");
    src.replace(src.find(layerUv), layerUv.size(),
                "    // P3 moment maps are sampled at the effective layer size (no coarse UV ratio).");
    char helper[4096];
    std::snprintf(helper, sizeof helper,
        "// Variance shadow map visibility from the filtered moments (docs/shadow-system-rewrite.md)\n"
        "float wwhdMomentVisibility(vec4 b, float z) {\n"
        "    // Clear-aware 2-moment VSM: b = (sum z, sum z^2, coverage), normalized by coverage\n"
        "    float w = clamp(b.z, 0.0, 1.0);\n"
        "    if (w <= 1e-6) return 1.0;\n"
        "    float mean = b.x / max(b.z, 1e-6);\n"
        "    float m2 = b.y / max(b.z, 1e-6);\n"
        "    float var = max(m2 - mean * mean, 0.0);\n"
        "    float d = z - mean;\n"
        "    float occ = d <= 0.0 ? 1.0 : clamp(var / (var + d * d + 1e-12), 0.0, 1.0);\n"
        "    return mix(1.0, occ, w);\n"
        "}\n"
        "float wwhdShadowMomentLookup(vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy) {\n"
        "    const float texels = %.10g;\n"
        "    vec2 dx = dUvX * texels;\n"
        "    vec2 dy = dUvY * texels;\n"
        "    float A = dot(dx, dx), C = dot(dy, dy);\n"
        "    float tr = A + C;\n"
        "    float det = dx.x * dy.y - dx.y * dy.x;\n"
        "    float disc = sqrt(max(tr * tr - 4.0 * det * det, 0.0));\n"
        "    float smax = sqrt(max(0.5 * (tr + disc), 0.0));\n"
        "    float bias = wwhdShadowReceiverBias(dx, dy, dwdx, dwdy, clamp(smax, 1.0, 4.0));\n"
        "    vec4 m = textureGrad(wwhdSunMoments, vec3(p.xy, p.z - 1.0), dUvX, dUvY);\n"
        "    return wwhdMomentVisibility(m, p.w - bias);\n"
        "}\n", double(moment_texels));
    src.insert(kernel, helper);
    src.insert(spLineEnd + 1, "TEXTURE_LAYOUT(2, 1, 3) uniform sampler2DArray wwhdSunMoments;\n");
    return true;
}

// Built-in, always-on footprint-aware filter for the sun shadow mask (Default layout only; no
// player option). The game's two dithered compares are each a single 2x2 bilinear depth-compare at
// one UV; when a screen pixel's footprint on the shadow map is larger than 2 host texels (far
// receivers, grazing camera angles, moving thin casters such as grass), that single compare
// undersamples the map and staircases/boils. The port applies one fixed strength instead of
// exposing Shadow filtering levels. Coarse layers (middle/far) also get a minimum 3x3-host-texel
// box when the map is magnified (smax <= 2).
//
// Bilinear shadow PCF is a triangle kernel of radius 1 host texel, so overlapping taps must be spaced
// <= 1 texel. A mask pixel's footprint singular value s gives support width
//   W = 2 + strength * (s - 2) host texels (continuous at s = 2),
// with taps spaced d = clamp((W - 2)/(n - 1), 0, 1) texels. The fixed tap counts scale with the map
// size (8x2 at 1x/1024, 12x2 at 2x/2048) so the larger host-texel footprints of the player's
// Shadow maps option keep comparable support; near pixels (s <= 2) bypass the helper and keep the
// game's own sharp compare.
struct ShadowFilterConfig {
    int taps = 0;       // fixed taps per compare along the major footprint axis (0 = off)
    int minorTaps = 2;  // fixed rows along the minor axis when the minor footprint exceeds 2 texels
    float strength = 0; // support width = 2 + strength * (singular value - 2) host texels
};
inline ShadowFilterConfig shadow_filter_config(int map_pixels) {
    if (map_pixels >= 2048) return {12, 2, 1.25f};
    return {8, 2, 1.0f};
}
// Middle/far cascades use the same footprint kernel with a slightly stronger normal blur
// (wider support for the same tap count, capped at taps+1): they are naturally softer and it
// damps the remaining moving edge teeth while leaving the near cascade sharp.
inline constexpr float kShadowCoarseStrength = 1.5f;

// The pure footprint calculation the generated GLSL mirrors (used by area_sample_test):
// J maps one screen pixel's (x, y) delta to shadow-UV delta in host texels:
//   J = [[j00, j01], [j10, j11]].
// Returns the singular values, the major-axis unit vector in UV space (the eigenvector of J J^T), the
// support widths/spacings and the tap counts used by the generated helper.
struct ShadowFootprintPlan {
    float major, minor;       // host shadow texels per screen pixel (singular values)
    float majorX, majorY;     // unit major axis in shadow UV
    float supportMajor, supportMinor;   // actual support widths after the per-axis spacing cap, host texels
    float spacingMajor, spacingMinor;   // host-texel spacing between taps on each axis (0 = inactive)
    int lineTaps;             // 1 when major <= 2 (single compare), else config.taps
    int gridMinorTaps;        // 1 when minor <= 2 (line), else config.minorTaps
    bool grid;                // true: minor > 2, use the eigenbasis grid
};
inline ShadowFootprintPlan shadow_footprint_plan(float j00, float j01, float j10, float j11,
                                                 const ShadowFilterConfig& config) {
    const int taps = std::max(2, config.taps);
    const int minorTaps = std::max(2, config.minorTaps);
    const float strength = config.strength > 0.0f ? config.strength : 1.0f;
    const float A = j00 * j00 + j10 * j10, C = j01 * j01 + j11 * j11;
    const float tr = A + C, det = j00 * j11 - j01 * j10;
    const float disc = std::sqrt(std::max(0.0f, tr * tr - 4.0f * det * det));
    const float lmax = std::max(0.0f, 0.5f * (tr + disc));
    const float lmin = std::max(0.0f, 0.5f * (tr - disc));
    const float smax = std::sqrt(lmax), smin = std::sqrt(lmin);
    const float m00 = j00 * j00 + j01 * j01, m01 = j00 * j10 + j01 * j11, m11 = j10 * j10 + j11 * j11;
    const float v0x = m01, v0y = lmax - m00, v1x = lmax - m11, v1y = m01;
    const float l0 = v0x * v0x + v0y * v0y, l1 = v1x * v1x + v1y * v1y;
    float ax = 1.0f, ay = 0.0f;
    if (std::max(l0, l1) > 1e-12f) {
        const float x = l0 >= l1 ? v0x : v1x, y = l0 >= l1 ? v0y : v1y;
        const float inv = 1.0f / std::sqrt(x * x + y * y);
        ax = x * inv;
        ay = y * inv;
    }
    const bool active = smax > 2.0f;
    const bool grid = active && smin > 2.0f;
    const float w1 = active ? 2.0f + strength * (smax - 2.0f) : 2.0f;
    const float w2 = grid ? 2.0f + strength * (smin - 2.0f) : 2.0f;
    const auto spacing = [](float w, int n) {
        return std::clamp((w - 2.0f) / float(n - 1), 0.0f, 1.0f);
    };
    const float d1 = active ? spacing(w1, taps) : 0.0f;
    const float d2 = grid ? spacing(w2, minorTaps) : 0.0f;
    const int lineTaps = active ? taps : 1;
    const int minRows = grid ? minorTaps : 1;
    const float support1 = active ? (float(taps - 1) * d1 + 2.0f) : 2.0f;
    const float support2 = grid ? (float(minorTaps - 1) * d2 + 2.0f) : 2.0f;
    return {smax, smin, ax, ay, support1, support2, d1, d2, lineTaps, minRows, grid};
}

constexpr float kShadowCrossfadeBand = 0.10f;  // near/middle crossfade half-band as a fraction of split 1
constexpr float kShadowFarCrossfadeBand = 0.25f;  // middle/far far-side gradient width as a fraction of split 2 (2x this band beyond it)

// The sun shadow mask's lookup, footprint-aware (docs/shadow-sampling-breakdown.md 5 B0 and section 8,
// docs/shadow-far-edge-waves.md): replaces both of the game's dithered compares with wwhdShadowWide,
// which uses the receiver pixel's shadow-UV footprint from dFdx/dFdy of the undithered base UV:
//   - smax <= 2 host texels: the game's single 2x2 compare (near/magnified pixels stay sharp);
//   - otherwise support width W = 2 + strength*(smax - 2), continuous at smax = 2, with fixed taps
//     centers spaced d = clamp((W - 2)/(taps - 1), 0, 1) along the major footprint eigenvector;
//   - when smin > 2 the same kernel is repeated on minorTaps rows along the perpendicular eigenvector
//     with W2 = 2 + strength*(smin - 2); at smin = 2+ the rows collapse onto the line kernel with no
//     transition pop.
// The two 0.8/0.2 compares keep their own p.xy/weights; only the tap kernel changes. `texel` =
// 1/mapPixels, the map width and config are baked as literals. The base-UV expression is the
// decompiled mask's R127i.z/w pair; if the expected source shape is absent the shader is left
// unchanged (the game's own lookup).
//
// crossfade_fraction > 0 enables the near/middle crossfade (docs/shadow-near-middle-implementation.md):
// around the first split (the smallest of the three thresholds in uf_remappedPS[1..3].x;
// the mask counts them, so their order is not fixed) the pixel blends the near and middle lookup results over
// +/- fraction*split, with the same normalized-UV dither offsets in both cascades. Both base-UV
// projections and their dFdx/dFdy pairs are computed unconditionally (derivatives in the per-pixel
// blend branch would be undefined), and the alternate samples use wwhdShadowWideD. The existing tail
// computes 0.8*R3i.x + 0.2*R0i.x + farFade, so both R3i.x and R0i.x receive the mixed value.
// The rewrite fails closed: any missing expected mask shape leaves src unchanged.
// coarse_config / coarse_uv_ratio: near-only 2x resolution renders middle/far into a
// lower-left sub-rect of the allocated shadow image. Their lookup UV is scaled by
// coarse_uv_ratio (basePixels / allocationPixels), their filter config is coarse_config
// (built from the effective base map width) and their footprint uses the effective base map
// width; the near layer keeps the full allocation and `config`.
// receiver_bias: add the receiver-plane depth bias (slope of the receiver's shadow-space depth
// across the tap footprint) to the comparison, so a lit receiver is not self-shadowed by the
// neighbouring texels the filter samples even when the caster polygon offset is small. Applies
// to all layers (including far now that Consistent shadow detail gives it world casters and a
// reduced near-reference caster bias; without it far surfaces self-shadow / acne).
// far_crossfade_fraction > 0 adds the middle/far crossfade (docs/shadow-middle-far-handoff.md):
// the far layer (2) blends from the middle map (1) just past the second split (the median of
// uf_remappedPS[1..3].x) to the far map over 2 * fraction * split. Middle-side pixels (< split)
// stay on the middle map, so a middle-cascade world shadow below the far split does not fade
// with view depth (which would slide along a wall as the camera moves); where the middle
// alternate projection is outside its crop/depth range the far layer keeps the far map result.
//
// DISABLED in the shipped shader (shaders_dk passes 0.0f): blending the middle and far maps by
// view depth is only safe when both maps contain the same casters, crop and bias. The far
// cascade is models-only and each cascade culls its own band, so the crossfade slid shadows
// along cliff walls as camera distance changed and made far actor shadows vanish near the
// split (docs/shadow-middle-far-handoff.md section 6). Re-enable only after the far cascade is
// aligned with middle in content/crop/bias.
inline int rewrite_shadow_area(std::string& src, float texel, const ShadowFilterConfig& config,
                               float crossfade_fraction = 0.0f, bool coarse_box = true,
                               const ShadowFilterConfig& coarse_config = {}, float coarse_uv_ratio = 1.0f,
                               bool receiver_bias = true, float far_crossfade_fraction = 0.0f,
                               bool fixed_axis = true, bool per_tap_bias = true) {
    if (config.taps < 2 || config.minorTaps < 2 || !(config.strength > 0.0f)) return 0;
    if (!(crossfade_fraction >= 0.0f) || !std::isfinite(crossfade_fraction) || crossfade_fraction > 0.5f) return 0;
    if (!(far_crossfade_fraction >= 0.0f) || !std::isfinite(far_crossfade_fraction) || far_crossfade_fraction > 0.5f)
        return 0;
    const ShadowFilterConfig ccfg = (coarse_config.taps >= 2 && coarse_config.minorTaps >= 2 &&
                                     coarse_config.strength > 0.0f)
                                        ? coarse_config
                                        : config;
    const float ratio = (coarse_uv_ratio > 0.0f && std::isfinite(coarse_uv_ratio) && coarse_uv_ratio <= 1.0f)
                            ? coarse_uv_ratio
                            : 1.0f;
    const int taps = std::min(config.taps, 64);
    const int minorTaps = std::min(config.minorTaps, 64);
    const int coarseTaps = std::min(ccfg.taps, 64);
    const int coarseMinorTaps = std::min(ccfg.minorTaps, 64);
    const std::string decl = "uniform sampler2DArrayShadow textureUnitPS";
    const size_t at = src.find(decl);
    if (at == std::string::npos) return 0;
    size_t end = at + decl.size();
    while (end < src.size() && src[end] >= '0' && src[end] <= '9') end++;
    if (end == at + decl.size()) return 0;
    const std::string unit = src.substr(at + decl.size(), end - at - decl.size());
    if (src.find("intBitsToFloat(R127i.z)") == std::string::npos ||
        src.find("intBitsToFloat(R127i.w)") == std::string::npos)
        return 0;
    const size_t entry = src.find("void main(");
    if (entry == std::string::npos) return 0;
    // NEW-1: the receiver rewrite exposes analytic receiver-plane screen derivatives; use them
    // for the shadow-UV footprint when present (stability on) and fall back to GPU derivatives.
    const bool analytic = src.find("wwhdReceiverPdX") != std::string::npos &&
                          src.find("wwhdReceiverPdY") != std::string::npos &&
                          src.find("wwhdReceiverPlane") != std::string::npos;
    // Grazing footprints are anisotropic and often diagonal in shadow-map UV: align the wide
    // kernel with the footprint's major eigen-axis. The fixed map-axis grid under-sampled
    // diagonal footprints (its 4x4 taps span only 5 texels, moving teeth followed the edge);
    // keep fixed boxes for small footprints below, but the wide kernel must follow smax/smin.
    (void)fixed_axis;
    const bool fixed_kernel = false;
    const bool per_tap = coarse_box && receiver_bias && per_tap_bias;
    const std::string from = "texture(textureUnitPS" + unit + ", vec4(";
    // Both the normal-offset form (20.0 * normal shadow term) and the normal-offset-removed variant
    // (PV0ix = 0) reach the same two texture calls; the shape check only needs the mask's base UV.
    if (src.find("floatBitsToInt(20.0 * intBitsToFloat(") == std::string::npos &&
        src.find("PV0ix = 0;") == std::string::npos)
        return 0;
    struct Hit {
        size_t pos, close;
    };
    std::vector<Hit> hits;
    for (size_t p = src.find(from); p != std::string::npos; p = src.find(from, p + 1)) {
        const size_t open = p + std::strlen("texture");
        if (open >= src.size() || src[open] != '(') return 0;
        int depth = 1;
        size_t q = open + 1;
        for (; q < src.size(); q++) {
            if (src[q] == '(') depth++;
            else if (src[q] == ')' && --depth == 0) break;
        }
        if (q >= src.size()) return 0;
        hits.push_back({p, q});
    }
    if (hits.size() != 2) return 0;
    const char* baseUv = "vec2(intBitsToFloat(R127i.z), intBitsToFloat(R127i.w))";
    const bool nearCrossfade = crossfade_fraction > 0.0f;
    const bool farCrossfade = far_crossfade_fraction > 0.0f;
    const bool crossfade = nearCrossfade || farCrossfade;
    struct Stmt {
        size_t start = 0, end = 0;
        std::string args, q;
    };
    Stmt st[2];
    const std::string unitPrefix = "textureUnitPS" + unit + ", ";
    auto trim_copy = [](const std::string& v) {
        size_t a = 0, b = v.size();
        while (a < b && (v[a] == ' ' || v[a] == '\t' || v[a] == '\r' || v[a] == '\n')) a++;
        while (b > a && (v[b - 1] == ' ' || v[b - 1] == '\t' || v[b - 1] == '\r' || v[b - 1] == '\n')) b--;
        return v.substr(a, b - a);
    };
    for (int i = 0; i < 2; i++) {
        const Hit& h = hits[i];
        const size_t open = h.pos + std::strlen("texture");
        st[i].args = src.substr(open + 1, h.close - open - 1);
        st[i].q = "";
        if (crossfade) {
            const size_t lineStart = src.rfind('\n', h.pos);
            st[i].start = lineStart == std::string::npos ? 0 : lineStart + 1;
            const size_t semicolon = src.find(';', h.close);
            if (semicolon == std::string::npos) return 0;
            st[i].end = semicolon + 1;
            const std::string head = trim_copy(src.substr(st[i].start, h.pos - st[i].start));
            const std::string tail = trim_copy(src.substr(h.close + 1, st[i].end - h.close - 1));
            const char* expected = i == 0 ? "R3i.x = floatBitsToInt(" : "R0i.x = floatBitsToInt(";
            if (head != expected || tail != ");") return 0;
            if (st[i].args.rfind(unitPrefix, 0) != 0) return 0;
            st[i].q = st[i].args.substr(unitPrefix.size());
            if (st[i].q.rfind("vec4(", 0) != 0) return 0;
        }
    }
    size_t markerPos = std::string::npos, mainBrace = std::string::npos;
    if (crossfade) {
        if (hits[0].pos >= hits[1].pos || st[0].end > st[1].start) return 0;
        markerPos = src.find("predResult = (intBitsToFloat(R0i.w) == 0.0);");
        mainBrace = src.find('{', entry);
        if (markerPos == std::string::npos || mainBrace == std::string::npos) return 0;
    }

    char texelLit[32], pixelsLit[32], coarsePixelsLit[32], ratioLit[32], strengthLit[32], coarseStrengthLit[32],
        crossLit[32], farCrossLit[32];
    const float mapPixels = texel > 0.0f ? 1.0f / texel : 1024.0f;
    std::snprintf(texelLit, sizeof texelLit, "%.10g", double(texel > 0.0f ? texel : 1.0f / 1024.0f));
    std::snprintf(pixelsLit, sizeof pixelsLit, "%.10g", double(mapPixels));
    std::snprintf(coarsePixelsLit, sizeof coarsePixelsLit, "%.10g", double(mapPixels * ratio));
    std::snprintf(ratioLit, sizeof ratioLit, "%.10g", double(ratio));
    std::snprintf(strengthLit, sizeof strengthLit, "%.2f", double(config.strength));
    std::snprintf(coarseStrengthLit, sizeof coarseStrengthLit, "%.2f", double(ccfg.strength));
    std::snprintf(crossLit, sizeof crossLit, "%.4g", double(crossfade_fraction));
    std::snprintf(farCrossLit, sizeof farCrossLit, "%.4g", double(far_crossfade_fraction));

    if (!crossfade) {
        if (!analytic) {
            // Replace back to front: the replacement is longer than the original.
            for (size_t i = hits.size(); i-- > 0;) {
                const Hit& h = hits[i];
                src.replace(h.pos, h.close + 1 - h.pos, "wwhdShadowWide(" + st[i].args + ", " + baseUv + ")");
            }
        } else {
            const size_t firstLine = src.rfind('\n', hits[0].pos);
            const size_t insertAt = firstLine == std::string::npos ? 0 : firstLine + 1;
            for (size_t i = hits.size(); i-- > 0;) {
                const Hit& h = hits[i];
                src.replace(h.pos, h.close + 1 - h.pos,
                            "wwhdShadowWideD(" + st[i].args +
                                ", wwhdShadowAnalyticDx, wwhdShadowAnalyticDy, wwhdShadowAnalyticWx, wwhdShadowAnalyticWy)");
            }
            const std::string preamble =
                "// NEW-1 analytic receiver-plane footprint (runtime/src/gfx/area_sample.h)\n"
                "vec2 wwhdShadowBaseUvA = " + std::string(baseUv) + ";\n"
                "vec2 wwhdShadowAnalyticDx = dFdx(wwhdShadowBaseUvA);\n"
                "vec2 wwhdShadowAnalyticDy = dFdy(wwhdShadowBaseUvA);\n"
                "float wwhdShadowAnalyticWx = dFdx(intBitsToFloat(R3i.w));\n"
                "float wwhdShadowAnalyticWy = dFdy(intBitsToFloat(R3i.w));\n"
                "if (wwhdReceiverPlane > 0.5) {\n"
                "    int wwhdShadowAL = int(roundEven(intBitsToFloat(R3i.z)));\n"
                "    vec3 wwhdShadowAX = vec3(0.0), wwhdShadowAY = vec3(0.0);\n"
                "    if (wwhdShadowAL <= 0) {\n"
                "        wwhdShadowAX = wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[6], uf_remappedPS[7], uf_remappedPS[8]);\n"
                "        wwhdShadowAY = wwhdShadowProjDeriv(wwhdReceiverPdY, uf_remappedPS[6], uf_remappedPS[7], uf_remappedPS[8]);\n"
                "    } else if (wwhdShadowAL == 1) {\n"
                "        wwhdShadowAX = wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[10], uf_remappedPS[11], uf_remappedPS[12]);\n"
                "        wwhdShadowAY = wwhdShadowProjDeriv(wwhdReceiverPdY, uf_remappedPS[10], uf_remappedPS[11], uf_remappedPS[12]);\n"
                "    } else {\n"
                "        wwhdShadowAX = wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[14], uf_remappedPS[15], uf_remappedPS[16]);\n"
                "        wwhdShadowAY = wwhdShadowProjDeriv(wwhdReceiverPdY, uf_remappedPS[14], uf_remappedPS[15], uf_remappedPS[16]);\n"
                "    }\n"
                "    wwhdShadowAnalyticDx = wwhdShadowAX.xy;\n"
                "    wwhdShadowAnalyticDy = wwhdShadowAY.xy;\n"
                "    wwhdShadowAnalyticWx = wwhdShadowAX.z;\n"
                "    wwhdShadowAnalyticWy = wwhdShadowAY.z;\n"
                "}\n";
            src.insert(insertAt, preamble);
        }
    } else {
        std::string alt;
        alt.reserve(2048);
        alt += "vec4 wwhd_q1 = " + st[0].q + ";\n";
        alt += "vec4 wwhd_q2 = " + st[1].q + ";\n";
        alt += "vec2 wwhdBase = " + std::string(baseUv) + ";\n";
        const std::string q1 = "vec4(intBitsToFloat(R3i.x),intBitsToFloat(R3i.y),intBitsToFloat(R3i.z),intBitsToFloat(R3i.w))";
        const std::string q2 = "vec4(intBitsToFloat(R0i.x),intBitsToFloat(R0i.y),intBitsToFloat(R0i.z),intBitsToFloat(R0i.w))";
        const char* wideFn = analytic ? "wwhdShadowWideD" : "wwhdShadowWide";
        if (!analytic) {
            alt += "float wwhd_s1 = wwhdShadowWide(textureUnitPS" + unit + ", " + q1 + ", " + baseUv + ");\n";
            alt += "float wwhd_s2 = all(equal(wwhd_q2, wwhd_q1)) ? wwhd_s1 : "
                   "wwhdShadowWide(textureUnitPS" + unit + ", " + q2 + ", " + baseUv + ");\n";
            alt += "float wwhdMix = 0.8 * wwhd_s1 + 0.2 * wwhd_s2;\n";
        }
        alt += "int wwhdLayer = int(roundEven(intBitsToFloat(R3i.z)));\n";
        if (nearCrossfade)
            alt += "vec4 wwhdProj0 = wwhdShadowProject(wwhdShadowP, uf_remappedPS[6], uf_remappedPS[7], uf_remappedPS[8], uf_remappedPS[9]);\n";
        alt += "vec4 wwhdProj1 = wwhdShadowProject(wwhdShadowP, uf_remappedPS[10], uf_remappedPS[11], uf_remappedPS[12], uf_remappedPS[13]);\n";
        if (farCrossfade)
            alt += "vec4 wwhdProj2 = wwhdShadowProject(wwhdShadowP, uf_remappedPS[14], uf_remappedPS[15], uf_remappedPS[16], uf_remappedPS[17]);\n";
        if (nearCrossfade) {
            alt += "vec2 wwhdDx0 = dFdx(wwhdProj0.xy);\n";
            alt += "vec2 wwhdDy0 = dFdy(wwhdProj0.xy);\n";
        }
        alt += "vec2 wwhdDx1 = dFdx(wwhdProj1.xy);\n";
        alt += "vec2 wwhdDy1 = dFdy(wwhdProj1.xy);\n";
        if (nearCrossfade) {
            alt += "float wwhdDz0x = dFdx(wwhdProj0.z);\n";
            alt += "float wwhdDz0y = dFdy(wwhdProj0.z);\n";
        }
        alt += "float wwhdDz1x = dFdx(wwhdProj1.z);\n";
        alt += "float wwhdDz1y = dFdy(wwhdProj1.z);\n";
        if (farCrossfade) {
            alt += "vec2 wwhdDx2 = dFdx(wwhdProj2.xy);\n";
            alt += "vec2 wwhdDy2 = dFdy(wwhdProj2.xy);\n";
            alt += "float wwhdDz2x = dFdx(wwhdProj2.z);\n";
            alt += "float wwhdDz2y = dFdy(wwhdProj2.z);\n";
        }
        if (analytic) {
            alt += "vec2 wwhdPrimDx = dFdx(wwhdBase);\n";
            alt += "vec2 wwhdPrimDy = dFdy(wwhdBase);\n";
            alt += "float wwhdPrimDwx = dFdx(wwhd_q1.w);\n";
            alt += "float wwhdPrimDwy = dFdy(wwhd_q1.w);\n";
            alt += "if (wwhdReceiverPlane > 0.5) {\n";
            alt += "    vec3 wwhdAn0x = wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[6], uf_remappedPS[7], uf_remappedPS[8]);\n";
            alt += "    vec3 wwhdAn0y = wwhdShadowProjDeriv(wwhdReceiverPdY, uf_remappedPS[6], uf_remappedPS[7], uf_remappedPS[8]);\n";
            alt += "    vec3 wwhdAn1x = wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[10], uf_remappedPS[11], uf_remappedPS[12]);\n";
            alt += "    vec3 wwhdAn1y = wwhdShadowProjDeriv(wwhdReceiverPdY, uf_remappedPS[10], uf_remappedPS[11], uf_remappedPS[12]);\n";
            alt += "    vec3 wwhdAn2x = wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[14], uf_remappedPS[15], uf_remappedPS[16]);\n";
            alt += "    vec3 wwhdAn2y = wwhdShadowProjDeriv(wwhdReceiverPdY, uf_remappedPS[14], uf_remappedPS[15], uf_remappedPS[16]);\n";
            if (nearCrossfade) {
                alt += "    wwhdDx0 = wwhdAn0x.xy; wwhdDy0 = wwhdAn0y.xy;\n";
                alt += "    wwhdDz0x = wwhdAn0x.z; wwhdDz0y = wwhdAn0y.z;\n";
            }
            alt += "    wwhdDx1 = wwhdAn1x.xy; wwhdDy1 = wwhdAn1y.xy;\n";
            alt += "    wwhdDz1x = wwhdAn1x.z; wwhdDz1y = wwhdAn1y.z;\n";
            if (farCrossfade) {
                alt += "    wwhdDx2 = wwhdAn2x.xy; wwhdDy2 = wwhdAn2y.xy;\n";
                alt += "    wwhdDz2x = wwhdAn2x.z; wwhdDz2y = wwhdAn2y.z;\n";
            }
            alt += "    if (wwhdLayer <= 0) { wwhdPrimDx = wwhdAn0x.xy; wwhdPrimDy = wwhdAn0y.xy; wwhdPrimDwx = wwhdAn0x.z; wwhdPrimDwy = wwhdAn0y.z; }\n";
            alt += "    else if (wwhdLayer == 1) { wwhdPrimDx = wwhdAn1x.xy; wwhdPrimDy = wwhdAn1y.xy; wwhdPrimDwx = wwhdAn1x.z; wwhdPrimDwy = wwhdAn1y.z; }\n";
            alt += "    else { wwhdPrimDx = wwhdAn2x.xy; wwhdPrimDy = wwhdAn2y.xy; wwhdPrimDwx = wwhdAn2x.z; wwhdPrimDwy = wwhdAn2y.z; }\n";
            alt += "}\n";
            alt += "float wwhd_s1 = " + std::string(wideFn) + "(textureUnitPS" + unit + ", " + q1 +
                   ", wwhdPrimDx, wwhdPrimDy, wwhdPrimDwx, wwhdPrimDwy);\n";
            alt += "float wwhd_s2 = all(equal(wwhd_q2, wwhd_q1)) ? wwhd_s1 : " + std::string(wideFn) +
                   "(textureUnitPS" + unit + ", " + q2 + ", wwhdPrimDx, wwhdPrimDy, wwhdPrimDwx, wwhdPrimDwy);\n";
            alt += "float wwhdMix = 0.8 * wwhd_s1 + 0.2 * wwhd_s2;\n";
        }
        alt += "float wwhdT1 = intBitsToFloat(uf_remappedPS[1].x);\n";
        alt += "float wwhdT2 = intBitsToFloat(uf_remappedPS[2].x);\n";
        alt += "float wwhdT3 = intBitsToFloat(uf_remappedPS[3].x);\n";
        alt += "float wwhdDepth = -intBitsToFloat(R2i.z);\n";
        if (nearCrossfade) {
            alt += "float wwhdT = min(wwhdT1, min(wwhdT2, wwhdT3));\n";
            alt += std::string("float wwhdHalf = max(2.0, ") + crossLit + " * wwhdT);\n";
            alt += "float wwhdW = clamp((wwhdDepth - (wwhdT - wwhdHalf)) / (2.0 * wwhdHalf), 0.0, 1.0);\n";
            alt += "wwhdW = wwhdW * wwhdW * (3.0 - 2.0 * wwhdW);\n";
            alt += "if (wwhdT > 0.0 && (wwhdLayer == 0 || wwhdLayer == 1) && "
                   "((wwhdLayer == 0 && wwhdW > 0.0) || (wwhdLayer == 1 && wwhdW < 1.0))) {\n";
            alt += "    vec4 wwhdAlt = (wwhdLayer == 0) ? wwhdProj1 : wwhdProj0;\n";
            alt += "    float wwhdAltIn = (wwhdAlt.w > 0.0 && wwhdAlt.x >= 0.0 && wwhdAlt.x <= 1.0 &&\n";
            alt += "                       wwhdAlt.y >= 0.0 && wwhdAlt.y <= 1.0 && wwhdAlt.z >= 0.0 && wwhdAlt.z <= 1.0) ? 1.0 : 0.0;\n";
            alt += "    vec2 wwhdAltBase = clamp(wwhdAlt.xy, 0.0, 1.0);\n";
            alt += "    float wwhdAltZ = clamp(wwhdAlt.z, 0.0, 1.0);\n";
            alt += "    vec2 wwhdAltDx = (wwhdLayer == 0) ? wwhdDx1 : wwhdDx0;\n";
            alt += "    vec2 wwhdAltDy = (wwhdLayer == 0) ? wwhdDy1 : wwhdDy0;\n";
            alt += "    float wwhdAltDwx = (wwhdLayer == 0) ? wwhdDz1x : wwhdDz0x;\n";
            alt += "    float wwhdAltDwy = (wwhdLayer == 0) ? wwhdDz1y : wwhdDz0y;\n";
            alt += "    float wwhdAltLayer = (wwhdLayer == 0) ? 1.0 : 0.0;\n";
            alt += "    vec2 wwhdOff1 = wwhd_q1.xy - wwhdBase;\n";
            alt += "    vec2 wwhdOff2 = wwhd_q2.xy - wwhdBase;\n";
            alt += "    vec4 wwhdAltQ1 = vec4(wwhdAltBase + wwhdOff1, wwhdAltLayer, wwhdAltZ);\n";
            alt += "    vec4 wwhdAltQ2 = vec4(wwhdAltBase + wwhdOff2, wwhdAltLayer, wwhdAltZ);\n";
            alt += "    float wwhdAltS1 = wwhdShadowWideD(textureUnitPS" + unit + ", wwhdAltQ1, wwhdAltDx, wwhdAltDy, wwhdAltDwx, wwhdAltDwy);\n";
            alt += "    float wwhdAltS2 = wwhdShadowWideD(textureUnitPS" + unit + ", wwhdAltQ2, wwhdAltDx, wwhdAltDy, wwhdAltDwx, wwhdAltDwy);\n";
            alt += "    float wwhdAltMix = 0.8 * wwhdAltS1 + 0.2 * wwhdAltS2;\n";
            alt += "    float wwhdBlend = (wwhdLayer == 0) ? wwhdW : (1.0 - wwhdW);\n";
            alt += "    wwhdBlend *= wwhdAltIn;  // the alternate map is invalid outside its crop/depth range: keep the primary\n";
            alt += "    wwhdMix = mix(wwhdMix, wwhdAltMix, wwhdBlend);\n";
            alt += "}\n";
        }
        if (farCrossfade) {
            alt += "float wwhdTF = max(min(wwhdT1, wwhdT2), min(max(wwhdT1, wwhdT2), wwhdT3));\n";
            alt += std::string("float wwhdHalfF = max(2.0, ") + farCrossLit + " * wwhdTF);\n";
            // Far-side-only handoff: middle-side pixels (< Tfar) stay on the middle map, so a
            // world-caster shadow below the far split does not fade with view depth (a depth
            // band crossing a wall would otherwise slide the shadow along it as the camera
            // moves). At the split the far layer starts out fully in the middle map (if its
            // alternate projection is in range) and fades to the far map over the far side.
            alt += "float wwhdWF = clamp((wwhdDepth - wwhdTF) / (2.0 * wwhdHalfF), 0.0, 1.0);\n";
            alt += "wwhdWF = wwhdWF * wwhdWF * (3.0 - 2.0 * wwhdWF);\n";
            alt += "if (wwhdTF > 0.0 && wwhdLayer == 2 && wwhdWF < 1.0) {\n";
            alt += "    vec4 wwhdAltF = wwhdProj1;\n";
            alt += "    float wwhdAltFIn = (wwhdAltF.w > 0.0 && wwhdAltF.x >= 0.0 && wwhdAltF.x <= 1.0 &&\n";
            alt += "                        wwhdAltF.y >= 0.0 && wwhdAltF.y <= 1.0 && wwhdAltF.z >= 0.0 && wwhdAltF.z <= 1.0) ? 1.0 : 0.0;\n";
            alt += "    vec2 wwhdAltFBase = clamp(wwhdAltF.xy, 0.0, 1.0);\n";
            alt += "    float wwhdAltFZ = clamp(wwhdAltF.z, 0.0, 1.0);\n";
            alt += "    vec2 wwhdAltFDx = wwhdDx1;\n";
            alt += "    vec2 wwhdAltFDy = wwhdDy1;\n";
            alt += "    float wwhdAltFDwx = wwhdDz1x;\n";
            alt += "    float wwhdAltFDwy = wwhdDz1y;\n";
            alt += "    float wwhdAltFLayer = 1.0;\n";
            alt += "    vec2 wwhdOffF1 = wwhd_q1.xy - wwhdBase;\n";
            alt += "    vec2 wwhdOffF2 = wwhd_q2.xy - wwhdBase;\n";
            alt += "    vec4 wwhdAltFQ1 = vec4(wwhdAltFBase + wwhdOffF1, wwhdAltFLayer, wwhdAltFZ);\n";
            alt += "    vec4 wwhdAltFQ2 = vec4(wwhdAltFBase + wwhdOffF2, wwhdAltFLayer, wwhdAltFZ);\n";
            alt += "    float wwhdAltFS1 = wwhdShadowWideD(textureUnitPS" + unit + ", wwhdAltFQ1, wwhdAltFDx, wwhdAltFDy, wwhdAltFDwx, wwhdAltFDwy);\n";
            alt += "    float wwhdAltFS2 = wwhdShadowWideD(textureUnitPS" + unit + ", wwhdAltFQ2, wwhdAltFDx, wwhdAltFDy, wwhdAltFDwx, wwhdAltFDwy);\n";
            alt += "    float wwhdAltFMix = 0.8 * wwhdAltFS1 + 0.2 * wwhdAltFS2;\n";
            alt += "    float wwhdBlendF = (1.0 - wwhdWF) * wwhdAltFIn;  // keep the primary far map when the middle alternate is out of range\n";
            alt += "    wwhdMix = mix(wwhdMix, wwhdAltFMix, wwhdBlendF);\n";
            alt += "}\n";
        }
        alt += "R3i.x = floatBitsToInt(wwhdMix);\n";
        alt += "R0i.x = floatBitsToInt(wwhdMix);\n";
        src.replace(st[0].start, st[1].end - st[0].start, alt);
        src.insert(markerPos, "wwhdShadowP = vec4(intBitsToFloat(R0i.x), intBitsToFloat(R0i.y), intBitsToFloat(R0i.z), 1.0);\n");
        src.insert(mainBrace + 1, "\nvec4 wwhdShadowP = vec4(0.0);\n");
    }

    char body[32768];
    int n = 0;
    const char* projectHelper =
        "vec4 wwhdShadowProject(vec4 p, ivec4 r0, ivec4 r1, ivec4 r2, ivec4 r3) {\n"
        "    vec4 m0 = vec4(intBitsToFloat(r0.x), intBitsToFloat(r0.y), intBitsToFloat(r0.z), intBitsToFloat(r0.w));\n"
        "    vec4 m1 = vec4(intBitsToFloat(r1.x), intBitsToFloat(r1.y), intBitsToFloat(r1.z), intBitsToFloat(r1.w));\n"
        "    vec4 m2 = vec4(intBitsToFloat(r2.x), intBitsToFloat(r2.y), intBitsToFloat(r2.z), intBitsToFloat(r2.w));\n"
        "    vec4 m3 = vec4(intBitsToFloat(r3.x), intBitsToFloat(r3.y), intBitsToFloat(r3.z), intBitsToFloat(r3.w));\n"
        "    float x = dot(p, m0), y = dot(p, m1), z = dot(p, m2), w = dot(p, m3);\n"
        "    float inv = 1.0 / w;\n"
        "    return vec4(x * inv, y * inv, z * inv, w);\n"
        "}\n";
    if (crossfade) {
        n += std::snprintf(body + n, sizeof body - size_t(n), "%s", projectHelper);
    }
    n += std::snprintf(body + n, sizeof body - size_t(n),
        "const bool wwhdCoarseBox = %s;\n"
        "const float wwhdCoarseUvRatio = %s;\n"
        "const bool wwhdReceiverBias = %s;\n"
        "const bool wwhdPerTapBias = %s;\n"
        "const bool wwhdFixedAxis = %s;\n"
        "vec3 wwhdShadowProjDeriv(vec3 dP, ivec4 r0, ivec4 r1, ivec4 r2) {\n"
        "    return vec3(dot(dP, vec3(intBitsToFloat(r0.x), intBitsToFloat(r0.y), intBitsToFloat(r0.z))),\n"
        "                dot(dP, vec3(intBitsToFloat(r1.x), intBitsToFloat(r1.y), intBitsToFloat(r1.z))),\n"
        "                dot(dP, vec3(intBitsToFloat(r2.x), intBitsToFloat(r2.y), intBitsToFloat(r2.z))));\n"
        "}\n"
        "vec2 wwhdShadowGrad(vec2 dx, vec2 dy, float dwdx, float dwdy) {\n"
        "    float det = dx.x * dy.y - dx.y * dy.x;\n"
        "    if (abs(det) < 1e-12) return vec2(0.0);\n"
        "    return vec2((dy.y * dwdx - dx.y * dwdy) / det,\n"
        "                (dx.x * dwdy - dy.x * dwdx) / det);\n"
        "}\n"
        "float wwhdShadowTapDepth(float w, vec2 grad, vec2 o) {\n"
        "    return w + clamp(dot(grad, o), -0.005, 0.005) - (2.0 / 65535.0);\n"
        "}\n"
        "float wwhdShadowTap(sampler2DArrayShadow t, vec4 p, vec2 grad, vec2 o, float ts) {\n"
        "    float ref = wwhdPerTapBias ? wwhdShadowTapDepth(p.w, grad, o) : p.w;\n"
        "    return texture(t, vec4(p.xy + o * ts, p.z, ref));\n"
        "}\n"
        "float wwhdShadowBox(sampler2DArrayShadow t, vec4 p, vec2 grad, float ts) {\n"
        "    return 0.25 * (wwhdShadowTap(t, p, grad, vec2(-0.5, -0.5), ts) +\n"
        "                   wwhdShadowTap(t, p, grad, vec2( 0.5, -0.5), ts) +\n"
        "                   wwhdShadowTap(t, p, grad, vec2(-0.5,  0.5), ts) +\n"
        "                   wwhdShadowTap(t, p, grad, vec2( 0.5,  0.5), ts));\n"
        "}\n"
        "// Fixed 3x3-tap (5-texel) tent in shadow-map space: independent of the view, so grass and\n"
        "// palm shadows keep the same shape while the camera walks instead of following a rotating\n"
        "// screen-footprint kernel.\n"
        "float wwhdShadowBox5(sampler2DArrayShadow t, vec4 p, vec2 grad, float ts) {\n"
        "    float s = 0.0;\n"
        "    for (int j = -1; j <= 1; ++j)\n"
        "        for (int i = -1; i <= 1; ++i)\n"
        "            s += wwhdShadowTap(t, p, grad, vec2(float(i), float(j)), ts);\n"
        "    return s * (1.0 / 9.0);\n"
        "}\n"
        "// Receiver-plane depth bias (legacy centre bias, used when stability is off): the\n"
        "// receiver's shadow-space depth changes across the tap footprint, so comparing the centre\n"
        "// depth against the filter's neighbouring texels would self-shadow a lit slope. gu/gv are\n"
        "// the depth gradients per effective shadow texel; the radius covers the tap support\n"
        "// including bilinear footprints. The constant 2-LSB D16 floor covers the depth\n"
        "// quantization/rounding margin when the fixed world-space caster bias is below one\n"
        "// shadow-map depth step (docs/shadow-stabilization-plan.md Gate 2).\n"
        "float wwhdShadowReceiverBias(vec2 dx, vec2 dy, float dwdx, float dwdy, float radius) {\n"
        "    float floorBias = 2.0 / 65535.0;\n"
        "    float det = dx.x * dy.y - dx.y * dy.x;\n"
        "    if (abs(det) < 1e-12) return floorBias;\n"
        "    float gu = (dy.y * dwdx - dx.y * dwdy) / det;\n"
        "    float gv = (dx.x * dwdy - dy.x * dwdx) / det;\n"
        "    return min((abs(gu) + abs(gv)) * radius + floorBias, 0.005);\n"
        "}\n",
        coarse_box ? "true" : "false", ratioLit, receiver_bias ? "true" : "false",
        per_tap ? "true" : "false", fixed_kernel ? "true" : "false");
    auto append_kernel = [&](const char* name, int ktaps, int kminorTaps, const char* kstrength,
                             const char* ktexels, const char* kcoarse) {
        std::string wideCode;
        if (fixed_kernel) {
            wideCode =
                "    // NEW-2/NEW-3: fixed map-axis kernel (no per-pixel SVD eigenvector rotation).\n"
                "    // Bounded taps: fixed line of taps along the dominant map axis, or a compact fixed\n"
                "    // 3x3/4x4 grid (9/16 compares) when both map-axis extents exceed 2 texels.\n"
                "    float eu = length(vec2(dx.x, dy.x));\n"
                "    float ev = length(vec2(dx.y, dy.y));\n"
                "    float wide = 0.0;\n"
                "    if (min(eu, ev) > 2.0) {\n"
                "        int gridN = (taps >= 12) ? 4 : 3;\n"
                "        float Wu = 2.0 + strength * (eu - 2.0);\n"
                "        float Wv = 2.0 + strength * (ev - 2.0);\n"
                "        float du = clamp((Wu - 2.0) / float(gridN - 1), 0.0, 1.0);\n"
                "        float dv = clamp((Wv - 2.0) / float(gridN - 1), 0.0, 1.0);\n"
                "        float sum = 0.0;\n"
                "        for (int j = 0; j < gridN; ++j) {\n"
                "            float o2 = (float(j) - 0.5 * float(gridN - 1)) * dv;\n"
                "            for (int i = 0; i < gridN; ++i) {\n"
                "                float o1 = (float(i) - 0.5 * float(gridN - 1)) * du;\n"
                "                sum += wwhdShadowTap(t, p, grad, vec2(o1, o2), ts);\n"
                "            }\n"
                "        }\n"
                "        wide = sum / float(gridN * gridN);\n"
                "    } else {\n"
                "        bool alongU = eu >= ev;\n"
                "        float majorExt = alongU ? eu : ev;\n"
                "        float W1 = 2.0 + strength * (majorExt - 2.0);\n"
                "        float d1 = clamp((W1 - 2.0) / float(taps - 1), 0.0, 1.0);\n"
                "        vec2 axis = alongU ? vec2(1.0, 0.0) : vec2(0.0, 1.0);\n"
                "        float sum = 0.0;\n"
                "        for (int i = 0; i < taps; ++i) {\n"
                "            float o1 = (float(i) - 0.5 * float(taps - 1)) * d1;\n"
                "            sum += wwhdShadowTap(t, p, grad, axis * o1, ts);\n"
                "        }\n"
                "        wide = sum / float(taps);\n"
                "    }\n";
        } else {
            char legacy[4096];
            std::snprintf(legacy, sizeof legacy,
                "    const int minorTaps = %d;\n"
                "    float W1 = 2.0 + strength * (smax - 2.0);\n"
                "    float d1 = clamp((W1 - 2.0) / float(taps - 1), 0.0, 1.0);\n"
                "    float m00 = dx.x * dx.x + dy.x * dy.x;\n"
                "    float m01 = dx.x * dx.y + dy.x * dy.y;\n"
                "    float m11 = dx.y * dx.y + dy.y * dy.y;\n"
                "    vec2 v0 = vec2(m01, lmax - m00);\n"
                "    vec2 v1 = vec2(lmax - m11, m01);\n"
                "    float l0 = dot(v0, v0), l1 = dot(v1, v1);\n"
                "    vec2 axis = vec2(1.0, 0.0);\n"
                "    if (max(l0, l1) > 1e-12) {\n"
                "        vec2 v = v0;\n"
                "        if (l1 > l0) v = v1;\n"
                "        axis = normalize(v);\n"
                "    }\n"
                "    float wide = 0.0;\n"
                "    if (smin > 2.0) {\n"
                "        float W2 = 2.0 + strength * (smin - 2.0);\n"
                "        float d2 = clamp((W2 - 2.0) / float(minorTaps - 1), 0.0, 1.0);\n"
                "        vec2 e2 = vec2(-axis.y, axis.x);\n"
                "        float sum = 0.0;\n"
                "        for (int j = 0; j < minorTaps; ++j) {\n"
                "            float o2 = (float(j) - 0.5 * float(minorTaps - 1)) * d2;\n"
                "            for (int i = 0; i < taps; ++i) {\n"
                "                float o1 = (float(i) - 0.5 * float(taps - 1)) * d1;\n"
                "                sum += wwhdShadowTap(t, p, grad, axis * o1 + e2 * o2, ts);\n"
                "            }\n"
                "        }\n"
                "        wide = sum / float(taps * minorTaps);\n"
                "    } else {\n"
                "        float sum = 0.0;\n"
                "        for (int i = 0; i < taps; ++i) {\n"
                "            float o1 = (float(i) - 0.5 * float(taps - 1)) * d1;\n"
                "            sum += wwhdShadowTap(t, p, grad, axis * o1, ts);\n"
                "        }\n"
                "        wide = sum / float(taps);\n"
                "    }\n", kminorTaps);
            wideCode = legacy;
        }
        n += std::snprintf(body + n, sizeof body - size_t(n),
            "// the sun shadow lookup filtered by the receiver pixel's footprint (runtime/src/gfx/area_sample.h)\n"
            "float %s(sampler2DArrayShadow t, vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy) {\n"
            "    const float ts = %s;\n"
            "    const float texels = %s;\n"
            "    const int taps = %d;\n"
            "    const float strength = %s;\n"
            "    vec2 dx = dUvX * texels;\n"
            "    vec2 dy = dUvY * texels;\n"
            "    float limit = float(taps) + 1.0;\n"
            "    float lx = length(dx), ly = length(dy);\n"
            "    if (lx > limit) dx *= limit / lx;\n"
            "    if (ly > limit) dy *= limit / ly;\n"
            "    float A = dot(dx, dx);\n"
            "    float C = dot(dy, dy);\n"
            "    float tr = A + C;\n"
            "    float det = dx.x * dy.y - dx.y * dy.x;\n"
            "    float disc = sqrt(max(tr * tr - 4.0 * det * det, 0.0));\n"
            "    float lmax = max(0.5 * (tr + disc), 0.0);\n"
            "    float lmin = max(0.5 * (tr - disc), 0.0);\n"
            "    float smax = sqrt(lmax);\n"
            "    float smin = sqrt(lmin);\n"
            "    // Under Shadow stability, near/middle use a fixed 5-texel tent for smax <= 4 (blending\n"
            "    // to the fixed map-axis kernel over 4..5), so thin animated caster shadows do not\n"
            "    // follow a view-dependent rotating kernel as the camera walks. Far keeps its fixed\n"
            "    // 3x3 box for magnified pixels; near without stability keeps the game's single\n"
            "    // compare. Per-tap receiver bias (stability) replaces the center radius bias.\n"
            "    const bool coarse = %s;\n"
            "    const bool box5 = wwhdCoarseBox && p.z < 1.5;\n"
            "    vec2 grad = vec2(0.0);\n"
            "    if (wwhdPerTapBias) {\n"
            "        grad = wwhdShadowGrad(dx, dy, dwdx, dwdy);\n"
            "    } else if (wwhdReceiverBias) {\n"
            "        float biasRadius = coarse ? 1.5 : 1.0;\n"
            "        if (smax > 2.0) {\n"
            "            biasRadius = max(biasRadius, 0.5 * (2.0 + strength * (smax - 2.0)));\n"
            "            if (smin > 2.0) biasRadius = max(biasRadius, 0.5 * (2.0 + strength * (smin - 2.0)));\n"
            "        }\n"
            "        if (box5 && smax <= 5.0) biasRadius = max(biasRadius, 2.0);\n"
            "        p.w -= wwhdShadowReceiverBias(dx, dy, dwdx, dwdy, biasRadius);\n"
            "    }\n"
            "    float boxLimit = 2.0 + 1.0 / strength;\n"
            "    if (box5 && smax <= 4.0) return wwhdShadowBox5(t, p, grad, ts);\n"
            "    if (coarse && smax <= boxLimit - 0.5) return wwhdShadowBox(t, p, grad, ts);\n"
            "    if (!(smax > 2.0)) return wwhdShadowTap(t, p, grad, vec2(0.0), ts);\n"
            "%s"
            "    if (box5 && smax < 5.0) {\n"
            "        float w = clamp(smax - 4.0, 0.0, 1.0);\n"
            "        w = w * w * (3.0 - 2.0 * w);\n"
            "        wide = mix(wwhdShadowBox5(t, p, grad, ts), wide, w);\n"
            "    }\n"
            "    if (coarse && smax < boxLimit + 0.5) {\n"
            "        float w = clamp(smax - (boxLimit - 0.5), 0.0, 1.0);\n"
            "        w = w * w * (3.0 - 2.0 * w);\n"
            "        wide = mix(wwhdShadowBox(t, p, grad, ts), wide, w);\n"
            "    }\n"
            "    return wide;\n"
            "}\n",
            name, texelLit, ktexels, ktaps, kstrength, kcoarse, wideCode.c_str());
    };
    append_kernel("wwhdShadowKernelNear", taps, minorTaps, strengthLit, pixelsLit, "false");
    append_kernel("wwhdShadowKernelCoarse", coarseTaps, coarseMinorTaps, coarseStrengthLit, coarsePixelsLit,
                  coarse_box ? "wwhdCoarseBox" : "false");
    n += std::snprintf(body + n, sizeof body - size_t(n),
        "float wwhdShadowKernel(sampler2DArrayShadow t, vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy) {\n"
        "    if (p.z > 0.5) return wwhdShadowKernelCoarse(t, p, dUvX, dUvY, dwdx, dwdy);\n"
        "    return wwhdShadowKernelNear(t, p, dUvX, dUvY, dwdx, dwdy);\n"
        "}\n"
        "vec4 wwhdShadowLayerUv(vec4 p) {\n"
        "    if (p.z > 0.5) p.xy *= wwhdCoarseUvRatio;\n"
        "    return p;\n"
        "}\n"
        "float wwhdShadowWide(sampler2DArrayShadow t, vec4 p, vec2 baseUv) {\n"
        "    return wwhdShadowKernel(t, wwhdShadowLayerUv(p), dFdx(baseUv), dFdy(baseUv), dFdx(p.w), dFdy(p.w));\n"
        "}\n"
        "float wwhdShadowWideD(sampler2DArrayShadow t, vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy) {\n"
        "    return wwhdShadowKernel(t, wwhdShadowLayerUv(p), dUvX, dUvY, dwdx, dwdy);\n"
        "}\n");
    src.insert(entry, body);
    return int(hits.size());
}

// Ambient occlusion's contact range (cemu_graphic_packs#600: the game's own, on the console too, and more
// visible above the console's resolution). The SSAO occlusion pass (PS 44BDFD00) attenuates a sample by
// 1 - depthDifference * (far - near) / dist_attn, where the game's wwHD_basic.baglssao sets dist_attn = 320
// world units (3.2 m). A character standing 1-3 m in front of a shadowed wall or floor therefore darkened a
// blurred copy of its own silhouette into that background (the "aura"), although the effect is meant to be a
// contact shadow. The effect's own constructor default is 40 units (0.4 m): this multiplies the shader's
// uf_remappedPS[1].z by 8 so only geometry actually touching a surface (within 0.4 m) occludes it. The sample
// radius, kernel and weights stay the game's. The source uses the constant eight times; a body without that
// shape is left alone.
inline int rewrite_ao_contact(std::string& src, bool msl) {
    const std::string from =
        msl ? "as_type<float>(supportBuffer.remapped[1].z)" : "intBitsToFloat(uf_remappedPS[1].z)";
    const std::string to = "(" + from + " * 8.0)";
    int count = 0;
    for (size_t at = src.find(from); at != std::string::npos; at = src.find(from, at + to.size())) {
        src.replace(at, from.size(), to);
        count++;
    }
    return count;
}

// Applies the program's fix to its decompiled source (MSL or Vulkan GLSL). twin: the translation for the
// shadow twins' draws (rewrite_gather_rays). Returns the number of places rewritten (0: source left unchanged).
inline int rewrite(std::string& src, const Program& program, bool msl, bool twin = false) {
    switch (program.fix) {
    case Fix::GuestTaps: return rewrite_area_taps(src, program.units, msl);
    // the game's own translation of the chain's Gaussian is the console-grid taps alone; the twins' adds the
    // edge blur
    case Fix::GuestTapsLevel0: return twin ? rewrite_edge_blur(src, msl) : rewrite_area_taps(src, program.units, msl, true);
    case Fix::GatherRays: return program.units & 1u ? rewrite_gather_rays(src, msl, twin) : 0;
    case Fix::AoContact: return rewrite_ao_contact(src, msl);
    default: return 0;
    }
}

}  // namespace gfx::area_sample
