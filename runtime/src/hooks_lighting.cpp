// Native replacement for lighting6::dScnKy_env_light_c::setLightTevColorType (02562F5C).
// The recompiled function called the lazy environment getter up to 11 times per material, copied the
// view matrix and transformed the light position twice per material, all loop-invariant. This version
// hoists the environment/play pointers and the light transform, drops the dead view/light copy, runs
// the per-material virtual Tev/color calls and writes the same tevstr/material fields.
// Listed in tools/recomp/hooks_perf.txt.
#include <cstdint>
#include "guest_addr.h"
#include "runtime.h"

extern "C" void f_02562F5C_orig(Cpu* c);
extern "C" void f_02555E5C_orig(Cpu* c);

namespace {
constexpr uint32_t kEnv = 0;            // environment passed as `this`
// Translated once: GC/GD scan the build's address map, and these functions run per model/material.
const uint32_t kTevInit = GC(0x0255FFF4);   // dKy_tevstr_init
const uint32_t kSettingTev = GC(0x025626A4); // dScnKy_env_light_c::settingTevStruct
const uint32_t kEnvLight = GC(0x02555D0C);  // dKy_getEnvlight
const uint32_t kPlay = GC(0x025200D4);      // dComIfGp_get
const uint32_t kToonCheck = GC(0x02555D64); // toon_proc_check (always FALSE, has a room getter side effect)
const uint32_t kPsmtxMultVec = GC(0x028E8F64);
const uint32_t kStayRoomNo = GD(0x1047E6C8);
const uint32_t kOne = GD(0x1004F0A4);
const uint32_t kColorScale = GD(0x1004F104);
const uint32_t kJ3d = GD(0x104B45C0);
const uint32_t kEnvLightInit = GD(0x104773B4);
const uint32_t kEnvLightData = GD(0x10475A68);
const uint32_t kViewOffset = GI(0x5FA4);

inline uint32_t vcall(Cpu* c, uint32_t obj, uint32_t vt_off, uint32_t slot, uint32_t a0, uint32_t a1 = 0,
                      uint32_t a2 = 0) {
    const uint32_t vt = ld32(obj + vt_off);
    return guest_call(c, ld32(vt + slot), {a0, a1, a2});
}

inline double fmadd_s(double a, double b, double c) { return to_single(a * b + c); }
inline double mul_s(double a, double b) { return to_single(a * b); }

// PSMTXMultVec (028E8F64): row-major 3x4 affine matrix times a vector, single precision as recompiled.
void transform_point(uint32_t m, uint32_t src, double out[3]) {
    const double x = ldf32(src), y = ldf32(src + 4), z = ldf32(src + 8);
    double even = fmadd_s(ldf32(m + 8), z, mul_s(ldf32(m + 0), x));
    double odd = fmadd_s(ldf32(m + 12), 1.0, mul_s(ldf32(m + 4), y));
    out[0] = to_single(even + odd);
    even = fmadd_s(ldf32(m + 24), z, mul_s(ldf32(m + 16), x));
    odd = fmadd_s(ldf32(m + 28), 1.0, mul_s(ldf32(m + 20), y));
    out[1] = to_single(even + odd);
    out[2] = to_single(fmadd_s(ldf32(m + 40), z, mul_s(ldf32(m + 32), x)) +
                       fmadd_s(ldf32(m + 44), 1.0, mul_s(ldf32(m + 36), y)));
}

// GXColor / GXColorS10 -> four floats / colorScale (02556DE4 / 02556E98).
void color_u8_to_f32(uint32_t src, double k, double out[4]) {
    for (uint32_t i = 0; i < 4; i++) out[i] = to_single((double)ld8(src + i) / k);
}
void color_s10_to_f32(uint32_t src, double k, double out[4]) {
    for (uint32_t i = 0; i < 4; i++) out[i] = to_single((double)(int16_t)ld16(src + 2 * i) / k);
}
double scale_color_component(double v, double factor) { return to_single(v * factor); }

void write_material_param(uint32_t mat, uint32_t index, double x, double y, double z, double a) {
    const uint32_t prm = mat + 0xA0 + 4 + index * 16;
    stf32(prm + 4, y);
    stf32(prm + 8, z);
    stf32(prm + 0, x);
    stf32(prm + 12, a);
}

void set_light_tev_color_type(Cpu* c) {
    const uint32_t t = c->r[3], model = c->r[4], tev = c->r[5];
    if (ld8(tev + 0xBC) != 124) {
        if (ld8(tev + 0xBC) != 123)
            guest_call(c, kTevInit, {tev, (uint32_t)(int32_t)(int8_t)ld8(kStayRoomNo), 0xFF});
        guest_call(c, kSettingTev, {t, 99, 0, tev});
    }
    const uint32_t md = ld32(model + 0xAC);
    const uint32_t materialCount = ld32(md + 0x0C);
    const uint32_t materialBase = ld32(md + 0x10);
    const uint32_t n = ld16(ld32(md) + 0x24);
    if (!n) return;
    const uint32_t env = guest_call(c, kEnvLight, {});
    const uint32_t play = guest_call(c, kPlay, {});
    // The room getter is loop-invariant and the value is always FALSE; keep its one side effect.
    if (guest_call(c, kToonCheck, {}) != 0) {
        c->r[3] = t; c->r[4] = model; c->r[5] = tev;
        f_02562F5C_orig(c);
        return;
    }
    const double one = ldf32(kOne), k255 = ldf32(kColorScale);
    const double fade = ldf32(env + 0x1030);
    const uint32_t ambientBits = ld32(env + 0x10D0);
    uint8_t bg[3];
    for (uint32_t i = 0; i < 3; i++) bg[i] = ld8(env + 0xBA4 + i);
    const bool lightMode = ld8(tev + 0xBB) != 0;
    const uint32_t szb = ld32(tev + 0xA8), ezb = ld32(tev + 0xAC);
    const uint32_t fogStart = u32_as_f32(szb) > u32_as_f32(ezb) ? ezb : szb;
    const uint32_t view = play ? ld32(play + kViewOffset) : 0;
    const uint32_t fogNear = view ? ld32(view + 0xCC) : 0;
    const uint32_t fogFar = view ? ld32(view + 0xD0) : 0;
    const uint8_t fogR = (uint8_t)ld16(tev + 0xA0), fogG = (uint8_t)ld16(tev + 0xA2);
    const uint8_t fogB = (uint8_t)ld16(tev + 0xA4), fogA = (uint8_t)ld16(tev + 0xA6);
    const uint32_t k0Scale = ld32(tev + 0x24);
    const uint32_t c0Intensity = ld32(tev + 0x28);
    const uint32_t lightPos = ld32(tev + 0x18);
    double lp[3];
    transform_point(kJ3d + 0x38, tev + 0x84, lp);
    const float lpx = (float)lp[0], lpy = (float)lp[1], lpz = (float)lp[2];
    int32_t idx = (int32_t)n - 1;
    for (uint32_t cnt = n; cnt != 0; cnt--, idx--) {
        const uint32_t i16 = (uint32_t)idx & 0xFFFFu;
        uint32_t mat = materialBase;
        if (i16 < materialCount) mat += i16 * 0x39C;
        const uint32_t tb = ld32(mat + 0x18);
        if (lightMode) vcall(c, tb, 4, 0x34, tb, 3);  // getTevColor(3), result unused
        st32(tev + 0x00, f32_as_u32(lpx));
        st32(tev + 0x04, f32_as_u32(lpy));
        st32(tev + 0x08, f32_as_u32(lpz));
        st32(tev + 0xC0, f32_as_u32(lpx));
        st32(tev + 0xC4, f32_as_u32(lpy));
        st32(tev + 0xC8, f32_as_u32(lpz));
        st32(tev + 0xD8, lightPos);
        // setLight(0, &tev->mLightObj)
        const uint32_t cb = ld32(mat + 0x10);
        vcall(c, cb, 0, 0x3C, cb, 0, tev + 0xC0);

        const uint32_t cptr = vcall(c, tb, 4, 0x34, tb, 0);  // getTevColor(0)
        if (cptr) {
            st16(tev + 0x96, ld16(cptr + 6));
            vcall(c, tb, 4, 0x24, tb, 0, tev + 0x90);  // setTevColor(0, &tev->mColorC0)
            double f[4];
            color_s10_to_f32(tev + 0x90, k255, f);
            const double x = scale_color_component(f[0], one), y = scale_color_component(f[1], one),
                         z = scale_color_component(f[2], one);
            const double al = (double)(int16_t)ld16(tev + 0x96);
            const double a = to_single(al / k255);
            st32(mat + 0xA0, ld32(mat + 0xA0) | 0x10u);  // MaterialColorDirty
            write_material_param(mat, 4, x, y, z, a);      // MaterialColorParameter
            st16(tev + 0xDC, (uint16_t)ld16(tev + 0x90));
            st16(tev + 0xDE, (uint16_t)ld16(tev + 0x92));
            st16(tev + 0xE0, (uint16_t)ld16(tev + 0x94));
            st32(tev + 0xE8, c0Intensity);                 // mMaterialLight.mC0Intensity = mLightObj.mC0Intensity
            st16(tev + 0xE2, (uint16_t)ld16(tev + 0x96));
            for (uint32_t i = 0; i < 3; i++) {
                const int32_t cc = (int16_t)ld16(tev + 0x90 + 2 * i);
                const double d = (double)(cc - (int32_t)bg[i]);
                const double v = fmadd_s(d, fade, (double)bg[i]);
                st16(tev + 0x160 + 2 * i, (uint16_t)(uint8_t)ppc_fctiwz(v));
            }
            st32(tev + 0x16C, ambientBits);  // mAmbientLight.mC0Intensity = mFogDensity
        }
        const uint32_t kc = vcall(c, tb, 4, 0x4C, tb, 0);  // getTevKColor(0)
        if (kc) {
            st8(tev + 0x9B, ld8(kc + 3));
            vcall(c, tb, 4, 0x3C, tb, 0, tev + 0x98);  // setTevKColor(0, &tev->mColorK0)
            double f[4];
            color_u8_to_f32(tev + 0x98, k255, f);
            const double scale = u32_as_f32(k0Scale);  // mLightObj.mK0Intensity
            const double x = scale_color_component(f[0], scale), y = scale_color_component(f[1], scale),
                         z = scale_color_component(f[2], scale);
            const double a = to_single((double)ld8(tev + 0x9B) / k255);
            st32(mat + 0xA0, ld32(mat + 0xA0) | 0x80u);  // MaterialKColorDirty
            write_material_param(mat, 7, x, y, z, a);      // MaterialKColorParameter
            st32(tev + 0x15C, 0);                         // mAmbientLight.mColor = 0
        }
        vcall(c, cb, 0, 0x3C, cb, 1, tev + 0x144);  // setLight(1, &tev->mAmbientLight)
        const uint32_t fb = ld32(mat + 0x20);
        const uint32_t fi = vcall(c, fb, 0, 0x14, fb);  // getFogInfo
        if (!fi) continue;
        const uint8_t ty = ld8(fi);
        if (ty != 0 && ty != 2) continue;
        st8(fi, 2);
        st32(fi + 4, fogStart);
        st32(fi + 8, ezb);
        st32(fi + 0x0C, fogNear);
        st32(fi + 0x10, fogFar);
        st8(fi + 0x14, fogR);
        st8(fi + 0x15, fogG);
        st8(fi + 0x16, fogB);
        st8(fi + 0x17, fogA);
    }
}
}  // namespace

