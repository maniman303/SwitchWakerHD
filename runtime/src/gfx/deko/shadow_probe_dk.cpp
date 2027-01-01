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
#include <string>
#include <vector>

#include "dk.h"
#include "dk_draw.h"
#include "dk_surfaces.h"
#include "runtime.h"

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
    // Mask-chain surfaces (RGBA8 format 0x1A, written this session), then the 1280x720 scene depth.
    for (int passKind = 0; passKind < 2; passKind++) {
        for (Surface* s : S.list) {
            if (!s || !s->img.valid || s->writeSeq == 0 || s->evicted || s->img.layers > 1) continue;
            const bool mask = !s->isDepth && s->format == 0x1A;
            const bool depth = s->isDepth && s->width == 1280 && s->height == 720;
            if (passKind == 0 ? !mask : !depth) continue;
            const int bpp = bpp_for(s->img.format);
            if (!bpp) continue;
            const uint32_t bytes = uint32_t(s->img.pw) * uint32_t(s->img.ph) * uint32_t(bpp);
            if (bytes == 0 || total + uint32_t((bytes + 255) & ~255u) > ReadBlock::kSize) continue;
            picks.push_back({s, 0, total, bytes});
            total += uint32_t((bytes + 255) & ~255u);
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
    for (const Picked& p : picks) {
        Surface* s = p.s;
        const char* kind = s->isDepth ? "depth" : "mask";
        fprintf(g_cap.file, "SURF %s %08X %u %u %u %u 0x%X %d %u\n", kind, s->addr, s->width, s->height,
                uint32_t(s->img.pw), uint32_t(s->img.ph), s->format, int(s->img.format), p.bytes);
        fwrite(cpu + p.offset, 1, p.bytes, g_cap.file);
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

void shadow_probe_tick() {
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
