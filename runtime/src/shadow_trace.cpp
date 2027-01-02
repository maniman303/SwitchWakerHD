// Sun-shadow diagnostic trace (see shadow_trace.h and docs/shadow-flicker-debugging.md).
#include "shadow_trace.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>

#include "guest_addr.h"
#include "gfx/renderer.h"
#include "interp.h"
#include "runtime.h"

namespace interp {
float pass_t();
uint64_t pass_count();
bool hold_pass();
}  // namespace interp

namespace shadow_trace {
namespace {

std::atomic<bool> g_active{false};
std::atomic<uint64_t> g_seq{0};
std::mutex g_stateMu;
constexpr int kStateRing = 8;
ProbeState g_stateRing[kStateRing];
int g_stateCount = 0, g_stateNext = 0;

// Trace rows stay in memory (a bounded ring of lines) and are pulled with
// "shadowtrace dump": no per-row log writes, SD-card flushes or debug-server
// streaming while the player is reproducing an issue.
std::mutex g_bufMu;
std::deque<std::string> g_buf;
size_t g_bufBytes = 0;
constexpr size_t kBufMax = 8u << 20;
// Consecutive identical rows (idle frames) are stored once, so the ring keeps the whole
// movement history instead of being overwritten by a long idle tail. Keyed by row type and
// context; seq/ms/step/pass/t are ignored in the comparison.
std::unordered_map<std::string, std::string> g_lastRow;

bool dedupe_row(const std::string& line) {
    if (line.find(" MARK ") != std::string::npos || line.size() < 18) return false;
    const size_t typeAt = line.find("] ");
    if (typeAt == std::string::npos || typeAt + 2 >= line.size()) return false;
    const char type = line[typeAt + 2];
    std::string key(1, type);
    const size_t ctx = line.find(" ctx=");
    if (ctx != std::string::npos) key += line.substr(ctx, 18);
    std::string norm = line.substr(typeAt + 4);
    for (const char* tok : {"seq=", "ms=", "step=", "pass=", "t="}) {
        size_t at = norm.find(tok);
        if (at == std::string::npos || at > 80) continue;
        // only strip the leading header token (start of line or after one space)
        if (at != 0 && norm[at - 1] != ' ') continue;
        size_t e = norm.find(' ', at);
        if (e == std::string::npos) continue;
        norm.erase(at, e - at + 1);
    }
    std::lock_guard<std::mutex> lk(g_bufMu);
    auto it = g_lastRow.find(key);
    if (it != g_lastRow.end() && it->second == norm) return true;
    g_lastRow[key] = std::move(norm);
    return false;
}

void emit(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void emit(const char* fmt, ...) {
    char small[4096];
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    const int n = std::vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (n <= 0) {
        va_end(ap2);
        return;
    }
    std::string line;
    if (size_t(n) < sizeof small) {
        line.assign(small, size_t(n));
    } else {
        line.resize(size_t(n) + 1);
        std::vsnprintf(line.data(), line.size(), fmt, ap2);
        line.resize(size_t(n));
    }
    va_end(ap2);
    if (dedupe_row(line)) return;
    std::lock_guard<std::mutex> lk(g_bufMu);
    g_bufBytes += line.size() + 1;
    g_buf.push_back(std::move(line));
    while (g_bufBytes > kBufMax && g_buf.size() > 1) {
        g_bufBytes -= g_buf.front().size() + 1;
        g_buf.pop_front();
    }
}

uint64_t now_ms() {
    static const auto t0 = std::chrono::steady_clock::now();
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}
uint64_t seq_next() { return g_seq.fetch_add(1, std::memory_order_relaxed) + 1; }

bool mem_ok(uint32_t a, uint32_t n = 4) {
    return a >= 0x10000000u && a < 0x50000000u && n <= 0x50000000u - a;
}
float rf(uint32_t a) { return u32_as_f32(ld32(a)); }
int16_t rs16(uint32_t a) { return (int16_t)ld16(a); }

struct V3 {
    float x, y, z;
};
V3 rv(uint32_t a) { return {rf(a), rf(a + 4), rf(a + 8)}; }

// ---- player / camera / sun -------------------------------------------------------------
// Link (daPy_lk_c) through play + GI(0x5B34): current/old/home, eyePos, angles, speed.
void format_player(char* out, size_t n) {
    const uint32_t play = GD(0x1046F0B0);
    const uint32_t link = mem_ok(play + GI(0x5B34)) ? ld32(play + GI(0x5B34)) : 0;
    if (!mem_ok(link, 0x390)) {
        std::snprintf(out, n, "link=0");
        return;
    }
    const V3 pos = rv(link + 0x314), old = rv(link + 0x300), home = rv(link + 0x2EC), eye = rv(link + 0x37C);
    const V3 speed = rv(link + 0x33C);
    std::snprintf(out, n, "link=%08X pid=%u pos=%.3f,%.3f,%.3f old=%.3f,%.3f,%.3f home=%.3f,%.3f,%.3f "
                          "eye=%.3f,%.3f,%.3f speed=%.3f,%.3f,%.3f speedF=%.3f ang=%d,%d,%d",
                  link, ld32(link + 4), double(pos.x), double(pos.y), double(pos.z), double(old.x), double(old.y),
                  double(old.z), double(home.x), double(home.y), double(home.z), double(eye.x), double(eye.y),
                  double(eye.z), double(speed.x), double(speed.y), double(speed.z), double(rf(link + 0x370)),
                  (int)rs16(link + 0x328), (int)rs16(link + 0x32A), (int)rs16(link + 0x32C));
}

// Camera process View (+0xCC..): near, far, fovy, aspect, eye, center, up, bank. The shadow layer reads
// dCamera_c body fields at +0x258/+0x264/+0x280 and offset words at +0x7B4/+0x7C0/+0x7CC.
void format_camera(char* out, size_t n, const char* tag, uint32_t cam) {
    if (!mem_ok(cam, 0x7D0)) {
        std::snprintf(out, n, "%s=0", tag);
        return;
    }
    const V3 eye = rv(cam + 0xDC), center = rv(cam + 0xE8), up = rv(cam + 0xF4);
    const V3 heye = rv(cam + 0x258), htarget = rv(cam + 0x264), heyeoff = rv(cam + 0x7B4),
             htargetoff = rv(cam + 0x7C0);
    std::snprintf(out, n, "%s=%08X near=%.3f far=%.1f fov=%.2f aspect=%.4f eye=%.3f,%.3f,%.3f "
                          "center=%.3f,%.3f,%.3f up=%.3f,%.3f,%.3f bank=%d "
                          "hd_eye=%.3f,%.3f,%.3f hd_target=%.3f,%.3f,%.3f hd_height=%.3f "
                          "hd_eyeoff=%.3f,%.3f,%.3f hd_targetoff=%.3f,%.3f,%.3f hd_heightoff=%.3f hd_mode=%u",
                  tag, cam, double(rf(cam + 0xCC)), double(rf(cam + 0xD0)), double(rf(cam + 0xD4)),
                  double(rf(cam + 0xD8)), double(eye.x), double(eye.y), double(eye.z), double(center.x),
                  double(center.y), double(center.z), double(up.x), double(up.y), double(up.z),
                  (int)rs16(cam + 0x100), double(heye.x), double(heye.y), double(heye.z), double(htarget.x),
                  double(htarget.y), double(htarget.z), double(rf(cam + 0x280)), double(heyeoff.x),
                  double(heyeoff.y), double(heyeoff.z), double(htargetoff.x), double(htargetoff.y),
                  double(htargetoff.z), double(rf(cam + 0x7CC)), ld32(cam + 0x384));
}

// The environment light static (dKy_getEnvlight 02555D0C) as hdShadowLight_l/Environment: sun vectors, light
// direction/fade/intensity/blend/occlusion. Offsets from d_kankyo.h and hd_layer_shadow.h.
void format_light(char* out, size_t n) {
    const uint32_t env = GD(0x10475A68);
    if (!mem_ok(env, 0x1050)) {
        std::snprintf(out, n, "env=0");
        return;
    }
    const V3 ldir = rv(env + 0xB14), sun2 = rv(env + 0xB20), sun = rv(env + 0xB38), moon = rv(env + 0xB44);
    const V3 hldir = rv(env + 0x14);
    std::snprintf(out, n, "env=%08X mLightDir=%.4f,%.4f,%.4f mSunPos2=%.2f,%.2f,%.2f mSunPos=%.2f,%.2f,%.2f "
                          "mMoonPos=%.2f,%.2f,%.2f hd_ldir=%.4f,%.4f,%.4f fade=%.3f intensity=%.3f blend=%.3f "
                          "occlusion=%.3f",
                  env, double(ldir.x), double(ldir.y), double(ldir.z), double(sun2.x), double(sun2.y),
                  double(sun2.z), double(sun.x), double(sun.y), double(sun.z), double(moon.x), double(moon.y),
                  double(moon.z), double(hldir.x), double(hldir.y), double(hldir.z), double(rf(env + 0x1030)),
                  double(rf(env + 0x1038)), double(rf(env + 0x103C)), double(rf(env + 0x1044)));
}

void matrix_text(char* out, size_t n, const float m[16]) {
    size_t used = 0;
    for (int i = 0; i < 16 && used + 2 < n; i++) {
        int w = std::snprintf(out + used, n - used, "%s%.6g", i ? "," : "", double(m[i]));
        if (w <= 0) break;
        used += (size_t)w;
    }
    if (used < n) out[used] = 0;
}

}  // namespace

bool active() { return g_active.load(std::memory_order_relaxed); }

std::string dump() {
    std::lock_guard<std::mutex> lk(g_bufMu);
    std::string out;
    out.reserve(g_bufBytes);
    for (const std::string& line : g_buf) {
        out += line;
        out.push_back('\n');
    }
    return out;
}

void clear() {
    std::lock_guard<std::mutex> lk(g_bufMu);
    g_buf.clear();
    g_bufBytes = 0;
    g_lastRow.clear();
}

void start() {
    if (g_active.exchange(true, std::memory_order_relaxed)) return;
    clear();
    LOG("[shadow-trace] START seq=%llu ms=%llu step=%llu pass=%llu", (unsigned long long)seq_next(),
        (unsigned long long)now_ms(), (unsigned long long)interp::logic_steps(),
        (unsigned long long)interp::pass_count());
}

void stop() {
    if (!g_active.exchange(false, std::memory_order_relaxed)) return;
    LOG("[shadow-trace] STOP seq=%llu ms=%llu step=%llu pass=%llu", (unsigned long long)seq_next(),
        (unsigned long long)now_ms(), (unsigned long long)interp::logic_steps(),
        (unsigned long long)interp::pass_count());
}

void mark(const char* text) {
    if (!active()) return;
    char clean[240];
    size_t j = 0;
    for (const char* p = text ? text : ""; *p && j + 1 < sizeof clean; p++) clean[j++] = (*p == '\n' || *p == '\r') ? ' ' : *p;
    clean[j] = 0;
    emit("[shadow-trace] MARK seq=%llu ms=%llu step=%llu pass=%llu text=%s", (unsigned long long)seq_next(),
        (unsigned long long)now_ms(), (unsigned long long)interp::logic_steps(),
        (unsigned long long)interp::pass_count(), clean);
}

void note_projection(uint32_t ctx, uint32_t mode, float gameDiam, float needDiam, float usedDiam, bool lowMiddle,
                     bool cropEnabled, int32_t width, int32_t height) {
    if (!active()) return;
    // updateShadowView/refreshShadowPlanes call configureProjection with the 1x1 default dimensions only to
    // reset the projection before building planes; they are not a cascade map projection.
    if (width <= 1 && height <= 1) return;
    const uint64_t seq = seq_next();
    const uint64_t ms = now_ms();
    const uint64_t step = interp::logic_steps();
    const uint64_t pass = interp::pass_count();
    const float t = interp::pass_t();
    if (!mem_ok(ctx, 0x5B4)) {
        emit("[shadow-trace] B seq=%llu ms=%llu step=%llu pass=%llu t=%.3f ctx=%08X invalid", (unsigned long long)seq,
            (unsigned long long)ms, (unsigned long long)step, (unsigned long long)pass, double(t), ctx);
        return;
    }
    const uint32_t realMode = mode ? mode : ld32(ctx + 0x7C);
    const bool crop = cropEnabled || (ld8(ctx + 0x5A0) & 1) != 0;
    const float cropOx = rf(ctx + 0x5A4), cropOy = rf(ctx + 0x5A8);
    const float cropSx = rf(ctx + 0x5AC), cropSy = rf(ctx + 0x5B0);
    const float minD = rf(ctx + 0x120), maxD = rf(ctx + 0x130);
    const float diam = rf(ctx + 0x10C);  // restored game diameter (the fit's used side is passed in)
    float cp[16];
    for (int i = 0; i < 16; i++) cp[i] = rf(ctx + 0x284 + 4 * i);  // mCroppedProjection
    char cpm[256];
    matrix_text(cpm, sizeof cpm, cp);
    const int mapPx = render::shadow_map_pixels();
    const int nearPx = render::shadow_near_map_pixels();
    const int basePx = render::shadow_base_map_pixels();
    const float used = usedDiam > 0.0f ? usedDiam : gameDiam;
    emit("[shadow-trace] B seq=%llu ms=%llu step=%llu pass=%llu t=%.3f ctx=%08X mode=%u w=%d h=%d crop=%d "
        "low=%d game=%.3f need=%.3f used=%.3f diamNow=%.3f mapPx=%d nearPx=%d basePx=%d minD=%.2f maxD=%.2f "
        "cropO=%.6f,%.6f cropS=%.6f,%.6f cp=%s",
        (unsigned long long)seq, (unsigned long long)ms, (unsigned long long)step, (unsigned long long)pass,
        double(t), ctx, realMode, (int)width, (int)height, crop ? 1 : 0, lowMiddle ? 1 : 0, double(gameDiam),
        double(needDiam), double(used), double(diam), mapPx, nearPx, basePx, double(minD), double(maxD),
        double(cropOx), double(cropOy), double(cropSx), double(cropSy), cpm);
}

void note_crop_bounds(uint32_t ctx, float fullCx, float fullCy, float fullEx, float fullEy, float fullDepth,
                      float usedDepth, float clippedCx, float clippedCy, float side) {
    if (!active()) return;
    const uint64_t seq = seq_next();
    const uint64_t ms = now_ms();
    const uint64_t step = interp::logic_steps();
    const uint64_t pass = interp::pass_count();
    const float half = side > 0.0f ? side * 0.5f : 0.0f;
    const float dx = std::fabs(clippedCx - fullCx), dy = std::fabs(clippedCy - fullCy);
    const float cover = half > 0.0f ? std::max((dx + fullEx * 0.5f) / half, (dy + fullEy * 0.5f) / half) : 0.0f;
    emit("[shadow-trace] C seq=%llu ms=%llu step=%llu pass=%llu ctx=%08X fullC=%.3f,%.3f fullE=%.3f,%.3f "
        "depth=%.3f usedDepth=%.3f clipC=%.3f,%.3f offset=%.3f,%.3f side=%.3f cover=%.3f",
        (unsigned long long)seq, (unsigned long long)ms, (unsigned long long)step, (unsigned long long)pass, ctx,
        double(fullCx), double(fullCy), double(fullEx), double(fullEy), double(fullDepth), double(usedDepth),
        double(clippedCx), double(clippedCy), double(dx), double(dy), double(side), double(cover));
}

void snapshot(uint32_t layer) {
    ProbeState s;
    s.layer = layer;
    if (!mem_ok(layer, 0x1BE4)) {
        std::lock_guard<std::mutex> lk(g_stateMu);
        g_stateRing[g_stateNext] = s;
        g_stateNext = (g_stateNext + 1) % kStateRing;
        if (g_stateCount < kStateRing) g_stateCount++;
        return;
    }
    s.step = interp::logic_steps();
    s.pass = interp::pass_count();
    const uint32_t cam = interp::last_camera();
    if (mem_ok(cam, 0x100)) {
        s.near = rf(cam + 0xCC);
        s.far = rf(cam + 0xD0);
        s.fov = rf(cam + 0xD4);
        s.aspect = rf(cam + 0xD8);
        for (int i = 0; i < 3; i++) {
            s.eye[i] = rf(cam + 0xDC + 4 * i);
            s.center[i] = rf(cam + 0xE8 + 4 * i);
            s.up[i] = rf(cam + 0xF4 + 4 * i);
        }
    }
    const uint32_t envp = ld32(layer + 0x159C);
    if (mem_ok(envp, 0x230)) {
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 16; k++) s.matrices[i][k] = rf(envp + 0x74 + i * 64 + 4 * k);
        for (int i = 0; i < 4; i++) s.fades[i] = rf(envp + 0x1D4 + 4 * i);
    }
    const uint32_t surf = layer + 0x610;
    const uint32_t dist = mem_ok(surf + 0x264) ? ld32(surf + 0x264) : 0;
    if (mem_ok(dist, 20))
        for (int i = 0; i < 4; i++) s.splits[i] = rf(dist + 4 * i);
    s.mapPixels = render::shadow_map_pixels();
    s.basePixels = render::shadow_base_map_pixels();
    s.nearPixels = render::shadow_near_map_pixels();
    s.valid = true;
    std::lock_guard<std::mutex> lk(g_stateMu);
    g_stateRing[g_stateNext] = s;
    g_stateNext = (g_stateNext + 1) % kStateRing;
    if (g_stateCount < kStateRing) g_stateCount++;
}

int recent_states(ProbeState* out, int max) {
    std::lock_guard<std::mutex> lk(g_stateMu);
    const int n = std::min(max, g_stateCount);
    for (int i = 0; i < n; i++) {
        const int at = (g_stateNext - 1 - i + kStateRing * 2) % kStateRing;
        out[i] = g_stateRing[at];
    }
    return n;
}

void note_pass(uint32_t layer) {
    if (!active()) return;
    const uint64_t seq = seq_next();
    const uint64_t ms = now_ms();
    const uint64_t step = interp::logic_steps();
    const uint64_t pass = interp::pass_count();
    const float t = interp::pass_t();
    const bool hold = interp::hold_pass();

    float splits[4] = {}, cdists[4] = {}, scales[4] = {}, bias[4] = {};
    int cc = 0;
    uint32_t surf = 0, surfDistPtr = 0, envp = 0, mpViews = 0, capacity = 0;
    int surfCasc = 0;
    uint32_t resW = 0, resH = 0;
    if (mem_ok(layer, 0x1BE4)) {
        surf = layer + 0x610;
        cc = (int)(int32_t)ld32(layer + 0x1BA0);
        for (int i = 0; i < 4; i++) {
            cdists[i] = rf(layer + 0x1BA4 + 4 * i);
            scales[i] = rf(layer + 0x1BB4 + 4 * i);
            bias[i] = rf(layer + 0x1BC4 + 4 * i);
        }
        resW = ld32(layer + 0x1BDC);
        resH = ld32(layer + 0x1BE0);
        envp = ld32(layer + 0x159C);
        surfCasc = (int)(int32_t)ld32(surf + 0x254);
        surfDistPtr = ld32(surf + 0x264);
        capacity = ld32(surf + 0x2BC);
        mpViews = ld32(surf + 0x2C0);
        if (mem_ok(surfDistPtr, 20))
            for (int i = 0; i < 4; i++) splits[i] = rf(surfDistPtr + 4 * i);
    }
    char ltxt[640];
    int lp = 0;
    if (mem_ok(layer, 0x1BE4)) {
        lp += std::snprintf(ltxt + lp, sizeof(ltxt) - lp,
                            "layer=%08X dist=%.2f fdist=%.2f cc=%d cdist=[%.1f,%.1f,%.1f,%.1f] "
                            "cscale=[%.3f,%.3f,%.3f,%.3f] cbias=[%.3f,%.3f,%.3f,%.3f] depthBias=%.4f res=%ux%u "
                            "surfCasc=%d splits=[%.1f,%.1f,%.1f,%.1f]",
                            layer, double(rf(layer + 0x1B98)), double(rf(layer + 0x1B9C)), cc,
                            double(cdists[0]), double(cdists[1]), double(cdists[2]), double(cdists[3]),
                            double(scales[0]), double(scales[1]), double(scales[2]), double(scales[3]),
                            double(bias[0]), double(bias[1]), double(bias[2]), double(bias[3]),
                            double(rf(layer + 0x1BD4)), resW, resH, surfCasc, double(splits[0]), double(splits[1]),
                            double(splits[2]), double(splits[3]));
        if (mem_ok(envp, 0x230)) {
            lp += std::snprintf(ltxt + lp, sizeof(ltxt) - lp,
                                " env=%08X efade=[%.1f/%.4f,%.1f/%.4f] erange=%.1f enear=%.2f ewh=%.0fx%.0f "
                                "efadeV=%.3f eint=%.3f eocc=%.3f",
                                envp, double(rf(envp + 0x1D4)), double(rf(envp + 0x1D8)), double(rf(envp + 0x1DC)),
                                double(rf(envp + 0x1E0)), double(rf(envp + 0x208)), double(rf(envp + 0x20C)),
                                double(rf(envp + 0x218)), double(rf(envp + 0x21C)), double(rf(envp + 0x1CC)),
                                double(rf(envp + 0x1C8)), double(rf(envp + 0x1C4)));
        } else {
            lp += std::snprintf(ltxt + lp, sizeof(ltxt) - lp, " env=0");
        }
    } else {
        std::snprintf(ltxt, sizeof ltxt, "layer=%08X invalid", layer);
    }
    char light[512];
    format_light(light, sizeof light);
    emit("[shadow-trace] S seq=%llu ms=%llu step=%llu pass=%llu t=%.3f hold=%d %s %s", (unsigned long long)seq,
        (unsigned long long)ms, (unsigned long long)step, (unsigned long long)pass, double(t), hold ? 1 : 0, ltxt,
        light);

    const uint32_t play = GD(0x1046F0B0);
    const uint32_t scam = mem_ok(play + GI(0x5AF8)) ? ld32(play + GI(0x5AF8)) : 0;
    const uint32_t lcam = interp::last_camera();
    char plt[512], lct[640], sct[640];
    format_player(plt, sizeof plt);
    format_camera(lct, sizeof lct, "cam", lcam);
    format_camera(sct, sizeof sct, "scam", scam);
    emit("[shadow-trace] V seq=%llu ms=%llu step=%llu pass=%llu t=%.3f %s %s %s", (unsigned long long)seq,
        (unsigned long long)ms, (unsigned long long)step, (unsigned long long)pass, double(t), plt, lct, sct);

    // M: per-cascade view mode and the uploaded 4x4 matrix (environment mMatrices).
    if (mem_ok(layer, 0x1BE4) && mem_ok(envp, 0x230)) {
        char mtxt[2048];
        int mp = 0;
        const int n = surfCasc < 0 ? 0 : surfCasc > 3 ? 3 : surfCasc;
        for (int i = 0; i < n && mp + 260 < (int)sizeof(mtxt); i++) {
            uint32_t view = 0;
            if (mem_ok(mpViews, 0x5B4 * 3)) {
                view = mpViews;
                if ((uint32_t)i < capacity) view += (uint32_t)i * 0x5B4;
            }
            const uint32_t vmode = mem_ok(view, 0x80) ? ld32(view + 0x7C) : 0;
            float m[16];
            for (int k = 0; k < 16; k++) m[k] = rf(envp + 0x74 + i * 64 + 4 * k);
            char mm[256];
            matrix_text(mm, sizeof mm, m);
            mp += std::snprintf(mtxt + mp, sizeof(mtxt) - mp, " c%d[mode=%u cap=%u view=%08X m=%s]", i, vmode, capacity,
                                view, mm);
        }
        emit("[shadow-trace] M seq=%llu ms=%llu step=%llu pass=%llu t=%.3f env=%08X%s", (unsigned long long)seq,
            (unsigned long long)ms, (unsigned long long)step, (unsigned long long)pass, double(t), envp, mtxt);
    }
}

}  // namespace shadow_trace