extern "C" void hook_02562F5C(Cpu* c) { set_light_tev_color_type(c); }

// kankyo_color_ratio_set (02555E5C): three s16_data_ratio_set steps and a clamped colour ratio.
int16_t s16_data_ratio(int32_t a, int32_t b, double roundedRatio) {
    const int32_t diff = (int32_t)((uint32_t)b - (uint32_t)a);
    const double v = to_single(to_single((double)diff) * roundedRatio);
    const int16_t d = (int16_t)(uint16_t)(uint32_t)ppc_fctiwz(v);
    return (int16_t)(uint16_t)((uint32_t)a + (uint32_t)(int32_t)d);
}

extern "C" void hook_02555E5C(Cpu* c) {
    if (ld32(kEnvLightInit) == 0) {
        f_02555E5C_orig(c);
        return;
    }
    const double r1 = round25(c->f[1].ps0), r2 = round25(c->f[2].ps0);
    const int16_t c0 = s16_data_ratio((int32_t)c->r[3], (int32_t)c->r[4], r1);
    const int16_t c1 = s16_data_ratio((int32_t)c->r[5], (int32_t)c->r[6], r1);
    const int16_t cc = s16_data_ratio(c0, c1, r2);
    const int16_t v = (int16_t)(uint16_t)((uint32_t)(int32_t)cc + c->r[7]);
    const double ratio = to_single(ldf32(kEnvLightData + 0xFE4) * round25(c->f[3].ps0));
    const double value = to_single(to_single((double)v) * ratio);
    const int32_t r = (int16_t)(uint16_t)(uint32_t)ppc_fctiwz(value);
    const int32_t out = r < 0 ? 0 : (r > 255 ? 255 : r);
    c->r[3] = (uint32_t)(int32_t)(int16_t)out;
}
