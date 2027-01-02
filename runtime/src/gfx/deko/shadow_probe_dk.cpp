// Renderer-side numeric shadow diagnostics (no screenshots): requests are queued from the debug
// server and serviced on the render thread. Capture writes raw GPU image readbacks to
// shadowprobe.bin on the SD root: mask-chain surfaces (format 0x1A) and the 1280x720 scene depth,
// with frame/step/pass metadata, for offline contour analysis.
#include "shadow_probe_dk.h"

#include <switch.h>

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "dk.h"
#include "Cafe/HW/Latte/ISA/LatteReg.h"
#include "Cafe/HW/Latte/ISA/RegDefines.h"
#include "dk_draw.h"
#include "dk_shaders.h"
#include "dk_surfaces.h"
#include "runtime.h"
#include "../../shadow_trace.h"
#include "gx2/gx2_cmd.h"

namespace interp {
uint64_t logic_steps();
uint64_t pass_count();
float pass_t();
}  // namespace interp

namespace gfxdk {
namespace {
std::atomic<int> g_listRequests{0};
std::atomic<int> g_captureFrames{0};
std::atomic<int> g_captureInterval{1};

struct ReadBlock {
    static constexpr uint32_t kSize = 32u << 20, kCmdSize = 256u << 10;
    DkMemBlock mem = nullptr, cmdMem = nullptr;
    DkCmdBuf cmd = nullptr;
    void* storage = nullptr;
    bool create() {
        storage = aligned_alloc(DK_MEMBLOCK_ALIGNMENT, kSize);
        if (!storage) return false;
        DkMemBlockMaker m;
        dkMemBlockMakerDefaults(&m, R.device, kSize);
        m.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuUncached;
        m.storage = storage;
        mem = dkMemBlockCreate(&m);
        dkMemBlockFlushCpuCache(mem, 0, kSize);
        dkMemBlockMakerDefaults(&m, R.device, kCmdSize);
        m.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        cmdMem = dkMemBlockCreate(&m);
        DkCmdBufMaker cm;
        dkCmdBufMakerDefaults(&cm, R.device);
        cmd = dkCmdBufCreate(&cm);
        return mem && cmdMem && cmd;
    }
    void destroy() {
        if (cmd) dkCmdBufDestroy(cmd);
        if (cmdMem) dkMemBlockDestroy(cmdMem);
        if (mem) dkMemBlockDestroy(mem);
        if (storage) free(storage);
        *this = ReadBlock{};
    }
};

struct CaptureState {
    bool active = false;
    int remaining = 0, interval = 1, countdown = 0;
    FILE* file = nullptr;
    ReadBlock rb;
    uint64_t bytes = 0;
    uint32_t captures = 0;
};

CaptureState g_cap;

int bpp_for(DkImageFormat f) {
    switch (f) {
    case DkImageFormat_RGBA8_Unorm:
    case DkImageFormat_RGBA8_Unorm_sRGB:
    case DkImageFormat_RGBA8_Snorm:
    case DkImageFormat_RGBA8_Uint:
    case DkImageFormat_RGBA8_Sint:
    case DkImageFormat_ZF32:
    case DkImageFormat_Z24S8:
    case DkImageFormat_RGB10A2_Unorm:
        return 4;
    case DkImageFormat_Z16:
    case DkImageFormat_R16_Unorm:
        return 2;
    case DkImageFormat_ZF32_X24S8:
        return 8;
    default:
        return 0;
    }
}

struct Picked {
    Surface* s;
    uint32_t layer;
    uint32_t offset;
    uint32_t bytes;
};

void capture_frame() {
    if (!g_cap.file) return;
    const uint64_t frame = R.frame;
    const uint64_t step = interp::logic_steps();
    const uint64_t pass = interp::pass_count();
    const double t = interp::pass_t();
    std::vector<Picked> picks;
    uint32_t total = 0;
    // Mask-chain surfaces (RGBA8 format 0x1A, screen-sized), the 1280x720 scene depth, then the
    // sun shadow map array (all layers). The smaller 4x4 and 1920x1080 debug targets are skipped.
    for (int passKind = 0; passKind < 3; passKind++) {
        for (Surface* s : S.list) {
            if (!s || !s->img.valid || s->writeSeq == 0 || s->evicted) continue;
            const bool shadow = is_shadow_target(s);
            const bool mask = passKind == 0 && !s->isDepth && s->format == 0x1A && s->img.layers == 1 &&
                              s->width >= 160 && s->width <= 640 && s->height >= 90 && s->height <= 360;
            const bool depth = passKind == 1 && !shadow && s->isDepth && s->width == 1280 && s->height == 720 &&
                               s->img.layers == 1;
            const bool shadowMap = passKind == 2 && shadow && s->img.layers > 0 && s->img.layers <= 3;
            if (!mask && !depth && !shadowMap) continue;
            const int bpp = bpp_for(s->img.format);
            if (!bpp) continue;
            const uint32_t bytes = uint32_t(s->img.pw) * uint32_t(s->img.ph) * uint32_t(bpp);
            const uint32_t layers = shadowMap ? s->img.layers : 1;
            if (bytes == 0 || total + layers * uint32_t((bytes + 255) & ~255u) > ReadBlock::kSize) continue;
            for (uint32_t layer = 0; layer < layers; layer++) {
                picks.push_back({s, layer, total, bytes});
                total += uint32_t((bytes + 255) & ~255u);
            }
        }
    }
    if (picks.empty()) {
        LOG("[shadow-probe] capture skipped at frame %" PRIu64 " (no mask/depth surfaces yet)", frame);
        return;
    }
    if (!g_cap.rb.mem && !g_cap.rb.create()) {
        LOG("[shadow-probe] capture readback memory allocation failed");
        g_cap.active = false;
        return;
    }
    ReadBlock& rb = g_cap.rb;
    dkCmdBufClear(rb.cmd);
    dkCmdBufAddMemory(rb.cmd, rb.cmdMem, 0, ReadBlock::kCmdSize);
    dkCmdBufBarrier(rb.cmd, DkBarrier_Full, DkInvalidateFlags_Image);
    for (const Picked& p : picks) {
        DkImageView v;
        dkImageViewDefaults(&v, &p.s->img.image);
        const DkImageRect rect = {0, 0, p.layer, uint32_t(p.s->img.pw), uint32_t(p.s->img.ph), 1};
        const DkCopyBuf dst = {dkMemBlockGetGpuAddr(rb.mem) + p.offset, 0, 0};
        dkCmdBufCopyImageToBuffer(rb.cmd, &v, &rect, &dst, 0);
    }
    dkCmdBufBarrier(rb.cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
    {
        Stage stage("deko3d: shadow probe readback");
        stream_copies_finish();
        dkQueueSubmitCommands(R.queue, dkCmdBufFinishList(rb.cmd));
        dkQueueWaitIdle(R.queue);
    }
    if (dkQueueIsInErrorState(R.queue)) {
        LOG("[shadow-probe] queue error during readback");
        g_cap.active = false;
        return;
    }
    dkMemBlockFlushCpuCache(rb.mem, 0, total);
    const uint8_t* cpu = static_cast<const uint8_t*>(dkMemBlockGetCpuAddr(rb.mem));
    fprintf(g_cap.file, "FRAME %" PRIu64 " %" PRIu64 " %" PRIu64 " %.4f\n", frame, step, pass, t);
    shadow_trace::ProbeState states[8];
    const int nstates = shadow_trace::recent_states(states, 8);
    for (int si = 0; si < nstates; si++) {
        const shadow_trace::ProbeState& st = states[si];
        fprintf(g_cap.file, "STATE %d valid=%d layer=%08X step=%" PRIu64 " pass=%" PRIu64
                " mapPx=%d basePx=%d nearPx=%d\n",
                si, st.valid ? 1 : 0, st.layer, (uint64_t)st.step, (uint64_t)st.pass, st.mapPixels, st.basePixels,
                st.nearPixels);
        fprintf(g_cap.file, "CAM %d near=%a far=%a fov=%a aspect=%a eye=%a,%a,%a center=%a,%a,%a up=%a,%a,%a\n",
                si, double(st.near), double(st.far), double(st.fov), double(st.aspect), double(st.eye[0]),
                double(st.eye[1]), double(st.eye[2]), double(st.center[0]), double(st.center[1]),
                double(st.center[2]), double(st.up[0]), double(st.up[1]), double(st.up[2]));
        fprintf(g_cap.file, "SPLITS %d %a,%a,%a,%a\n", si, double(st.splits[0]), double(st.splits[1]),
                double(st.splits[2]), double(st.splits[3]));
        fprintf(g_cap.file, "FADES %d %a,%a,%a,%a\n", si, double(st.fades[0]), double(st.fades[1]),
                double(st.fades[2]), double(st.fades[3]));
        for (int i = 0; i < 3; i++) {
            fprintf(g_cap.file, "SMAT %d %d", si, i);
            for (int k = 0; k < 16; k++) fprintf(g_cap.file, "%s%a", k ? "," : " ", double(st.matrices[i][k]));
            fprintf(g_cap.file, "\n");
        }
    }
    for (const Picked& p : picks) {
        Surface* s = p.s;
        const char* kind = s->isDepth ? "depth" : "mask";
        fprintf(g_cap.file, "SURF %s %08X %u %u %u %u 0x%X %d %u %u\n", kind, s->addr, s->width, s->height,
                uint32_t(s->img.pw), uint32_t(s->img.ph), s->format, int(s->img.format), p.bytes, p.layer);
        // 1 MiB at a time with a pause: six frames written at once (192 MB) came right before a system crash
        for (uint32_t at = 0; at < p.bytes; at += 1u << 20) {
            fwrite(cpu + p.offset + at, 1, std::min(p.bytes - at, 1u << 20), g_cap.file);
            fflush(g_cap.file);
            svcSleepThread(10'000'000);
        }
        g_cap.bytes += p.bytes;
    }
    fprintf(g_cap.file, "ENDFRAME\n");
    fflush(g_cap.file);
    g_cap.captures++;
    LOG("[shadow-probe] capture %u frame %" PRIu64 " step %" PRIu64 " pass %" PRIu64 ": %zu surfaces, %u bytes",
        g_cap.captures, frame, step, pass, picks.size(), total);
    forget_state();
}

}  // namespace

void shadow_probe_request_list() { g_listRequests.fetch_add(1, std::memory_order_relaxed); }
void shadow_probe_request_capture(int frames, int interval) {
    g_captureInterval.store(std::max(1, interval), std::memory_order_relaxed);
    g_captureFrames.store(std::max(1, frames), std::memory_order_relaxed);
}

bool g_shadowProbeList = false;

// Each distinct material reading the sun mask: its sampler words and the constants its contrast curve uses, in
// the order of the GLSL's uf_remappedPS (pack_uniforms' sources).
void shadow_probe_material(const Shader& ps, const uint32_t* regs) {
    if (!ps.dec) return;
    int unit = -1;
    for (int u = 0; u < 16 && unit < 0; u++)
        if (regs[Latte::REGADDR::SQ_TEX_RESOURCE_WORD0_N_PS + u * 7 + 2] << 8 == 0xF415B800u) unit = u;
    if (unit < 0) return;
    std::vector<float> c;
    auto take = [&](uint32_t at, const void* src) {
        if (c.size() < (at / 16 + 1) * 4) c.resize((at / 16 + 1) * 4);
        memcpy(&c[at / 16 * 4], src, 16);
    };
    for (const auto& e : ps.dec->list_remappedUniformEntries_register)
        take(e.mappedIndexOffset, regs + mmSQ_ALU_CONSTANT0_0 + e.indexOffset / 4);
    for (const auto& g : ps.dec->list_remappedUniformEntries_bufferGroups) {
        const uint32_t* block = regs + mmSQ_PS_UNIFORM_BLOCK_START + g.kcacheBankIdOffset / 4;
        if (!block[0]) continue;
        const uint32_t size = std::min<uint32_t>(block[1] + 1, 0x10000);
        const uint8_t* submitted = gx2::submitted_uniform_block(block[0], size);
        for (const auto& e : g.entries)
            take(e.mappedIndexOffset, submitted && uint32_t(e.indexOffset) + 16 <= size
                                          ? static_cast<const void*>(submitted + e.indexOffset)
                                          : ppc_ptr(block[0] + e.indexOffset));
    }
    std::string t;
    for (size_t i = 0; i < c.size() && i < 64; i++) {
        char v[32];
        snprintf(v, sizeof v, "%s%.6g", i % 4 ? "," : " ", double(c[i]));
        t += v;
    }
    static std::set<std::string> seen;
    static uint64_t frame = ~0ull;
    if (frame != R.frame) seen.clear(), frame = R.frame;
    char head[96];
    snprintf(head, sizeof head, "ps %016" PRIX64 " unit %d", ps.glslHash, unit);
    if (seen.size() < 200 && seen.insert(head + t).second) LOG("[shadow-material] %s:%s", head, t.c_str());
}

void shadow_probe_tick() {
    g_shadowProbeList = false;
    if (g_listRequests.exchange(0, std::memory_order_relaxed) == 0) return;
    int n = 0;
    LOG("[shadow-probe] frame %" PRIu64 " surface list (format 0x1A / shadow map / depth >= 640x360):", R.frame);
    for (Surface* s : S.list) {
        if (!s) continue;
        const bool mask = !s->isDepth && s->format == 0x1A;
        const bool shadow = is_shadow_target(s);
        const bool depth = s->isDepth && s->width >= 640 && s->height >= 360;
        if (!mask && !shadow && !depth) continue;
        n++;
        LOG("[shadow-probe] #%d addr=%08X guest=%ux%u%s img=%ux%u layers=%u fmt=0x%X %s%s%s%s "
            "writeSeq=%" PRIu64 " drawFrame=%" PRIu64 " draws=%u scale=%.2f",
            n - 1, s->addr, s->width, s->height, s->slices > 1 ? "xN" : "", s->img.pw, s->img.ph,
            s->img.layers, s->format, s->isDepth ? "depth" : "color", s->renderTarget ? " rt" : "",
            s->gpuWritten ? " gpu" : "", s->evicted ? " evicted" : "", s->writeSeq, s->drawFrame, s->frameDraws,
            double(s->scale));
    }
    LOG("[shadow-probe] end of list: %d surfaces", n);
    g_shadowProbeList = true;
}

void shadow_probe_frame_end() {
    if (!g_cap.active) {
        const int frames = g_captureFrames.load(std::memory_order_relaxed);
        if (frames <= 0) return;
        const int interval = g_captureInterval.load(std::memory_order_relaxed);
        g_captureFrames.store(0, std::memory_order_relaxed);
        g_cap = CaptureState{};
        g_cap.active = true;
        g_cap.remaining = frames;
        g_cap.interval = interval;
        g_cap.countdown = 0;
        g_cap.file = fopen("shadowprobe.bin", "wb");
        if (!g_cap.file) {
            LOG("[shadow-probe] cannot open shadowprobe.bin for capture");
            g_cap.active = false;
            return;
        }
        fprintf(g_cap.file, "SPB1\n");
        LOG("[shadow-probe] capture armed: %d frames, interval %d -> shadowprobe.bin", frames, interval);
    }
    if (g_cap.countdown > 0) {
        g_cap.countdown--;
        return;
    }
    capture_frame();
    if (!g_cap.active || g_cap.remaining <= 0) {
        if (g_cap.file) {
            fclose(g_cap.file);
            g_cap.file = nullptr;
        }
        LOG("[shadow-probe] capture done: %u frames, %" PRIu64 " bytes in shadowprobe.bin", g_cap.captures,
            g_cap.bytes);
        g_cap.rb.destroy();
        g_cap = CaptureState{};
        return;
    }
    g_cap.remaining--;
    g_cap.countdown = g_cap.interval - 1;
    if (g_cap.remaining <= 0) {
        if (g_cap.file) {
            fclose(g_cap.file);
            g_cap.file = nullptr;
        }
        LOG("[shadow-probe] capture done: %u frames, %" PRIu64 " bytes in shadowprobe.bin", g_cap.captures,
            g_cap.bytes);
        g_cap.rb.destroy();
        g_cap = CaptureState{};
    }
}
}  // namespace gfxdk
