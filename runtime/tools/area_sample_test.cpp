// Tests for gfx/area_sample.h: the shadow mask's gather spacing on upscaled depth (issue #135) and
// the source rewrites both renderers apply.
#include "gfx/area_sample.h"
#include "gfx/shader_identity.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

using namespace gfx::area_sample;

namespace {
struct V3 { double x, y, z; };
V3 sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 norm(V3 a) { double l = std::sqrt(dot(a, a)); return {a.x / l, a.y / l, a.z / l}; }

// The shadow mask's model: a view ray per screen position (ndc u, v), scaled by the depth read for
// it. The scene is the plane dot(n, p) = c; `depth_at` is what the depth buffer holds at (u, v).
constexpr double kTanX = 1.0264, kTanY = 0.5774;  // the game's values (PS uniform 0.zw)
V3 ray(double u, double v) { return {u * kTanX, v * kTanY, -1.0}; }
double depth_at(V3 n, double c, double u, double v) { return c / dot(n, ray(u, v)); }
V3 at(double u, double v, double t) { V3 r = ray(u, v); return {r.x * t, r.y * t, r.z * t}; }

// The normal the shader rebuilds at (u, v) with the depth buffer `scale` times the guest's 1280x720:
// the gather returns texels 1/scale guest texels apart; the offset rays are one guest texel out
// (as the vertex shader passes them) or moved by gather_ray (the fix).
V3 rebuilt_normal(V3 n, double c, double u, double v, float scale, bool fixed) {
    const double du = 2.0 / 1280, dv = 2.0 / 720;
    const double tu = du / scale, tv = dv / scale;  // where the gathered texels are
    Ray centre{(float)u, (float)v, 0, 0}, rx{(float)(u + du), (float)v, 0, 0}, ry{(float)u, (float)(v + dv), 0, 0};
    if (fixed) {
        rx = gather_ray(centre, rx, scale, scale);
        ry = gather_ray(centre, ry, scale, scale);
    }
    V3 p0 = at(u, v, depth_at(n, c, u, v));
    V3 px = at(rx.x, rx.y, depth_at(n, c, u + tu, v));
    V3 py = at(ry.x, ry.y, depth_at(n, c, u, v + tv));
    V3 r = norm(cross(sub(px, p0), sub(py, p0)));
    return dot(r, n) < 0 ? V3{-r.x, -r.y, -r.z} : r;
}

double angle_deg(V3 a, V3 b) { return std::acos(std::fmin(1.0, std::fabs(dot(norm(a), norm(b))))) * 180.0 / M_PI; }

void test_gather_ray_math() {
    // scale 1: the console's rays, untouched
    Ray c{0.1f, 0.2f, 3, 4}, r{0.3f, 0.5f, 7, 8};
    Ray same = gather_ray(c, r, 1.0f, 1.0f);
    assert(same.x == r.x && same.y == r.y && same.z == r.z && same.w == r.w);
    // scaled: the offset shrinks by the factor per axis, z/w kept
    Ray k = gather_ray(c, r, 2.0f, 4.0f);
    assert(std::fabs(k.x - 0.2f) < 1e-6f && std::fabs(k.y - 0.275f) < 1e-6f && k.z == 7 && k.w == 8);

    // a pier floor seen from a camera above it, tilted and turned: the rebuilt normal must be the
    // floor's at every scale once the rays follow the gather; without the fix it leans towards the
    // camera by an amount that grows with the scale (the issue)
    const V3 floors[] = {norm({0.0, 0.8, 0.6}), norm({0.4, 0.7, 0.3}), norm({-0.5, 0.6, 0.2})};
    for (V3 n : floors) {
        const double c = -dot(n, V3{0, 0, -600});  // through a point 600 units in front of the camera
        for (float scale : {1.0f, 1.5f, 2.0f, 3.0f}) {
            for (double u : {-0.4, 0.0, 0.3}) {
                for (double v : {-0.3, -0.1}) {
                    double fixedErr = angle_deg(rebuilt_normal(n, c, u, v, scale, true), n);
                    double bugErr = angle_deg(rebuilt_normal(n, c, u, v, scale, false), n);
                    assert(fixedErr < 0.05);
                    if (scale == 1.0f) assert(bugErr < 0.05);
                    else assert(bugErr > 1.0);
                }
            }
        }
    }
}

// what the decompiler emits for the shadow mask's inputs, cut down
const char* kMslSrc =
    "struct SupportBuffer { int4 remapped[20]; float2 tex0Scale; };\n"
    "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\n"
    "int4 R0i = int4(0);\nint4 R1i = int4(0);\nint4 R2i = int4(0);\nint4 R3i = int4(0);\n"
    "R0i = as_type<int4>(in.passParameterSem0);\n"
    "R1i = as_type<int4>(in.passParameterSem1);\n"
    "R2i = as_type<int4>(in.passParameterSem2);\n"
    "R3i = as_type<int4>(in.passParameterSem3);\n"
    "R4i.xyzw = as_type<int4>(tex0.gather(samplr0, float2(0.0001) + float2(as_type<float>(R3i.x),as_type<float>(R3i.y))).xyzw);\n"
    "}\n";
const char* kGlslSrc =
    "layout(location = 0) in vec4 passParameterSem0;\nlayout(location = 1) in vec4 passParameterSem1;\n"
    "layout(location = 2) in vec4 passParameterSem2;\nlayout(location = 3) in vec4 passParameterSem3;\n"
    "uniform vec2 uf_tex0Scale;\n"
    "void main()\n{\nivec4 R0i = ivec4(0);\nivec4 R1i = ivec4(0);\nivec4 R2i = ivec4(0);\n"
    "R0i = floatBitsToInt(passParameterSem0);\n"
    "R1i = floatBitsToInt(passParameterSem1);\n"
    "R2i = floatBitsToInt(passParameterSem2);\n"
    "R3i = floatBitsToInt(passParameterSem3);\n"
    "}\n";

// NEW-1: dP = Z0 * (dRay - ray * dot(N,dRay)/dot(N,ray)) is the derivative of the intersection
// of a changed view ray with the receiver plane through P0 = ray*Z0 with normal N.
void test_analytic_footprint_math() {
    const V3 n = norm({0.3, 0.8, 0.5});
    const V3 ray{0.2, -0.3, 1.0};
    const double z0 = 500.0;
    const V3 p0{ray.x * z0, ray.y * z0, ray.z * z0};
    for (V3 d : {V3{0.02, 0, 0}, V3{0, -0.015, 0}, V3{0.01, 0.013, 0}}) {
        const double den = dot(n, ray);
        const double c = dot(n, d);
        const V3 analytic{z0 * (d.x - ray.x * c / den), z0 * (d.y - ray.y * c / den),
                          z0 * (d.z - ray.z * c / den)};
        const double eps = 1e-5;
        const V3 r2{ray.x + d.x * eps, ray.y + d.y * eps, ray.z + d.z * eps};
        const double t2 = dot(n, p0) / dot(n, r2);
        const V3 fd{(t2 * r2.x - p0.x) / eps, (t2 * r2.y - p0.y) / eps, (t2 * r2.z - p0.z) / eps};
        const double tol = 1e-4 * std::max(1.0, std::sqrt(dot(analytic, analytic)));
        assert(std::fabs(analytic.x - fd.x) <= tol && std::fabs(analytic.y - fd.y) <= tol &&
               std::fabs(analytic.z - fd.z) <= tol);
    }
}

void test_rewrite_gather_rays() {
    const Program shadow{1u, Fix::GatherRays};
    std::string msl = kMslSrc;
    assert(rewrite(msl, shadow, true) == 2);
    assert(msl.find("R0i = as_type<int4>(in.passParameterSem0);") != std::string::npos);
    assert(msl.find("R1i = as_type<int4>(wwhd_gather_ray(in.passParameterSem0, in.passParameterSem1, supportBuffer.tex0Scale));") != std::string::npos);
    assert(msl.find("R2i = as_type<int4>(wwhd_gather_ray(in.passParameterSem0, in.passParameterSem2, supportBuffer.tex0Scale));") != std::string::npos);
    assert(msl.find("R3i = as_type<int4>(in.passParameterSem3);") != std::string::npos);
    assert(msl.find("static float4 wwhd_gather_ray(") < msl.find("fragment FragmentOut main0"));

    std::string glsl = kGlslSrc;
    assert(rewrite(glsl, shadow, false) == 2);
    assert(glsl.find("R1i = floatBitsToInt(wwhdGatherRay(passParameterSem0, passParameterSem1, uf_tex0Scale));") != std::string::npos);
    assert(glsl.find("R2i = floatBitsToInt(wwhdGatherRay(passParameterSem0, passParameterSem2, uf_tex0Scale));") != std::string::npos);
    assert(glsl.find("layout(location = 1) in vec4 passParameterSem1;") != std::string::npos);  // declarations untouched
    assert(glsl.find("vec4 wwhdGatherRay(") < glsl.find("void main("));

    std::string twin = kGlslSrc;
    assert(rewrite(twin, shadow, false, true) == 2);
    assert(twin.find("R1i = floatBitsToInt(wwhdGatherRay(passParameterSem0, passParameterSem1, abs(uf_tex0Scale)));") != std::string::npos);
    assert(twin.find("R2i = floatBitsToInt(wwhdGatherRay(passParameterSem0, passParameterSem2, abs(uf_tex0Scale)));") != std::string::npos);

    // a shader that doesn't read its rays as expected is left alone
    std::string other = "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\nR0i = as_type<int4>(in.passParameterSem0);\n}\n";
    const std::string before = other;
    assert(rewrite(other, shadow, true) == 0 && other == before);
    // nothing to do for programs without a fix
    std::string none = kMslSrc;
    assert(rewrite(none, Program{}, true) == 0 && none == kMslSrc);
}

// The light buffer's blur (issues #66, #631): both passes take the console-grid taps reading level 0,
// through the overload with the sampler's LOD bias where the shader passes one (Metal always does,
// gfx/sampler_lod_bias.h), on every sample call.
void test_light_buffer_blur() {
    for (uint64_t hash : {0x51a7ccdf69184627ull, 0x16285301a96cbf8dull}) {
        const Program blur = pixel_program_for(448, hash);
        assert(blur.fix == Fix::GuestTapsLevel0 && blur.units == 1u);
        assert(pixel_program_for(656, hash).fix == Fix::None);  // the size is part of the program
    }
    const Program blur{1u, Fix::GuestTapsLevel0};
    std::string msl = "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\n"
                      "R1f = (tex0.sample(samplr0, float2(R0f.w,R0f.x)));\nR2f = (tex0.sample(samplr0, float2(R0f.y,R0f.x)));\n}\n";
    assert(rewrite(msl, blur, true) == 2);
    assert(msl.find("wwhd_guest_sample_level0(tex0, samplr0, supportBuffer.tex0Scale, float2(R0f.w,R0f.x))") != std::string::npos);
    assert(msl.find("static float4 wwhd_guest_sample_level0(") < msl.find("fragment FragmentOut main0"));
    assert(msl.find("#define WWHD_FETCH(p) t.sample(s, p, level(0.0))") != std::string::npos);
    std::string biased = "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\n"
                         "R1f = (tex0.sample(samplr0, float2(R0f.w,R0f.x), bias(supportBuffer.tex0LodBias)));\n}\n";
    assert(rewrite(biased, blur, true) == 1);
    // the bias as a number, as in GLSL: Metal's bias() can't be read back
    assert(biased.find("wwhd_guest_sample_level0(tex0, samplr0, supportBuffer.tex0Scale, float2(R0f.w,R0f.x), "
                       "supportBuffer.tex0LodBias))") != std::string::npos);
    assert(biased.find("bias(supportBuffer.tex0LodBias)") == std::string::npos);
    assert(biased.find("wwhd_guest_sample_level0(texture2d<float> t, sampler s, float2 scale, float2 uv, float lodBias)") <
           biased.find("fragment FragmentOut main0"));
    assert(biased.find("float2 uv, float lodBias)") < biased.find("static float4 wwhd_guest_sample_level0("));  // the area fallback's
    assert(biased.find("return t.sample(s, uv, bias(lodBias));") != std::string::npos);
    std::string glsl = "void main() {\nR1f = (texture(textureUnitPS0, vec2(R0f.w,R0f.x),uf_tex0LodBias));\n}\n";
    assert(rewrite(glsl, blur, false) == 1);
    assert(glsl.find("wwhdGuestSampleLevel0(textureUnitPS0, uf_tex0Scale, vec2(R0f.w,R0f.x),uf_tex0LodBias)") != std::string::npos);
    assert(glsl.find("vec4 wwhdGuestSampleLevel0(sampler2D t, vec2 scale, vec2 uv, float lodBias)") < glsl.find("void main("));
    assert(glsl.find("vec4 wwhdAreaSample(sampler2D t, vec2 scale, vec2 uv, float lodBias)") < glsl.find("vec4 wwhdGuestSampleLevel0("));
    assert(glsl.find("#define WWHD_FETCH(p) textureLod(t, p, 0.0)") != std::string::npos);
    // the console's grid only where every guest texel covers whole host texels
    assert(glsl.find("if (any(notEqual(round(size / scale) * r, size))) return wwhdAreaSample(t, scale, uv, lodBias);") !=
           std::string::npos);
    assert(biased.find("if (any(round(size / scale) * r != size)) return wwhd_area_sample(t, s, scale, uv, lodBias);") !=
           std::string::npos);
}

// The bloom extract's taps (issue #307) go through the console-grid helper, on both of its units;
// the area helper comes along as its fallback at fractional scales.
void test_guest_taps_rewritten() {
    const Program extract{3u, Fix::GuestTaps};
    std::string glsl = "void main() {\nR2f = (texture(textureUnitPS0, vec2(R0f.x,R0f.y)));\n"
                       "R4f.x = (texture(textureUnitPS1, vec2(R0f.x,R0f.y)).x);\n}\n";
    assert(rewrite(glsl, extract, false) == 2);
    assert(glsl.find("wwhdGuestSample(textureUnitPS0, uf_tex0Scale, vec2(R0f.x,R0f.y))") != std::string::npos);
    assert(glsl.find("wwhdGuestSample(textureUnitPS1, uf_tex1Scale, vec2(R0f.x,R0f.y))") != std::string::npos);
    assert(glsl.find("vec4 wwhdAreaSample(sampler2D t, vec2 scale, vec2 uv)") < glsl.find("vec4 wwhdGuestSample("));
    assert(glsl.find("vec4 wwhdGuestSample(sampler2D t, vec2 scale, vec2 uv, float lodBias)") < glsl.find("void main("));
    assert(glsl.find("textureGrad(t, p, dx, dy)") != std::string::npos);
    std::string msl = "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\n"
                      "R2f = (tex0.sample(samplr0, float2(R0f.x,R0f.y)));\n}\n";
    assert(rewrite(msl, extract, true) == 1);
    assert(msl.find("wwhd_guest_sample(tex0, samplr0, supportBuffer.tex0Scale, float2(R0f.x,R0f.y))") != std::string::npos);
    assert(msl.find("static float4 wwhd_area_sample(") < msl.find("static float4 wwhd_guest_sample("));
    assert(msl.find("static float4 wwhd_guest_sample(") < msl.find("fragment FragmentOut main0"));
    assert(msl.find("gradient2d(dx, dy)") != std::string::npos);
    // with the sampler's LOD bias both backends scale the gradients by 2^bias (gfx/sampler_lod_bias.h)
    std::string biased = "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\n"
                         "R2f = (tex1.sample(samplr1, float2(R0f.x,R0f.y), bias(supportBuffer.tex1LodBias)));\n}\n";
    assert(rewrite(biased, extract, true) == 1);
    assert(biased.find("wwhd_guest_sample(tex1, samplr1, supportBuffer.tex1Scale, float2(R0f.x,R0f.y), "
                       "supportBuffer.tex1LodBias))") != std::string::npos);
    assert(biased.find("float2 dx = dfdx(uv) * exp2(lodBias), dy = dfdy(uv) * exp2(lodBias);") != std::string::npos);
    assert(glsl.find("vec2 dx = dFdx(uv) * exp2(lodBias), dy = dFdy(uv) * exp2(lodBias);") != std::string::npos);
}

// Where the console-grid helpers take the console's grid: whole scales whose sizes are exact
// multiples of the guest's. Fractional scales and sizes rounded up from a scale just off a whole
// number take the area helper; scale 1 the game's own sample.
void test_console_grid_fallback() {
    assert(on_console_grid(1920, 1080, 2.0f, 2.0f));
    assert(on_console_grid(2880, 1620, 3.0f, 3.0f));
    assert(on_console_grid(16, 8, 2.0f, 2.0f));  // a small target
    assert(!on_console_grid(960, 540, 1.0f, 1.0f));
    assert(!on_console_grid(1440, 810, 1.5f, 1.5f));    // 1.5x
    assert(!on_console_grid(2400, 1350, 2.5f, 2.5f));   // rounds to k = 3
    assert(!on_console_grid(2160, 1215, 2.25f, 2.25f));  // dynamic resolution at 75% of 3x
    assert(!on_console_grid(1925, 1083, 2.005f, 2.005f));  // 960 x 540 rounded up at 2.005
    assert(!on_console_grid(1920, 1083, 2.0f, 2.005f));    // either axis
    // the shaders test the same, in every console-grid helper of both languages
    const Program both{1u, Fix::GuestTaps}, level0{1u, Fix::GuestTapsLevel0};
    for (bool msl : {false, true}) {
        const std::string guard = msl ? "    if (any(round(size / scale) * r != size)) return wwhd_area_sample(t, s, scale, uv"
                                      : "    if (any(notEqual(round(size / scale) * r, size))) return wwhdAreaSample(t, scale, uv";
        for (const Program& p : {both, level0}) {
            std::string src = msl ? "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\nR1f = (tex0.sample(samplr0, uv));\n}\n"
                                  : "void main() {\nR1f = (texture(textureUnitPS0, uv));\n}\n";
            assert(rewrite(src, p, msl) == 1);
            int guards = 0;
            for (size_t at = src.find(guard); at != std::string::npos; at = src.find(guard, at + 1)) guards++;
            assert(guards == 4);  // two helpers with and two without the bias
        }
    }
}

// The lit materials' depth-aware upsample of the half-size light buffer: the units they gather from,
// and their grid uniform scaled to the buffer's real size.
void test_gather_grid() {
    assert(gathered_units("R9f = (textureGather(textureUnitPS1, vec2(0.0001) + vec2(R11f.x,R11f.y)).xyzw);\n"
                          "R4f = texture(textureUnitPS2, vec2(R4f.x,R4f.w));\n", false) == 2u);
    assert(gathered_units("R9f = tex1.gather(samplr1, float2(R11f.x,R11f.y));\nR2 = tex12.gather(samplr12, uv);\n", true) ==
           ((1u << 1) | (1u << 12)));
    assert(gathered_units("R9f = (textureGather(textureUnitPS10, uv));\n", false) == 1u << 10);  // not unit 1
    assert(gathered_units("R1f = texture(textureUnitPS0, uv);\n", false) == 0);

    // remapped[0] something else, [1] the grid of a 640x360 buffer (the console's 1280x720 screen)
    float u[8] = {380.0f, 0.005f, 905.0f, 1.0f / 350.0f, 1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f};
    assert(scale_gather_grid(u, 2, 640, 360, 1.0f, 1.0f) == 0 && u[4] == 1280.0f);  // 1x: unchanged
    assert(scale_gather_grid(u, 2, 960, 540, 3.0f, 3.0f) == 0 && u[4] == 1280.0f);  // another buffer's size
    assert(scale_gather_grid(u, 2, 640, 360, 3.0f, 3.0f) == 1);
    assert(u[0] == 380.0f && u[3] == 1.0f / 350.0f);
    assert(u[4] == 3840.0f && u[5] == 2160.0f);
    assert(std::fabs(u[6] * 3840.0f - 1.0f) < 1e-6f && std::fabs(u[7] * 2160.0f - 1.0f) < 1e-6f);
    assert(scale_gather_grid(u, 2, 640, 360, 3.0f, 3.0f) == 0);  // scaled once
    assert(scale_gather_grid(nullptr, 2, 640, 360, 3.0f, 3.0f) == 0);
}

// Depth-aware shadow softening (render::shadow_edges): the mask's twin translation writes a depth key into
// A, and the chain's Gaussian weighs every sample by it when the renderer negates the tex0 scale.
void test_shadow_edges() {
    // the mask's farthest-depth position and its export, as decompiled
    const std::string farthest = "R2i.z = floatBitsToInt(mul_nonIEEE1(intBitsToFloat(backupReg1i), -(intBitsToFloat(uf_remappedPS[0].x))));\n";
    std::string mask = std::string(kGlslSrc);
    mask.insert(mask.rfind("}"), farthest + "passPixelColor0 = vec4(intBitsToFloat(R4i.x), intBitsToFloat(R4i.y), "
                                            "intBitsToFloat(R4i.z), intBitsToFloat(R4i.x));\n");
    // the game's translation: the rays only, the game's mask otherwise (its twins' translation can be keyed)
    std::string game = mask;
    assert(rewrite(game, Program{1u, Fix::GatherRays}, false) == 2);
    assert(game.find("wwhd") != std::string::npos && game.find("wwhdOwnDepth") == std::string::npos &&
           game.find("wwhdShadowKey") == std::string::npos && game.find("uf_tex0Scale.x < 0.0") == std::string::npos);
    assert(shadow_keyable(game) && game.find("wwhdShadowKey") == std::string::npos);
    // the twins' translation: the pixel's own depth for the lookup, and its key in A (B, a shadow term the
    // materials read, is kept), with no test of the scale's sign
    assert(rewrite(mask, Program{1u, Fix::GatherRays}, false, true) == 2);
    assert(mask.find(farthest + "R2i.z = floatBitsToInt(wwhdOwnDepth(textureUnitPS0, "
                                "intBitsToFloat(uf_remappedPS[0].x), intBitsToFloat(uf_remappedPS[0].y)));") != std::string::npos);
    // the key at 16 bits: the fraction of a step in R, the 8-bit steps in A
    assert(mask.find("vec2 wwhdKey = wwhdShadowKey(intBitsToFloat(R2i.z));\npassPixelColor0 = vec4(wwhdKey.x, "
                     "intBitsToFloat(R4i.y), intBitsToFloat(R4i.z), wwhdKey.y);") != std::string::npos);
    assert(mask.find("uf_tex0Scale.x < 0.0") == std::string::npos);
    assert(mask.find("float wwhdOwnDepth(") < mask.find("void main(") && mask.find("vec2 wwhdShadowKey(") < mask.find("void main("));
    assert(mask.find("wwhdOwnNormal(textureUnitPS0") == std::string::npos);  // no normal line: the game's normal
    // the twin is smaller than the scene (kShadowTwinScale): each pixel takes its depth from one scene pixel, by
    // division (exact for 0.75), and its rays move to that pixel's centre in the main body only
    assert(kShadowTwinScale == 0.75f);
    assert(mask.find("ivec2(gl_FragCoord.xy / 0.750000 + 0.001)") != std::string::npos);
    assert(mask.find("vec2 wwhdShift = (floor(gl_FragCoord.xy / 0.750000 + 0.001) + 0.5) * 0.750000 - gl_FragCoord.xy;") >
           mask.find("void main("));
    assert(mask.find("vec4 wwhdSem0 = passParameterSem0 + dFdx(passParameterSem0) * wwhdShift.x + "
                     "dFdy(passParameterSem0) * wwhdShift.y;") != std::string::npos);
    assert(mask.find("in vec4 passParameterSem0;") != std::string::npos);  // declarations untouched
    assert(mask.find("R0i = floatBitsToInt(wwhdSem0);") != std::string::npos);
    // with the normal line: N rebuilt from the pixel's own side of a silhouette
    const std::string normal = "R126i.z = floatBitsToInt(mul_nonIEEE(intBitsToFloat(R126i.z), intBitsToFloat(PS0i)));\n";
    std::string withNormal = std::string(kGlslSrc);
    withNormal.insert(withNormal.rfind("}"), farthest + normal + "passPixelColor0 = vec4(intBitsToFloat(R4i.x), "
                                             "intBitsToFloat(R4i.y), intBitsToFloat(R4i.z), intBitsToFloat(R4i.x));\n");
    assert(rewrite(withNormal, Program{1u, Fix::GatherRays}, false, true) == 2);
    assert(withNormal.find(normal + "{\nvec3 wwhdN = wwhdOwnNormal(textureUnitPS0, ") != std::string::npos);
    assert(withNormal.find("R127i.x = floatBitsToInt(wwhdN.x); R127i.y = floatBitsToInt(wwhdN.y); "
                           "R126i.z = floatBitsToInt(wwhdN.z);") != std::string::npos);
    assert(withNormal.find("vec3 wwhdOwnNormal(") < withNormal.find("void main("));
    assert(withNormal.find("wwhdShadowKey(intBitsToFloat(R2i.z))") != std::string::npos);
    // the export in the NaN guard (finiteColorOutputs): keyed, and the key's export guarded too
    std::string guarded = std::string(kGlslSrc);
    guarded.insert(guarded.rfind("}"), farthest + "passPixelColor0 = wwhd_finite(vec4(intBitsToFloat(R4i.x), "
                                                  "intBitsToFloat(R4i.y), intBitsToFloat(R4i.z), intBitsToFloat(R4i.x)));\n");
    assert(shadow_keyable(guarded) && rewrite(guarded, Program{1u, Fix::GatherRays}, false, true) == 2);
    assert(guarded.find("vec2 wwhdKey = wwhdShadowKey(intBitsToFloat(R2i.z));\npassPixelColor0 = wwhd_finite(vec4(wwhdKey.x, "
                        "intBitsToFloat(R4i.y), intBitsToFloat(R4i.z), wwhdKey.y));") != std::string::npos);
    std::string noExport = kGlslSrc;  // another export: the rays are still fixed, no key
    assert(!shadow_keyable(noExport));
    assert(rewrite(noExport, Program{1u, Fix::GatherRays}, false, true) == 2 && noExport.find("wwhdShadowKey") == std::string::npos);

    // the horizontal Gaussian as decompiled: three taps, the centre first
    const std::string blur =
        "void main()\n{\nR0f = passParameterSem0;\n"
        "R1f.xyzw = (texture(textureUnitPS0, vec2(R0f.w,R0f.x)).xyzw);\n"
        "R2f.xyzw = (texture(textureUnitPS0, vec2(R0f.y,R0f.x)).xyzw);\n"
        "R0f.xyzw = (texture(textureUnitPS0, vec2(R0f.z,R0f.x)).xyzw);\n"
        "R0f.x = R0f.x * intBitsToFloat(0x3eb4b4b5) + R123f.w;\n"
        "passPixelColor0 = vec4(R0f.x, R0f.y, R0f.z, R0f.w);\n}\n";
    // the game's own translation: the console-grid taps alone, as before the option (Original runs none of the twin code)
    std::string gameBlur = blur, plain = blur;
    assert(rewrite(gameBlur, Program{1u, Fix::GuestTapsLevel0}, false) == 3 && rewrite_area_taps(plain, 1u, false, true) == 3);
    assert(gameBlur == plain && gameBlur.find("wwhdEdge") == std::string::npos &&
           gameBlur.find("uf_tex0Scale.x < 0.0") == std::string::npos);
    // the twins' translation
    std::string glsl = blur;
    assert(rewrite(glsl, Program{1u, Fix::GuestTapsLevel0}, false, true) == 3);
    for (const char* tap : {"wwhdEdgeTap(textureUnitPS0, uf_tex0Scale, 0, vec2(R0f.w,R0f.x))",
                            "wwhdEdgeTap(textureUnitPS0, uf_tex0Scale, 1, vec2(R0f.y,R0f.x))",
                            "wwhdEdgeTap(textureUnitPS0, uf_tex0Scale, 2, vec2(R0f.z,R0f.x))"})
        assert(glsl.find(tap) != std::string::npos);
    // without the decompiler's padding (another uniform layout): no hybrid weight, both ways
    assert(glsl.find("passPixelColor0 = uf_tex0Scale.x < 0.0 ? wwhdEdgeBlur(textureUnitPS0, abs(uf_tex0Scale), 0.0) : "
                     "vec4(R0f.x, R0f.y, R0f.z, R0f.w);") != std::string::npos);
    assert(glsl.find("return wwhdGuestSampleLevel0(t, abs(scale), uv);") != std::string::npos);  // positive: as before
    // negated: the game's tap is not read, only its position kept for the edge blur
    assert(glsl.find("wwhdTapUv[i] = uv;\n    if (scale.x < 0.0) return vec4(0.0);\n    return wwhdGuestSampleLevel0(") !=
           std::string::npos);
    assert(glsl.find("vec4 wwhdAreaSample(sampler2D t") < glsl.find("vec4 wwhdEdgeTap("));
    assert(glsl.find("vec4 wwhdEdgeBlur(") < glsl.find("void main("));
    assert(glsl.find("min(abs(plain), abs(cont))") != std::string::npos && glsl.find("r.xw = own.xw;") != std::string::npos);
    assert(glsl.find("return v.w + v.x / 255.0;") != std::string::npos);  // the key at 16 bits
    // the key is compared with the pixel's surface continued (its slope), on whole texels
    assert(glsl.find("float wwhdKeySlope(") < glsl.find("vec4 wwhdEdgeBlur(") &&
           glsl.find("dot(slope, vec2(q - ivec2(gl_FragCoord.xy)))") != std::string::npos);
    assert(glsl.find("vec4 v = texture(t, ") == std::string::npos);
    // a texel behind the pixel's surface keeps at least the hybrid weight (one-sided)
    assert(glsl.find("plain > 0.0 && cont > 0.0 ? max(keep, rims) : keep") != std::string::npos);
    assert(rims_offset(glsl, 16) == -1);  // nothing to write
    // with the padding, the weight comes from the decompiler's padding before uf_tex0Scale
    const std::string block = "layout(set = 1, binding = 1) uniform ufBlock\n{\nuniform vec4 uf_fragCoordScaleCompatPadding;\n"
                              "uniform vec2 uf_tex0Scale;\n};\n";
    {
        std::string padded = block + blur;
        assert(rewrite(padded, Program{1u, Fix::GuestTapsLevel0}, false, true) == 3);
        assert(padded.find("passPixelColor0 = uf_tex0Scale.x < 0.0 ? wwhdEdgeBlur(textureUnitPS0, abs(uf_tex0Scale), "
                           "clamp(uf_fragCoordScaleCompatPadding.x, 0.0, 1.0)) : vec4(R0f.x, R0f.y, R0f.z, R0f.w);") !=
               std::string::npos);
        assert(rims_offset(padded, 16) == 0 && rims_offset(padded, 48) == 32 && rims_offset(padded, 8) == -1);
    }
    // the export in the NaN guard (finiteColorOutputs): the edge blur's export guarded too
    {
        std::string guarded = blur;
        const std::string out = "passPixelColor0 = vec4(R0f.x, R0f.y, R0f.z, R0f.w);";
        guarded.replace(guarded.find(out), out.size(), "passPixelColor0 = wwhd_finite(vec4(R0f.x, R0f.y, R0f.z, R0f.w));");
        assert(rewrite(guarded, Program{1u, Fix::GuestTapsLevel0}, false, true) == 3);
        assert(guarded.find("passPixelColor0 = wwhd_finite(uf_tex0Scale.x < 0.0 ? wwhdEdgeBlur(textureUnitPS0, "
                            "abs(uf_tex0Scale), 0.0) : vec4(R0f.x, R0f.y, R0f.z, R0f.w));") != std::string::npos);
    }
    // taps that add the sampler's LOD bias (gfx/sampler_lod_bias.h, MoltenVK) go through the overload taking it
    {
        std::string biased = blur;
        const std::string bias = ",uf_tex0LodBias)";
        for (size_t at = biased.find(").xyzw);"); at != std::string::npos; at = biased.find(").xyzw);", at + bias.size()))
            biased.replace(at, 1, bias);
        assert(rewrite(biased, Program{1u, Fix::GuestTapsLevel0}, false, true) == 3);
        assert(biased.find("wwhdEdgeTap(textureUnitPS0, uf_tex0Scale, 0, vec2(R0f.w,R0f.x),uf_tex0LodBias)") !=
               std::string::npos);
        assert(biased.find("vec4 wwhdEdgeTap(sampler2D t, vec2 scale, int i, vec2 uv, float lodBias)") <
               biased.find("void main("));
        assert(biased.find("return wwhdGuestSampleLevel0(t, abs(scale), uv, lodBias);") != std::string::npos);
    }
    // Metal keeps the console-grid taps only
    std::string msl = "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\n"
                      "R1f = (tex0.sample(samplr0, float2(R0f.w,R0f.x)));\n}\n";
    assert(rewrite(msl, Program{1u, Fix::GuestTapsLevel0}, true) == 1 && msl.find("wwhd_guest_sample_level0(tex0") != std::string::npos);
    // a different blur body is left with the console-grid taps
    std::string two = "void main() {\nR1f = (texture(textureUnitPS0, vec2(R0f.w,R0f.x)));\n"
                      "passPixelColor0 = vec4(R0f.x, R0f.y, R0f.z, R0f.w);\n}\n";
    assert(rewrite(two, Program{1u, Fix::GuestTapsLevel0}, false, true) == 1 && two.find("wwhdEdge") == std::string::npos);
    assert(two.find("passPixelColor0 = vec4(R0f.x, R0f.y, R0f.z, R0f.w);") != std::string::npos);
}

// Built-in always-on footprint-aware sun-shadow lookup: pure config/plan math and the generated
// helper rewrite. Both dithered calls must be found and rewritten; anything else is untouched.
void test_shadow_filter_rewrite() {
    const ShadowFilterConfig low = shadow_filter_config(1024);
    const ShadowFilterConfig high = shadow_filter_config(2048);
    assert(low.taps == 8 && low.minorTaps == 2 && std::fabs(low.strength - 1.0f) < 1e-6f);
    assert(high.taps == 12 && high.minorTaps == 2 && std::fabs(high.strength - 1.25f) < 1e-6f);
    assert(shadow_filter_config(512).taps == 8 && shadow_filter_config(4096).taps == 12);

    ShadowFootprintPlan near = shadow_footprint_plan(1.0f, 0.0f, 0.0f, 1.0f, low);
    assert(std::fabs(near.major - 1.0f) < 1e-5f && near.lineTaps == 1 && !near.grid);
    ShadowFootprintPlan an = shadow_footprint_plan(4.21f, 0.0f, 0.0f, 1.02f, low);
    assert(!an.grid && an.lineTaps == 8 && std::fabs(an.supportMajor - 4.21f) < 1e-3f &&
           std::fabs(an.spacingMajor - (2.21f / 7.0f)) < 1e-4f);
    ShadowFootprintPlan capped = shadow_footprint_plan(40.0f, 0.0f, 0.0f, 1.0f, low);
    assert(capped.spacingMajor == 1.0f && std::fabs(capped.supportMajor - 9.0f) < 1e-5f);
    // middle/far normal-blur boost widens the same-tap kernel (capped at taps+1)
    ShadowFilterConfig coarse = low;
    coarse.strength *= kShadowCoarseStrength;
    assert(std::fabs(kShadowCoarseStrength - 1.5f) < 1e-6f);
    ShadowFootprintPlan boosted = shadow_footprint_plan(6.0f, 0.0f, 0.0f, 1.0f, coarse);
    ShadowFootprintPlan plain = shadow_footprint_plan(6.0f, 0.0f, 0.0f, 1.0f, low);
    assert(std::fabs(boosted.supportMajor - 8.0f) < 1e-4f && boosted.supportMajor > plain.supportMajor + 1.5f);
    assert(boosted.lineTaps == plain.lineTaps);  // same compare count, no extra taps
    ShadowFootprintPlan both = shadow_footprint_plan(4.0f, 0.0f, 0.0f, 4.0f, low);
    assert(both.grid && both.gridMinorTaps == 2 && std::fabs(both.supportMajor - 4.0f) < 1e-4f);
    ShadowFootprintPlan just2 = shadow_footprint_plan(2.0f, 0.0f, 0.0f, 2.0f, low);
    ShadowFootprintPlan justOver = shadow_footprint_plan(2.05f, 0.0f, 0.0f, 2.05f, low);
    assert(!just2.grid && justOver.grid && justOver.spacingMinor < 0.1f);

    const std::string mask =
        "uniform sampler2DArrayShadow textureUnitPS1;\n"
        "void main() {\n"
        "ivec4 R0i = ivec4(0); ivec4 R1i = ivec4(0); ivec4 R2i = ivec4(0); ivec4 R3i = ivec4(0); ivec4 R127i = ivec4(0);\n"
        "R0i.x = floatBitsToInt(intBitsToFloat(R127i.z) + intBitsToFloat(R127i.w));\n"
        "PV0ix = floatBitsToInt(20.0 * intBitsToFloat(R2i.w));\n"
        "R3i.x = floatBitsToInt(texture(textureUnitPS1, vec4(intBitsToFloat(R3i.x),intBitsToFloat(R3i.y),intBitsToFloat(R3i.z),intBitsToFloat(R3i.w))));\n"
        "R0i.x = floatBitsToInt(texture(textureUnitPS1, vec4(intBitsToFloat(R0i.x),intBitsToFloat(R0i.y),intBitsToFloat(R0i.z),intBitsToFloat(R0i.w))));\n"
        "}\n";
    std::string src = mask;
    assert(rewrite_shadow_area(src, 1.0f / 1024.0f, low) == 2);
    assert(src.find("float wwhdShadowWide(sampler2DArrayShadow t, vec4 p, vec2 baseUv)") < src.find("void main("));
    assert(src.find("float wwhdShadowBox(sampler2DArrayShadow t, vec4 p, vec2 grad, float ts)") < src.find("void main("));
    assert(src.find("float wwhdShadowKernel(sampler2DArrayShadow t, vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy)") < src.find("void main("));
    assert(src.find("float wwhdShadowReceiverBias(vec2 dx, vec2 dy, float dwdx, float dwdy, float radius)") < src.find("void main("));
    assert(src.find("const float texels = 1024;") != std::string::npos);
    assert(src.find("const int taps = 8;") != std::string::npos);
    assert(src.find("const int minorTaps = 2;") != std::string::npos);
    assert(src.find("const float strength = 1.00;") != std::string::npos);
    assert(src.find("const bool wwhdCoarseBox = true;") != std::string::npos);
    assert(src.find("const bool wwhdReceiverBias = true;") != std::string::npos);
    assert(src.find("const bool wwhdPerTapBias = true;") != std::string::npos);
    assert(src.find("grad = wwhdShadowGrad(dx, dy, dwdx, dwdy);") != std::string::npos);
    assert(src.find("p.w -= wwhdShadowReceiverBias(dx, dy, dwdx, dwdy, biasRadius);") != std::string::npos);
    assert(src.find("return w + clamp(dot(grad, o), -0.005, 0.005) - (2.0 / 65535.0);") != std::string::npos);
    assert(src.find("if (wwhdReceiverBias && p.z < 1.5)") == std::string::npos);
    assert(src.find("float floorBias = 2.0 / 65535.0;") != std::string::npos);
    assert(src.find("if (abs(det) < 1e-12) return floorBias;") != std::string::npos);
    assert(src.find("return min((abs(gu) + abs(gv)) * radius + floorBias, 0.005);") != std::string::npos);
    assert(src.find("const bool coarse = false;") != std::string::npos);
    assert(src.find("const bool coarse = wwhdCoarseBox;") != std::string::npos);
    assert(src.find("float boxLimit = 2.0 + 1.0 / strength;") != std::string::npos);
    assert(src.find("if (box5 && smax <= 4.0) return wwhdShadowBox5(t, p, grad, ts);") != std::string::npos);
    assert(src.find("const bool box5 = wwhdCoarseBox && p.z < 1.5;") != std::string::npos);
    assert(src.find("if (coarse && smax <= boxLimit - 0.5) return wwhdShadowBox(t, p, grad, ts);") != std::string::npos);
    assert(src.find("wide = mix(wwhdShadowBox(t, p, grad, ts), wide, w);") != std::string::npos);
    assert(src.find("axis = normalize(v);") != std::string::npos);
    assert(src.find("float eu = length(vec2(dx.x, dy.x));") == std::string::npos);
    assert(src.find("float ev = length(vec2(dx.y, dy.y));") == std::string::npos);
    assert(src.find("int gridN = (taps >= 12) ? 4 : 3;") == std::string::npos);
    assert(src.find("bool alongU = eu >= ev;") == std::string::npos);
    assert(src.find("axis = normalize(v);") != std::string::npos);
    // The Dev tab's shadow stability option can bake the coarse box off (A/B).
    std::string noBox = mask;
    assert(rewrite_shadow_area(noBox, 1.0f / 1024.0f, low, 0.0f, false) == 2);
    assert(noBox.find("const bool wwhdCoarseBox = false;") != std::string::npos);
    assert(noBox.find("const bool coarse = wwhdCoarseBox;") == std::string::npos);
    assert(noBox.find("const bool wwhdPerTapBias = false;") != std::string::npos);
    // Consistent shadow detail off bakes the receiver-plane bias off (A/B).
    std::string noBias = mask;
    assert(rewrite_shadow_area(noBias, 1.0f / 1024.0f, low, 0.0f, true, low, 1.0f, false) == 2);
    assert(noBias.find("const bool wwhdReceiverBias = false;") != std::string::npos);
    assert(noBias.find("const bool wwhdPerTapBias = false;") != std::string::npos);
    assert(src.find("vec2 dx = dUvX * texels;") != std::string::npos && src.find("vec2 dy = dUvY * texels;") != std::string::npos);
    assert(src.find("return wwhdShadowKernel(t, wwhdShadowLayerUv(p), dFdx(baseUv), dFdy(baseUv), dFdx(p.w), dFdy(p.w));") != std::string::npos);
    assert(src.find("float wwhdShadowKernelNear(sampler2DArrayShadow t, vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy)") != std::string::npos);
    assert(src.find("float wwhdShadowKernelCoarse(sampler2DArrayShadow t, vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy)") != std::string::npos);
    assert(src.find("if (p.z > 0.5) return wwhdShadowKernelCoarse(t, p, dUvX, dUvY, dwdx, dwdy);") != std::string::npos);
    // Near-only 2x: near keeps the 2048 allocation; middle/far use a 1024 effective map with a
    // 0.5 UV ratio and the 1024 filter config.
    std::string layered = mask;
    assert(rewrite_shadow_area(layered, 1.0f / 2048.0f, high, 0.0f, true, low, 0.5f) == 2);
    assert(layered.find("const float wwhdCoarseUvRatio = 0.5;") != std::string::npos);
    assert(layered.find("const float texels = 2048;") != std::string::npos);
    assert(layered.find("const float texels = 1024;") != std::string::npos);
    assert(layered.find("const int taps = 12;") != std::string::npos);
    assert(layered.find("const int taps = 8;") != std::string::npos);
    assert(layered.find("const float strength = 1.25;") != std::string::npos);
    assert(layered.find("const float strength = 1.00;") != std::string::npos);
    assert(layered.find("if (p.z > 0.5) p.xy *= wwhdCoarseUvRatio;") != std::string::npos);
    assert(src.find("wwhdShadowWide(textureUnitPS1, vec4(intBitsToFloat(R3i.x),intBitsToFloat(R3i.y),intBitsToFloat(R3i.z),intBitsToFloat(R3i.w)), vec2(intBitsToFloat(R127i.z), intBitsToFloat(R127i.w)))") != std::string::npos);
    assert(src.find("texture(textureUnitPS1") == std::string::npos);
    assert(src.find("wwhdShadowWideD") != std::string::npos && src.find("wwhdShadowProject") == std::string::npos);
    // NEW-1 analytic footprint path: present when the receiver rewrite ran (stability on).
    std::string analyticMask = mask;
    analyticMask.insert(analyticMask.find("void main() {") + std::strlen("void main() {\n"),
                        "vec3 wwhdReceiverPdX = vec3(0.0); vec3 wwhdReceiverPdY = vec3(0.0); float wwhdReceiverPlane = 0.0;\n");
    assert(rewrite_shadow_area(analyticMask, 1.0f / 1024.0f, low) == 2);
    assert(analyticMask.find("wwhdShadowAnalyticDx") != std::string::npos);
    assert(analyticMask.find("wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[6]") != std::string::npos);
    assert(analyticMask.find("wwhdShadowWideD(textureUnitPS1") != std::string::npos);
    assert(analyticMask.find("wwhdShadowWide(textureUnitPS1") == std::string::npos);
    // P0 sub-option toggles: fixed-axis off restores the legacy eigen-axis footprint kernel;
    // per-tap off bakes the legacy centre bias.
    std::string legacyAxis = mask;
    assert(rewrite_shadow_area(legacyAxis, 1.0f / 1024.0f, low, 0.0f, true, low, 1.0f, true, 0.0f, false, true) == 2);
    assert(legacyAxis.find("const bool wwhdFixedAxis = false;") != std::string::npos);
    assert(legacyAxis.find("const int minorTaps = 2;") != std::string::npos);
    assert(legacyAxis.find("axis = normalize(v);") != std::string::npos);
    assert(legacyAxis.find("float eu = length(vec2(dx.x, dy.x));") == std::string::npos);
    std::string legacyBias = mask;
    assert(rewrite_shadow_area(legacyBias, 1.0f / 1024.0f, low, 0.0f, true, low, 1.0f, true, 0.0f, true, false) == 2);
    assert(legacyBias.find("const bool wwhdPerTapBias = false;") != std::string::npos);
    assert(legacyBias.find("p.w -= wwhdShadowReceiverBias(dx, dy, dwdx, dwdy, biasRadius);") != std::string::npos);

    // The normal-offset-removed variant is the same lookup shape and also rewrites.
    std::string noNormal = mask;
    assert(rewrite_shadow_normal_offset_off(noNormal));
    assert(noNormal.find("PV0ix = 0;") != std::string::npos);
    assert(noNormal.find("floatBitsToInt(20.0 * intBitsToFloat(") == std::string::npos);
    assert(rewrite_shadow_area(noNormal, 1.0f / 1024.0f, low) == 2);
    // Diagnostic mask Gaussian blur off: the center tap (R1f) is returned unchanged.
    std::string blur = "void main() {\nvec4 R0f = passParameterSem0; vec4 R1f = vec4(0.0);\n"
                       "R1f.xyzw = (wwhdGuestSampleLevel0(textureUnitPS0, uf_tex0Scale, vec2(R0f.x,R0f.w)).xyzw);\n"
                       "passPixelColor0 = vec4(R0f.x, R0f.y, R0f.z, R0f.w);\n}\n";
    assert(rewrite_shadow_blur_off(blur));
    assert(blur.find("passPixelColor0 = R1f;") != std::string::npos);
    std::string blurOther = "void main() {\npassPixelColor0 = vec4(R0f.x, R0f.y, R0f.z, R0f.w);\n}\n";
    const std::string blurOtherBefore = blurOther;
    assert(!rewrite_shadow_blur_off(blurOther) && blurOther == blurOtherBefore);
    // Invalid config, one call, missing base UV, or missing expected shape: unchanged.
    ShadowFilterConfig off{};
    std::string offSrc = mask;
    assert(rewrite_shadow_area(offSrc, 1.0f / 1024.0f, off) == 0 && offSrc == mask);
    std::string noBase = mask;
    noBase.replace(noBase.find("intBitsToFloat(R127i.z)"), std::strlen("intBitsToFloat(R127i.z)"),
                   "intBitsToFloat(R999i.z)");
    const std::string before = noBase;
    assert(rewrite_shadow_area(noBase, 1.0f / 1024.0f, low) == 0 && noBase == before);

    // Near/middle crossfade rewrite: requires the exact mask statement/marker shape and leaves the
    // existing output algebra (both compare slots get the mixed value) intact.
    const std::string crossMask =
        "uniform sampler2DArrayShadow textureUnitPS1;\n"
        "void main() {\n"
        "ivec4 R0i = ivec4(0); ivec4 R1i = ivec4(0); ivec4 R2i = ivec4(0); ivec4 R3i = ivec4(0); ivec4 R127i = ivec4(0);\n"
        "R0i.x = floatBitsToInt(intBitsToFloat(R127i.z) + intBitsToFloat(R127i.w));\n"
        "PV0ix = floatBitsToInt(20.0 * intBitsToFloat(R2i.w));\n"
        "predResult = (intBitsToFloat(R0i.w) == 0.0);\n"
        "R3i.x = floatBitsToInt(texture(textureUnitPS1, vec4(intBitsToFloat(R3i.x),intBitsToFloat(R3i.y),intBitsToFloat(R3i.z),intBitsToFloat(R3i.w))));\n"
        "R0i.x = floatBitsToInt(texture(textureUnitPS1, vec4(intBitsToFloat(R0i.x),intBitsToFloat(R0i.y),intBitsToFloat(R0i.z),intBitsToFloat(R0i.w))));\n"
        "}\n";
    std::string cross = crossMask;
    assert(rewrite_shadow_area(cross, 1.0f / 1024.0f, low, kShadowCrossfadeBand) == 2);
    assert(cross.find("vec4 wwhdShadowP = vec4(0.0);") != std::string::npos);
    assert(cross.find("wwhdShadowP = vec4(intBitsToFloat(R0i.x), intBitsToFloat(R0i.y), intBitsToFloat(R0i.z), 1.0);") <
           cross.find("wwhdShadowProject(wwhdShadowP, uf_remappedPS[6]"));
    assert(cross.find("vec4 wwhdShadowProject(vec4 p, ivec4 r0, ivec4 r1, ivec4 r2, ivec4 r3)") < cross.find("void main("));
    assert(cross.find("float wwhdShadowWideD(sampler2DArrayShadow t, vec4 p, vec2 dUvX, vec2 dUvY, float dwdx, float dwdy)") < cross.find("void main("));
    assert(cross.find("all(equal(wwhd_q2, wwhd_q1)) ? wwhd_s1 : wwhdShadowWide(") != std::string::npos);
    assert(cross.find("wwhdShadowProject(wwhdShadowP, uf_remappedPS[10], uf_remappedPS[11], uf_remappedPS[12], uf_remappedPS[13])") !=
           std::string::npos);
    assert(cross.find("float wwhdDz0x = dFdx(wwhdProj0.z);") != std::string::npos);
    assert(cross.find("float wwhdDz1y = dFdy(wwhdProj1.z);") != std::string::npos);
    assert(cross.find("float wwhdT1 = intBitsToFloat(uf_remappedPS[1].x);") != std::string::npos);
    assert(cross.find("float wwhdT2 = intBitsToFloat(uf_remappedPS[2].x);") != std::string::npos);
    assert(cross.find("float wwhdT3 = intBitsToFloat(uf_remappedPS[3].x);") != std::string::npos);
    assert(cross.find("float wwhdT = min(wwhdT1, min(wwhdT2, wwhdT3));") != std::string::npos);
    assert(cross.find("float wwhdHalf = max(2.0, 0.1 * wwhdT);") != std::string::npos);
    assert(cross.find("float wwhdAltDwx = (wwhdLayer == 0) ? wwhdDz1x : wwhdDz0x;") != std::string::npos);
    assert(cross.find("wwhdShadowWideD(textureUnitPS1, wwhdAltQ1, wwhdAltDx, wwhdAltDy, wwhdAltDwx, wwhdAltDwy)") != std::string::npos);
    assert(cross.find("wwhdMix = mix(wwhdMix, wwhdAltMix, wwhdBlend);") != std::string::npos);
    assert(cross.find("R3i.x = floatBitsToInt(wwhdMix);") != std::string::npos);
    assert(cross.find("R0i.x = floatBitsToInt(wwhdMix);") != std::string::npos);
    assert(cross.find("texture(textureUnitPS1") == std::string::npos);
    // NEW-1 combined with crossfade.
    std::string analyticCross = crossMask;
    analyticCross.insert(analyticCross.find("void main() {") + std::strlen("void main() {\n"),
                         "vec3 wwhdReceiverPdX = vec3(0.0); vec3 wwhdReceiverPdY = vec3(0.0); float wwhdReceiverPlane = 0.0;\n");
    assert(rewrite_shadow_area(analyticCross, 1.0f / 1024.0f, low, kShadowCrossfadeBand) == 2);
    assert(analyticCross.find("wwhdShadowProjDeriv(wwhdReceiverPdX, uf_remappedPS[6]") != std::string::npos);
    assert(analyticCross.find("wwhdPrimDx = wwhdAn0x.xy") != std::string::npos);
    assert(analyticCross.find("wwhdShadowWideD(textureUnitPS1, vec4(intBitsToFloat(R3i.x)") != std::string::npos);
    assert(analyticCross.find("all(equal(wwhd_q2, wwhd_q1)) ? wwhd_s1 : wwhdShadowWideD(") != std::string::npos);
    assert(analyticCross.find("vec2 wwhdDx0 = dFdx(wwhdProj0.xy);") != std::string::npos);
    // Middle/far crossfade (stability option on, Consistent shadow detail off): only layers 1/2,
    // the median threshold, the second cascade projection, and the middle-side lit fallback.
    std::string farCross = crossMask;
    assert(rewrite_shadow_area(farCross, 1.0f / 1024.0f, low, 0.0f, true, low, 1.0f, true,
                               kShadowFarCrossfadeBand) == 2);
    assert(farCross.find("vec4 wwhdProj0") == std::string::npos);
    assert(farCross.find("wwhdShadowProject(wwhdShadowP, uf_remappedPS[10], uf_remappedPS[11], uf_remappedPS[12], uf_remappedPS[13])") !=
           std::string::npos);
    assert(farCross.find("wwhdShadowProject(wwhdShadowP, uf_remappedPS[14], uf_remappedPS[15], uf_remappedPS[16], uf_remappedPS[17])") !=
           std::string::npos);
    assert(farCross.find("vec2 wwhdDx2 = dFdx(wwhdProj2.xy);") != std::string::npos);
    assert(farCross.find("float wwhdDz2y = dFdy(wwhdProj2.z);") != std::string::npos);
    assert(farCross.find("float wwhdTF = max(min(wwhdT1, wwhdT2), min(max(wwhdT1, wwhdT2), wwhdT3));") !=
           std::string::npos);
    assert(farCross.find("float wwhdHalfF = max(2.0, 0.25 * wwhdTF);") != std::string::npos);
    assert(farCross.find("float wwhdWF = clamp((wwhdDepth - wwhdTF) / (2.0 * wwhdHalfF), 0.0, 1.0);") !=
           std::string::npos);
    assert(farCross.find("if (wwhdTF > 0.0 && wwhdLayer == 2 && wwhdWF < 1.0) {") != std::string::npos);
    assert(farCross.find("vec4 wwhdAltF = wwhdProj1;") != std::string::npos);
    assert(farCross.find("float wwhdAltFLayer = 1.0;") != std::string::npos);
    assert(farCross.find("float wwhdBlendF = (1.0 - wwhdWF) * wwhdAltFIn;") != std::string::npos);
    // Middle-side pixels (< Tfar) are never blended toward far/lit by the far crossfade.
    assert(farCross.find("wwhdLayer == 1) ? wwhdProj2") == std::string::npos);
    assert(farCross.find("if (wwhdLayer == 1 && wwhdAltFIn < 0.5)") == std::string::npos);
    assert(farCross.find("float wwhdW =") == std::string::npos);
    assert(farCross.find("texture(textureUnitPS1") == std::string::npos);
    // Both bands enabled (default option state): both projections are generated.
    std::string bothCross = crossMask;
    assert(rewrite_shadow_area(bothCross, 1.0f / 1024.0f, low, kShadowCrossfadeBand, true, low, 1.0f, true,
                               kShadowFarCrossfadeBand) == 2);
    assert(bothCross.find("vec4 wwhdProj0") != std::string::npos);
    assert(bothCross.find("vec4 wwhdProj2") != std::string::npos);
    assert(bothCross.find("wwhdMix = mix(wwhdMix, wwhdAltMix, wwhdBlend);") != std::string::npos);
    assert(bothCross.find("wwhdMix = mix(wwhdMix, wwhdAltFMix, wwhdBlendF);") != std::string::npos);
    std::string badFar = crossMask;
    const std::string badFarBefore = badFar;
    assert(rewrite_shadow_area(badFar, 1.0f / 1024.0f, low, 0.0f, true, low, 1.0f, true, 0.75f) == 0);
    assert(badFar == badFarBefore);
    // Crossfade fails closed without its marker or exact assignment statements.
    std::string noMarker = crossMask;
    noMarker.erase(noMarker.find("predResult = (intBitsToFloat(R0i.w) == 0.0);\n"),
                   std::strlen("predResult = (intBitsToFloat(R0i.w) == 0.0);\n"));
    const std::string noMarkerBefore = noMarker;
    assert(rewrite_shadow_area(noMarker, 1.0f / 1024.0f, low, kShadowCrossfadeBand) == 0);
    assert(noMarker == noMarkerBefore);
    std::string wrongStmt = crossMask;
    wrongStmt.replace(wrongStmt.find("R3i.x = floatBitsToInt("), std::strlen("R3i.x = floatBitsToInt("),
                      "R4i.x = floatBitsToInt(");
    const std::string wrongStmtBefore = wrongStmt;
    assert(rewrite_shadow_area(wrongStmt, 1.0f / 1024.0f, low, kShadowCrossfadeBand) == 0);
    assert(wrongStmt == wrongStmtBefore);
}

void test_shadow_receiver() {
    const std::string gather =
        "R4i.xyzw = floatBitsToInt(textureGather(textureUnitPS0, vec2(0.0001) + "
        "vec2(intBitsToFloat(R3i.x),intBitsToFloat(R3i.y))).xyzw);\n";
    const std::string maxLine =
        "PV1iz = floatBitsToInt(max(intBitsToFloat(PV0iz), intBitsToFloat(PS0i)));\n";
    const std::string lightLine =
        "tempi.x = floatBitsToInt(dot(vec4(intBitsToFloat(R127i.x),intBitsToFloat(R127i.y),"
        "intBitsToFloat(R126i.z),intBitsToFloat(0x80000000)),vec4(intBitsToFloat(uf_remappedPS[4].x),"
        "intBitsToFloat(uf_remappedPS[4].y),intBitsToFloat(uf_remappedPS[4].z),0.0)));\n";
    auto mask = [&](bool gatherLine, bool maxDepth, bool lightDot) {
        std::string s = "uniform sampler2D textureUnitPS0;\nvoid main()\n{\nivec4 R4i = ivec4(0);\n";
        if (gatherLine) s += gather;
        if (maxDepth) s += maxLine;
        if (lightDot) s += lightLine;
        s += "}\n";
        return s;
    };
    std::string src = mask(true, true, true);
    assert(rewrite_shadow_receiver(src));
    assert(src.find("ivec4 R4i = ivec4(0);\nfloat wwhdCenterDepth = 0.0; vec3 wwhdReceiverN = "
                    "vec3(0.0); float wwhdReceiverValid = 0.0; vec3 wwhdReceiverPdX = vec3(0.0); vec3 wwhdReceiverPdY = vec3(0.0); float wwhdReceiverPlane = 0.0;") != std::string::npos);
    assert(src.find("wwhdReceiverPdX = wwhdZ0 * (") != std::string::npos);
    assert(src.find("wwhdReceiverPlane = 1.0;") != std::string::npos);
    // Analytic footprint off (P0 toggle): receiver depth/normal fix still applies, no analytic vars.
    std::string noAnalytic = mask(true, true, true);
    assert(rewrite_shadow_receiver(noAnalytic, false));
    assert(noAnalytic.find("wwhdReceiverPdX") == std::string::npos);
    assert(noAnalytic.find("wwhdReceiverPlane") == std::string::npos);
    assert(noAnalytic.find("wwhdCenterDepth = mix(mix(wd00") != std::string::npos);
    assert(noAnalytic.find("PV1iz = floatBitsToInt(wwhdCenterDepth);") != std::string::npos);
    assert(src.find(gather.substr(0, gather.size() - 1) + "\n{\n    vec2 wwhdUV") != std::string::npos);
    assert(src.find("wwhdCenterDepth = mix(mix(wd00, wd10, wwhdF.x), mix(wd01, wd11, wwhdF.x), wwhdF.y);") !=
           std::string::npos);
    assert(src.find("PV1iz = floatBitsToInt(wwhdCenterDepth);") != std::string::npos);
    assert(src.find("floatBitsToInt(max(intBitsToFloat(PV0iz), intBitsToFloat(PS0i)))") == std::string::npos);
    assert(src.find("R127i.x = floatBitsToInt(wwhdN.x);") < src.find(lightLine));
    std::string missingGather = mask(false, true, true), before = missingGather;
    assert(!rewrite_shadow_receiver(missingGather) && missingGather == before);
    std::string missingMax = mask(true, false, true);
    before = missingMax;
    assert(!rewrite_shadow_receiver(missingMax) && missingMax == before);
    std::string missingLight = mask(true, true, false);
    before = missingLight;
    assert(!rewrite_shadow_receiver(missingLight) && missingLight == before);
}

void test_shadow_moments_rewrite() {
    // a mask body that rewrite_shadow_area accepts, then the P3 moment rewrite
    const std::string mask =
        "layout(set = 1, binding = 2) uniform ufBlock { ivec4 uf_remappedPS[18]; };\n"
        "TEXTURE_LAYOUT(1, 1, 1) uniform sampler2DArrayShadow textureUnitPS1;\n"
        "void main() {\n"
        "ivec4 R0i = ivec4(0); ivec4 R1i = ivec4(0); ivec4 R2i = ivec4(0); ivec4 R3i = ivec4(0); ivec4 R127i = ivec4(0);\n"
        "R0i.x = floatBitsToInt(intBitsToFloat(R127i.z) + intBitsToFloat(R127i.w));\n"
        "PV0ix = floatBitsToInt(20.0 * intBitsToFloat(R2i.w));\n"
        "R3i.x = floatBitsToInt(texture(textureUnitPS1, vec4(intBitsToFloat(R3i.x),intBitsToFloat(R3i.y),intBitsToFloat(R3i.z),intBitsToFloat(R3i.w))));\n"
        "R0i.x = floatBitsToInt(texture(textureUnitPS1, vec4(intBitsToFloat(R0i.x),intBitsToFloat(R0i.y),intBitsToFloat(R0i.z),intBitsToFloat(R0i.w))));\n"
        "}\n";
    std::string src = mask;
    assert(rewrite_shadow_area(src, 1.0f / 1024.0f, shadow_filter_config(1024)) == 2);
    assert(src.find("TEXTURE_LAYOUT(2, 1, 3) uniform sampler2DArray wwhdSunMoments;") == std::string::npos);
    assert(rewrite_shadow_moments(src, 512.0f));
    assert(src.find("TEXTURE_LAYOUT(2, 1, 3) uniform sampler2DArray wwhdSunMoments;") != std::string::npos);
    assert(src.find("TEXTURE_LAYOUT(2, 1, 3)") > src.find("TEXTURE_LAYOUT(1, 1, 1)"));
    assert(src.find("if (p.z > 0.5) p.xy *= wwhdCoarseUvRatio;") == std::string::npos);
    assert(src.find("if (p.z > 0.5) return wwhdShadowMomentLookup(p, dUvX, dUvY, dwdx, dwdy);") != std::string::npos);
    assert(src.find("if (p.z > 0.5) return wwhdShadowKernelCoarse") == std::string::npos);
    assert(src.find("float wwhdMomentVisibility(vec4 b, float z)") < src.find("float wwhdShadowKernel("));
    assert(src.find("float wwhdShadowMomentLookup(vec4 p") < src.find("float wwhdShadowKernel("));
    assert(src.find("const float texels = 512;") != std::string::npos);
    assert(src.find("textureGrad(wwhdSunMoments, vec3(p.xy, p.z - 1.0), dUvX, dUvY)") != std::string::npos);
    assert(src.find("float w = clamp(b.z, 0.0, 1.0);") != std::string::npos);
    assert(src.find("return mix(1.0, occ, w);") != std::string::npos);
    // fail closed on a source without the generated wrapper / declaration
    std::string other = "void main() {}\n";
    const std::string before = other;
    assert(!rewrite_shadow_moments(other, 512.0f) && other == before);
    std::string noLayer = src;
    noLayer.replace(noLayer.find("    // P3 moment maps are sampled at the effective layer size (no coarse UV ratio)."), 84,
                    "    if (p.z > 0.5) p.xy *= wwhdCoarseUvRatio;");
    // a second call must not double-declare / must fail closed once the wrapper is already replaced
    const std::string twice = src;
    assert(!rewrite_shadow_moments(src, 512.0f) && src == twice);

    // CPU check of the clear-aware 2-moment VSM formula (b = sum z, sum z^2, coverage)
    auto vsm = [](double sumZ, double sumZ2, double w, double z) {
        if (w <= 1e-6) return 1.0;
        const double mean = sumZ / w, m2 = sumZ2 / w;
        const double var = std::max(0.0, m2 - mean * mean);
        const double d = z - mean;
        const double occ = d <= 0.0 ? 1.0 : std::clamp(var / (var + d * d + 1e-12), 0.0, 1.0);
        return 1.0 + (occ - 1.0) * std::clamp(w, 0.0, 1.0);
    };
    // constant depth 0.5: lit in front, shadowed behind
    assert(vsm(0.5, 0.25, 1.0, 0.49) > 0.99);
    assert(vsm(0.5, 0.25, 1.0, 0.51) < 0.05);
    // empty footprint (coverage 0): lit even when z > 0
    assert(vsm(0.0, 0.0, 0.0, 0.9) > 0.99);
    // half coverage of depth 0.5: half shadowed behind it
    assert(std::fabs(vsm(0.25, 0.125, 0.5, 0.6) - 0.5) < 1e-6);
    // half at 0.3 and half at 0.7: Chebyshev bounds the upper tail (known VSM light bleeding for z <= mean)
    const double b1 = 0.5, b2 = 0.5 * (0.09 + 0.49);
    assert(vsm(b1, b2, 1.0, 0.4) > 0.99 && vsm(b1, b2, 1.0, 0.6) > 0.5 && vsm(b1, b2, 1.0, 0.6) < 0.9);
    assert(vsm(b1, b2, 1.0, 0.2) > 0.99 && vsm(b1, b2, 1.0, 0.8) < 0.5);
}

void test_ao_contact() {
    // the SSAO occlusion pass's depth-difference scale, seven times in the game's body
    std::string glsl = "void main() {\n"
                       "R126f.z = -(PV0fw) * intBitsToFloat(uf_remappedPS[1].z) + 1.0;\n"
                       "R125f.w = -(PV0fz) * intBitsToFloat(uf_remappedPS[1].z) + 1.0;\n"
                       "PV1fw = 0.5;\n}\n";
    assert(rewrite(glsl, Program{0u, Fix::AoContact}, false) == 2);
    assert(glsl.find("(intBitsToFloat(uf_remappedPS[1].z) * 8.0)") != std::string::npos);
    // Metal's spelling of the same uniform
    std::string msl = "fragment FragmentOut main0(FragmentIn in [[stage_in]]) {\n"
                      "R4f.w = as_type<float>(supportBuffer.remapped[1].z) * 2.0;\n}\n";
    assert(rewrite(msl, Program{0u, Fix::AoContact}, true) == 1);
    assert(msl.find("(as_type<float>(supportBuffer.remapped[1].z) * 8.0)") != std::string::npos);
    // another body is left alone
    std::string other = "void main() { R0f.x = 1.0; }\n";
    assert(rewrite(other, Program{0u, Fix::AoContact}, false) == 0 && other == "void main() { R0f.x = 1.0; }\n");
    assert(pixel_program_for(1584, 0xc2cae30e906b6255ull).fix == Fix::AoContact);  // PS 44BDFD00
}

void test_classification() {
    unsigned char zeros[2112] = {};
    assert(pixel_program(zeros, sizeof zeros).fix == Fix::None);
    assert(pixel_program(zeros, 448).fix == Fix::None);
    assert(pixel_program(zeros, 656).fix == Fix::None);  // the bloom extract's size, another program
    assert(pixel_program_for(656, 0x3a8d0f3808f1501bull).fix == Fix::GuestTaps);  // the bloom extract
    assert(pixel_program_for(2112, 0x62ae9ab4cb625546ull).fix == Fix::GatherRays);  // the sun shadow mask
    assert(pixel_program(nullptr, 2112).units == 0);
    // pixel_program hashes the sizes of the same table pixel_program_for reads
    for (const KnownProgram& known : kPrograms) {
        assert(pixel_program_for(known.size, known.hash).fix == known.program.fix);
        assert(pixel_program_for(known.size + 4, known.hash).fix == Fix::None);
    }
    assert(gfx::program_kind(zeros, 560, false) == gfx::ProgramKind::Other);  // the point-light passes' sizes
    assert(gfx::program_kind(zeros, 688, false) == gfx::ProgramKind::Other);
    assert(gfx::program_kind(zeros, 656, false) == gfx::ProgramKind::Other);  // the bloom chain's sizes
    assert(gfx::program_kind(zeros, 768, false) == gfx::ProgramKind::Other);
    assert(gfx::program_kind(zeros, 416, false) == gfx::ProgramKind::Other);  // the chain's helpers' size
    assert(gfx::program_kind(zeros, 448, false) == gfx::ProgramKind::Other);  // the softening chain's sizes
    assert(gfx::program_kind(zeros, 160, false) == gfx::ProgramKind::Other);
    assert(gfx::program_kind(nullptr, 768, false) == gfx::ProgramKind::Other);
    assert(gfx::size_request(gfx::ProgramKind::BloomHelper).claim == gfx::TargetSize::Internal);  // never claims
    assert(gfx::size_request(gfx::ProgramKind::DepthDownsample).claim == gfx::TargetSize::Internal);
    assert(gfx::size_request(gfx::ProgramKind::DepthDownsample).renews == gfx::TargetSize::Light);
    assert(gfx::size_request(gfx::ProgramKind::PointLight).claim == gfx::TargetSize::Light);
}
}  // namespace

int main() {
    test_gather_ray_math();
    test_analytic_footprint_math();
    test_rewrite_gather_rays();
    test_light_buffer_blur();
    test_guest_taps_rewritten();
    test_console_grid_fallback();
    test_gather_grid();
    test_shadow_edges();
    test_shadow_filter_rewrite();
    test_shadow_receiver();
    test_shadow_moments_rewrite();
    test_ao_contact();
    test_classification();
    std::puts("area_sample: ok");
    return 0;
}
