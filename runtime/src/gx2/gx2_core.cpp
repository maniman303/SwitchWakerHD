#include "gfx/depth_peek.h"
#include "gfx/capture_schedule.h"
#include "../fixed_seed.h"
#include "platform/present_observer.h"
#include "platform/r5_slow_render.h"
#include "gfx/display_modes.h"
#include "../game_clock.h"
#include "../no_destroy.h"
#include "vsync_pacing.h"
#include "../mods/fast_forward.h"
#include "../mods/mod_actor_shadow_proof.h"
#include "../platform/host.h"
#ifdef __APPLE__
#include <pthread/qos.h>
#endif
#include <condition_variable>
#include <deque>
// GX2 core: command execution, display lists, context states, draws, clears,
// copies and presentation.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <string>
#include <vector>
#include <vector>

#include "gx2.h"
#include "gx2_cmd.h"
#include "gx2_fast.h"
#include "../platform/switch_cache.h"
#include "submitted_uniforms.h"
#include "../cloud_proto.h"
#include "gx2_regs.h"
#include "gx2_texture_regs.h"
#include "register_blocks.h"
#include "shader_key_dirty.h"
#include "backend_hooks.h"
#include "state_groups.h"
#include "register_class.h"
#include "thread_identity.h"
#ifdef WWHD_HAS_VULKAN
#include "gfx/vulkan/api.h"
#include "gfx/vulkan/background_checkpoint.h"
#endif
#include "runtime.h"
#include "hot_wait.h"
#include "savestate.h"
#include "draw_run_census.h"
#include "gfx/draw_batch.h"
namespace draw_batch {  // (gfx/draw_batch.h: defined here, once; draw_runs.h)
#if defined(WWHD_HAS_DEKO3D)
// deko3d has one render thread: plain globals avoid a soft-TLS call at each access on the Switch
#define WWHD_DRAW_BATCH_TLS
#else
#define WWHD_DRAW_BATCH_TLS thread_local
#endif
WWHD_DRAW_BATCH_TLS const Batch* t_current = nullptr;
WWHD_DRAW_BATCH_TLS bool t_consumed = false;
WWHD_DRAW_BATCH_TLS bool t_stateBroken = false;
WWHD_DRAW_BATCH_TLS bool t_immediateBroken = false;  // (2026-12-08) the same, without the uniform registers
WWHD_DRAW_BATCH_TLS uint32_t t_aluChanged = 0;       // bit 0: the pixel stage's uniform registers, bit 1: the vertex stage's
WWHD_DRAW_BATCH_TLS uint32_t t_vsBlocksChanged = 0;  // bit i: vertex-shader uniform block i's address changed
WWHD_DRAW_BATCH_TLS uint32_t t_vsBuffersChanged = 0; // bit i: fetch-shader vertex buffer group i's registers changed
WWHD_DRAW_BATCH_TLS uint32_t t_psBlocksChanged = 0;  // bit i: pixel-shader uniform block i's address changed
WWHD_DRAW_BATCH_TLS uint32_t t_brokeReg = 0;          // the register or op that last ended a continuation (draw_batch.h)
WWHD_DRAW_BATCH_TLS bool t_fsChanged = false;         // the fetch shader's program registers changed
CanHold g_canHold = nullptr;
}  // namespace draw_batch
#include "state_metadata_validation.h"
#include "guest_addr.h"
#include "../aspect.h"
#include "gfx/stereo.h"
#include "gfx/renderer.h"
#include "platform/perf_hint.h"
#include "platform/thread_sampler.h"
#include "render_prof.h"
#include "frame_profile.h"
#include "lockstep.h"
#ifdef WWHD_NATIVE_DRAW
#include "native_draw.h"
#include "native_pass.h"
#include "native_j3d_desc.h"
#include "native_j3d_desc_draw.h"
#include "native_draw/j3d_desc_depth_inst.h"
#endif
#ifdef WWHD_VK_SMOOTH
#include "../gfx/vulkan/frame_breakdown.h"
#include "../gfx/vulkan/smooth_defaults.h"
#endif
#include "native_coverage.h"
#include "register_forward.h"
#include "../latency_test.h"
#ifdef WWHD_DECOMP_FAST
#include "../cheapib/cheapib.h"  // cheap in-between frames (WWHD_CHEAPIB)
#include "../cheapib/ib_census.h"  // its draw census / checker (WWHD_IB_CENSUS)
#include "../drawoff/drawoff.h"  // the DrawDone wait off the critical path (WWHD_DRAWOFF)
#endif
#include "due_ticks.h"  // the held-frame due check without a clock call (WWHD_PRESENT_DUE_TICKS)

#ifdef WWHD_DECOMP_FAST
static void note_frames_done();  // (drawoff c2 flip times, update_flips)
#endif
using namespace Latte;

namespace gx2 {

// ---------------------------------------------------------------- register file and context states
static uint32 g_regs[kNumRegs];
// (R2) incremented when an ALU constant register in that stage's bank actually changes value:
// [0] pixel bank (< mmSQ_ALU_CONSTANT0_0 + 0x400), [1] vertex bank (>= it). Read by the ufBlock
// input check in shaders_dk.cpp; a context/save-state load bumps both.
uint64_t g_alu_bank_seq[2] = {};
static uint32* g_shadow = nullptr;  // register copy of the active GX2ContextState
// (2026-12-08) the shadow's copy is deferred to the context switch: every register write also wrote it (a second
// copy of the same words, ~1 ms a frame), but it is read only at GX2SetContextState / GX2SetupContextState. The
// range written since the last flush is copied then, from g_regs (the active context's complete truth).
// (2026-12-20) once the shadow and g_regs agree everywhere else, copy only the 256-word blocks written since
// the last flush (the written range spanned ~200 KiB of mostly untouched registers every frame), while a freshly
// set-up all-zero context still copies its exact written range.
constexpr uint32 kShadowBlockWords = 256;
constexpr uint32 kShadowBlocks = (kNumRegs + kShadowBlockWords - 1) / kShadowBlockWords;
static uint64_t g_shadowDirty[kShadowBlocks / 64] = {};
static bool g_shadowExact = true;  // outside the dirty marks, g_shadow == g_regs
static uint32 g_shadowLo = ~0u, g_shadowHi = 0;
static inline void shadow_clear_dirty() {
    for (uint64_t& w : g_shadowDirty) w = 0;
    g_shadowLo = ~0u;
    g_shadowHi = 0;
}
static inline void shadow_mark(uint32 first, uint32 n) {
    if (!g_shadow || !n || first >= kNumRegs) return;
    n = std::min(n, kNumRegs - first);
    g_shadowLo = std::min(g_shadowLo, first);
    g_shadowHi = std::max(g_shadowHi, first + n);
    const uint32 b0 = first / kShadowBlockWords, b1 = (first + n - 1) / kShadowBlockWords;
    for (uint32 b = b0; b <= b1; b++) g_shadowDirty[b >> 6] |= 1ull << (b & 63);
}
static void shadow_flush() {
    if (!g_shadow) { shadow_clear_dirty(); return; }
    if (g_shadowLo >= g_shadowHi) return;
    if (g_shadowExact) {
        // draw writes the primitive type straight into the live file; the old range copy only carried it
        // inside the written range, so preserve that exact behaviour while copying whole blocks
        constexpr uint32 kPrim = uint32(REGADDR::VGT_PRIMITIVE_TYPE);
        const uint32 oldPrim = g_shadow[kPrim];
        for (uint32 w = 0; w < kShadowBlocks / 64; w++) {
            uint64_t m = g_shadowDirty[w];
            g_shadowDirty[w] = 0;
            while (m) {
                const uint32 b = w * 64 + uint32(__builtin_ctzll(m));
                m &= m - 1;
                const uint32 first = b * kShadowBlockWords;
                const uint32 count = std::min<uint32>(kShadowBlockWords, kNumRegs - first);
                memcpy(g_shadow + first, g_regs + first, size_t(count) * sizeof(uint32));
            }
        }
        g_shadow[kPrim] = g_shadowLo <= kPrim && kPrim < g_shadowHi ? g_regs[kPrim] : oldPrim;
        g_shadowLo = ~0u;
        g_shadowHi = 0;
        return;
    }
    memcpy(g_shadow + g_shadowLo, g_regs + g_shadowLo, size_t(g_shadowHi - g_shadowLo) * sizeof(uint32));
    shadow_clear_dirty();
}
static std::unordered_map<uint32, std::vector<uint32>> g_contexts;
static std::recursive_mutex g_exec_mutex;
static RegisterBlocks<kNumRegs> g_register_blocks;

uint32* regs() { return g_regs; }

uint64_t g_reg_gen[kRegCats];
// the categories of each register (gx2.h RegCategory), a bit each
static const std::vector<uint8> g_reg_cat = [] {
    std::vector<uint8> c(kNumRegs, 0);
    auto add = [&](uint32 reg, int cat) { c[reg] |= uint8(1u << cat); };
    for (uint32 r = mmDB_DEPTH_SIZE; r <= mmDB_HTILE_DATA_BASE; r++) add(r, kRegCatTargets);  // (+ kDepthSlicesReg)
    for (uint32 r = mmCB_COLOR0_BASE; r < mmCB_COLOR0_FRAG + 8; r++) add(r, kRegCatTargets);  // BASE..FRAG, 8 each
    for (uint32 r : {uint32(REGADDR::CB_COLOR_CONTROL), uint32(REGADDR::CB_TARGET_MASK), uint32(REGADDR::DB_DEPTH_CONTROL),
                     uint32(REGADDR::PA_SC_GENERIC_SCISSOR_BR)})
        add(r, kRegCatTargetState);  // (the target memo compares their values: WWHD_DK_TARGET_MEMO2)
    for (uint32 r : {uint32(REGADDR::PA_SU_SC_MODE_CNTL), uint32(REGADDR::PA_CL_CLIP_CNTL),
                     uint32(REGADDR::PA_SU_POLY_OFFSET_FRONT_OFFSET), uint32(REGADDR::PA_SU_POLY_OFFSET_FRONT_SCALE),
                     uint32(REGADDR::PA_SU_POLY_OFFSET_CLAMP), uint32(REGADDR::DB_DEPTH_CONTROL),
                     uint32(REGADDR::DB_STENCILREFMASK), uint32(REGADDR::DB_STENCILREFMASK_BF),
                     uint32(REGADDR::CB_COLOR_CONTROL), uint32(REGADDR::CB_TARGET_MASK), uint32(REGADDR::PA_SU_POINT_SIZE)})
        add(r, kRegCatFixed);
    for (uint32 i = 0; i < 8; i++) add(REGADDR::CB_BLEND0_CONTROL + i, kRegCatFixed);
    for (uint32 r = REGADDR::CB_BLEND_RED; r <= REGADDR::CB_BLEND_ALPHA; r++) add(r, kRegCatFixed);
    for (uint32 r = REGADDR::PA_CL_VPORT_XSCALE; r <= REGADDR::PA_CL_VPORT_ZOFFSET; r++) add(r, kRegCatViewport);
    for (uint32 r : {uint32(REGADDR::PA_CL_CLIP_CNTL), uint32(REGADDR::PA_SC_GENERIC_SCISSOR_TL),
                     uint32(REGADDR::PA_SC_GENERIC_SCISSOR_BR)})
        add(r, kRegCatViewport);
    return c;
}();
static inline void bump_categories(uint32 cats) {
    while (cats) {
        const int c = __builtin_ctz(cats);
        g_reg_gen[c]++;
        cats &= cats - 1;
    }
}
static inline void bump_all_categories() { bump_categories((1u << kRegCats) - 1); }

// Register writes that can change how shaders are translated bump g_shader_state_gen; the
// renderer reuses its last shader lookup while it is unchanged. Uniforms, uniform/vertex buffer
// addresses and rewrites of an identical value don't count.
extern "C" { uint64_t g_shader_state_gen = 1; }
// Like g_shader_state_gen, but not bumped when only shader program registers change (start address,
// size, resources, exports: none of them is in the renderer's state hash), so the OpenGL renderer can
// keep its hash of the other registers when a draw just switches programs.
extern "C" { uint64_t g_shader_regs_gen = 1; }
static bool program_reg(uint32 reg) {
    return (reg >= mmSQ_PGM_START_PS && reg <= mmSQ_PGM_RESOURCES_VS) || (reg >= mmSQ_PGM_START_FS && reg <= mmSQ_PGM_RESOURCES_FS) ||
           (reg >= mmSQ_PGM_CF_OFFSET_PS && reg <= mmSQ_PGM_CF_OFFSET_FS);
}

// shader_irrelevant_reg (register_class.h); WWHD_VK_SHADER_ADDRESS_MEMO=1 (Vulkan) adds the texture
// address words, which bind_stage resolves freshly
static bool shader_address_memo() {
#ifdef WWHD_HAS_VULKAN
    static const bool addressMemo = [] {
        const char* e = getenv("WWHD_VK_SHADER_ADDRESS_MEMO");
        return render::vulkan() && e && !strcmp(e, "1");
    }();
    return addressMemo;
#else
    return false;
#endif
}
// How a register change counts for the shader-state counters, looked up per register (the game sets
// millions of registers per second): 0 = not at all, else counted; kRegMasked: only changes of the
// bits in mask[reg]; kRegProgram: a program register (not counted by g_shader_regs_gen).
// With the backend's shader_key_mask (backend_hooks.h; deko3d's: the fields its shader key ignores, texture
// addresses, viewport, blend, scissor, the alpha-test reference...) those don't count, so consecutive draws
// that only change them reuse the shader lookup.
// (bits 3-7: the register's categories, gx2.h RegCategory: one table and one pass in apply_regs)
enum : uint8 { kRegCounted = 1, kRegMasked = 2, kRegProgram = 4, kRegShaderBits = 7, kRegCatShift = 3 };
static_assert(kRegCats <= 8 - kRegCatShift, "the categories fit in the kind byte");
struct RegClasses {
    std::vector<uint8> kind = std::vector<uint8>(kNumRegs);
    std::vector<uint32> mask = std::vector<uint32>(kNumRegs);
};
static ShaderKeyMask shader_key_mask();
static RegClasses* g_regClasses = nullptr;  // built by build_reg_tables (before the first frame)
static inline const RegClasses& reg_classes() {
    // (2026-12-08) a plain pointer instead of a function-local static: the guard of a static
    // (`__cxa_guard`) cost ~0.5-1% of the render thread, and this is called on every register write
    return *g_regClasses;
}
static void build_reg_classes() {
    const ShaderKeyMask keyMask = shader_key_mask();
    static RegClasses storage;
    RegClasses& c = storage;
    for (uint32 reg = 0; reg < kNumRegs; reg++) {
        uint32 mask = ~0u;
        uint8 kind = shader_irrelevant_reg(reg, shader_address_memo()) ? 0 : kRegCounted;
        if (kind && keyMask && keyMask(reg, mask)) kind = mask ? kRegCounted | kRegMasked : 0;
        if (kind && program_reg(reg)) kind |= kRegProgram;
        c.kind[reg] = uint8(kind | g_reg_cat[reg] << kRegCatShift);
        c.mask[reg] = mask;
    }
    g_regClasses = &c;
}

static ShaderKeyDirtyStats shaderKeyDirtyStats;

// register state groups (state_groups.h): the continued-draw fast path of the Vulkan renderer
uint64_t g_full_state_version = 1;
uint32_t g_dirty_groups = 0;
static inline void note_full_state_change() {
    g_dirty_groups |= 1u << kSgOther;
    ++g_full_state_version;
}
ShaderKeyDirtyStats shader_key_dirty_stats() { return shaderKeyDirtyStats; }

// which register changes count for the shader key (backend_hooks.h), picked once the renderer runs
static ShaderKeyMask shader_key_mask() {
    static const ShaderKeyMask keyMask = pick_shader_key_mask(render::g_backend);
    return keyMask;
}

// (2026-12-08) per register: the vertex-shader block bit a write of it sets (0: not a block address word), so the
// continuation knows which blocks moved without scanning them
static uint32 g_reg_vsblk[kNumRegs];

// ---------------------------------------------------------------- register classes
// register_class.h: per-register tables built on the first register command (the renderer is
// chosen by then), with the switches the apply paths read, so they are not looked up per write
static RegisterClasses g_reg_classes;
static const uint8* const g_reg_class = g_reg_classes.cls;
static ShaderKeyBits g_key_bits;     // shader_key_mask(): set-context restore and bulk writes
static ShaderKeyBits g_vk_key_bits;  // vulkan_shader_key_mask with WWHD_VK_SHADER_KEY_DIRTY=1: small writes
static bool g_reg_tables_ready = false;
static bool g_fused_small = false;    // Vulkan: the per-word path for writes of up to 16 words
static bool g_key_dirty = false;      // WWHD_VK_SHADER_KEY_DIRTY=1
static bool g_collect_stats = false;  // WWHD_VK_STATS (Vulkan)
static bool g_classify = false;       // render-thread profiler on (rprof::enabled(); updated at each swap)

// per register: its change needs no bookkeeping beyond the copy (apply_regs_now's general path)
static uint8 g_reg_nowork[kNumRegs];

static void forward_check_start();
static void build_reg_tables() {
    // the draw classifier's buffer/constant class also takes the dynamic words (prof_fast_or_dynamic)
    g_reg_classes.build(shader_address_memo(),
                        [](uint32 r) { return prof_fast_or_dynamic(rprof::fast_class_reg(r), r); });
    g_classify = rprof::enabled();
    build_reg_classes();  // (the classes table the write paths read: built here, once)
    for (uint32 reg = mmSQ_VTX_UNIFORM_BLOCK_START; reg < mmSQ_VTX_UNIFORM_BLOCK_START + 7 * 16; reg++)
        g_reg_vsblk[reg] = (reg - mmSQ_VTX_UNIFORM_BLOCK_START) % 7 == 0 ? 1u << ((reg - mmSQ_VTX_UNIFORM_BLOCK_START) / 7) : 0u;
    {
        // (this fork) which registers the general path can skip after the copy: no shader key bits, no
        // register category, no vertex-shader block address (the same-state continuation's only check)
        const RegClasses& classes = reg_classes();
        for (uint32 reg = 0; reg < kNumRegs; reg++) {
            const bool shader = (classes.kind[reg] & kRegShaderBits) != 0;
            const bool cat = g_reg_cat[reg] != 0;
            const bool vsBlock = reg >= mmSQ_VTX_UNIFORM_BLOCK_START && reg < mmSQ_VTX_UNIFORM_BLOCK_START + 7 * 16 &&
                                 (reg - mmSQ_VTX_UNIFORM_BLOCK_START) % 7 == 0;
            g_reg_nowork[reg] = uint8(!shader && !cat && !vsBlock);
        }
    }
#ifdef WWHD_HAS_VULKAN
    {
        const char* e = getenv("WWHD_VK_FUSE_SMALL_REGS");
        // Enabled by default; explicit zero retains the original bulk path.
        g_fused_small = render::vulkan() && (!e || strcmp(e, "0") != 0);
        e = getenv("WWHD_VK_SHADER_KEY_DIRTY");
        g_key_dirty = e && !strcmp(e, "1");
        g_collect_stats = render::vulkan() && getenv("WWHD_VK_STATS") != nullptr;
    }
    if (g_key_dirty) g_vk_key_bits.build(vulkan_shader_key_mask);
#endif
    g_key_bits.build(shader_key_mask());
    g_reg_tables_ready = true;
    forward_check_start();
}
static inline void ensure_reg_tables() {
    if (__builtin_expect(!g_reg_tables_ready, 0)) build_reg_tables();
}

static inline void note_state_change(uint8 cls, uint32 old, uint32 value) {
    const uint32 g = state_group_change(cls & kRcGroup, old, value);
    g_dirty_groups |= 1u << g;
    g_full_state_version += !((kSgContinuedMask >> g) & 1);
}
static inline void classify_reg(uint8 cls, uint32 reg) {  // render-thread profiler's draw classifier
    if (cls & kRcProfFast) rprof::g_reg_dirty |= 1;
    else rprof::note_other_reg(reg);
}

// register writes copy a few words mostly (display lists set registers in groups of 1-7): short
// ones are copied inline instead of calling memcpy
static inline void copy_words(uint32* d, const uint32* v, uint32 n) {
    if (n > 8) {
        memcpy(d, v, n * 4);
        return;
    }
    for (uint32 i = 0; i < n; ++i) d[i] = v[i];
}
// (this fork) the same for the comparison before them: memcmp was ~4% of the Switch's render thread, most
// of it on writes of a few words
static inline bool same_words(const uint32* d, const uint32* v, uint32 n) {
    if (n > 8) return memcmp(d, v, n * 4) == 0;
    uint32 diff = 0;
    for (uint32 i = 0; i < n; ++i) diff |= d[i] ^ v[i];
    return diff == 0;
}

#ifdef WWHD_HAS_DEKO3D
// (deko3d, docs/grass-batching-o1-draw-time.md 6.3 "Move the detection out of the command loop") Two draws may be one
// same-state run while no register write in between changed anything but the addresses of vertex-shader uniform blocks
// (the grass: one draw a tuft, each with its own matrix block). The renderer compares the arguments, the programs and
// those addresses itself; the rest is kept here, where the register file is written, so that the command loop has no
// hook at all (draw_runs.h). vs_block_address(): word 0 of a vertex-shader uniform block (address); its size word and
// every other register end the sequence.
static inline bool vs_block_address(uint32 reg) {
    const uint32 i = reg - mmSQ_VTX_UNIFORM_BLOCK_START;
    return i < 16 * 7 && i % 7 == 0;
}
// a changed register that is not such an address: the next draw cannot continue the last one
static inline void note_changed_reg(uint32 reg) {
    if (!draw_batch::state_broken() && !vs_block_address(reg)) draw_batch::state_broken() = true;
    // (2026-12-08) and the same for a continuation drawn now (draw_batch.h: immediate_broken)
    if (!draw_batch::immediate_broken() && !vs_block_address(reg))
        draw_batch::immediate_broken() = true, draw_batch::broke_reg() = reg;
}
// the commands that leave a same-state continuation possible: register writes (noted in apply_regs, which compares the
// values) and draws (the renderer compares their arguments, programs and block addresses). Everything else may change
// what a draw does without a register showing it. A layout projection is scaled by the target bound now and tagged for
// stereo, so it ends the sequence even when its words come out the same (as it did before this change).
static inline bool keeps_sequence(Op op) {
    switch (op) {
    case OP_NOP:
    case OP_DEBUG_CONTEXT:
    case OP_CALL:  // (the nested commands are noted as they execute)
    case OP_SET_REGS:
    case OP_SET_REG_PAIRS:
    case OP_DRAW:
    case OP_DRAW_INDEXED:
    case OP_JPA_BATCH:
        return true;
    default:
        return false;
    }
}
#endif

#ifdef WWHD_HAS_VULKAN
static void apply_small_regs(uint32 first, const uint32* v, uint32 n) {
    const bool keyDirty = g_key_dirty, collectStats = g_collect_stats, classify = g_classify;
    bool changed = false, baselineBump = false, actualBump = false;
    uint64_t maskedWords = 0;
    for (uint32 i = 0; i < n; ++i) {
        const uint32 reg = first + i, value = v[i], old = g_regs[reg];
        if (old != value) {
            const uint8 cls = g_reg_class[reg];
            changed = true;
#ifdef WWHD_HAS_DEKO3D
            note_changed_reg(reg);  // (deko3d) a same-state continuation is over unless only an address changed
#endif
#ifdef WWHD_NATIVE_DRAW
            native_draw::journal(reg, old);
#endif
            note_state_change(cls, old, value);
            if (const uint32 cats = g_reg_cat[reg]) bump_categories(cats);  // (this fork)
            if (classify) classify_reg(cls, reg);
            if ((collectStats || !actualBump) && !(cls & kRcShaderIrrelevant)) {
                baselineBump = true;
                if (keyDirty && !g_vk_key_bits.changed(reg, old, value)) {
                    if (collectStats) ++maskedWords;
                } else actualBump = true;
            }
            g_regs[reg] = value;
        }
    }
    // Shadow can differ even when registers already match: draw mutates
    // primitive type directly, and context setup initializes only shadow.
    shadow_mark(first, n);  // (written to it at the next context switch: shadow_flush)
#ifdef WWHD_NATIVE_DRAW
    // (inside the checked register ranges of the packet drawn last: its next instance compares them; such a write bumps
    // neither the epoch nor the journal's count, so the journal's epoch == journalled bumps rule holds)
    const bool bump = changed && !native_draw::checked_regs(first, n);
    native_draw::g_epoch += bump;
    native_draw::g_journalBumps += bump;
#endif
    if (actualBump) { ++g_shader_state_gen; ++g_shader_regs_gen; }
    if (changed && collectStats) {
        ++shaderKeyDirtyStats.changedBatches;
        shaderKeyDirtyStats.baselineWouldBumps += baselineBump;
        shaderKeyDirtyStats.actualBumps += actualBump;
        shaderKeyDirtyStats.avoidedBumps += baselineBump && !actualBump;
        shaderKeyDirtyStats.maskedWords += maskedWords;
    }
}
#endif

// WWHD_GX2_FORWARD_CHECK=1 (register_forward.h): the check sink, set at the first register command
static void forward_check_start() {
    static const bool on = [] { const char* e = getenv("WWHD_GX2_FORWARD_CHECK"); return e && !strcmp(e, "1"); }();
    if (!on || forward::g_check) return;
    static forward::CheckSink sink;
    sink.copy.assign(g_regs, g_regs + kNumRegs);
    forward::g_check = &sink;
    forward::set_sink(&sink);
    LOG("[gx2 forward check] on");
}
static void forward_check_draw() {
    auto& c = *forward::g_check;
    ++c.draws;
    if (!memcmp(c.copy.data(), g_regs, sizeof g_regs)) {
        if (c.draws % 100000 == 0) LOG("[gx2 forward check] %llu draws, %llu with differences", (unsigned long long)c.draws, (unsigned long long)c.mismatchDraws);
        return;
    }
    if (c.mismatchDraws++ < 16)
        for (uint32 i = 0, said = 0; i < kNumRegs && said < 8; ++i)
            if (c.copy[i] != g_regs[i]) {
                LOG("[gx2 forward check] draw %llu: register %04X forwarded %08X, file %08X", (unsigned long long)c.draws, i, c.copy[i], g_regs[i]);
                ++said;
            }
    c.copy.assign(g_regs, g_regs + kNumRegs);  // (each difference once)
}
// the draw's own write (the Vulkan draw() sets the primitive type in the file it is given): a draw thread makes it in
// its copy itself, so the check copy takes it as the draw left it
static void forward_check_drawn() {
    const uint32 r = uint32(REGADDR::VGT_PRIMITIVE_TYPE);
    forward::g_check->copy[r] = g_regs[r];
}
static void apply_regs_now(uint32 first, const uint32* v, uint32 n);
// every register command's write; a draw thread's copy gets it too while one runs (register_forward.h)
static void apply_regs(uint32 first, const uint32* v, uint32 n) {
    if (first >= kNumRegs || n > kNumRegs - first) return;
#ifdef WWHD_DECOMP_FAST
    static_assert(cheapib::kB1Alu0 == mmSQ_ALU_CONSTANT0_0, "cheapib b1: ALU constant base");
    if (first < mmSQ_ALU_CONSTANT0_0 + 0x1000 && first + n > mmSQ_ALU_CONSTANT0_0) CHEAPIB_B1_ALU_WRITTEN(first, n)
#endif
    apply_regs_now(first, v, n);
    forward::note(first, &g_regs[first], n);
}
static void apply_regs_now(uint32 first, const uint32* v, uint32 n) {
    ensure_reg_tables();
    g_register_blocks.touch(first, n);
    // ALU constants (uniform registers, most of the register traffic): continued state (one dirty
    // group), shader-irrelevant, a buffer/constant word for the draw classifier; nothing else to
    // decide per word. (Not with WWHD_VK_STATS, which counts these batches too.)
    if (first >= mmSQ_ALU_CONSTANT0_0 && first + n <= mmSQ_ALU_CONSTANT0_0 + 0x1000 && !g_collect_stats) {
        uint32* d = &g_regs[first];
#ifdef __SWITCH__
        // (this fork) copied without the comparison: nothing on the Switch reads the dirty group, and compared
        // then copied these were the render thread's biggest memcmp (lava: +1.2% of its time)
#ifdef WWHD_HAS_DEKO3D
        // (deko3d, 6.3) the uniform registers are not block addresses, so a changed word here ends a same-state
        // continuation. The words are compared only while one is still possible, where the comparison was done for
        // every write before anyway (draw_runs write_breaks); once the state is broken the copy alone says so.
        // (2026-12-08) the bank of the write: a continuation drawn now keeps every binding of the draw before it
        // and only repacks that stage's uniform block (draw.cpp alu_continue). Set for any uniform-register write:
        // the pack itself finds the values unchanged when they are.
        // (R2) compare each word so the bank's change counter advances only on a real value change; shaders whose
        // bank did not change skip their ufBlock op walk in pack_uniforms_cached.
        {
            const uint32_t vsBank = mmSQ_ALU_CONSTANT0_0 + 0x400;
            if (first < vsBank) draw_batch::alu_changed() |= 1u;
            if (first + n > vsBank) draw_batch::alu_changed() |= 2u;
            uint32_t changedBanks = 0;
            for (uint32 i = 0; i < n; i++) {
                if (d[i] != v[i]) {
                    d[i] = v[i];
                    changedBanks |= first + i < vsBank ? 1u : 2u;
                }
            }
            if (!draw_batch::state_broken() && changedBanks) draw_batch::state_broken() = true;
            if (changedBanks & 1u) ++g_alu_bank_seq[0];
            if (changedBanks & 2u) ++g_alu_bank_seq[1];
        }
#else
        copy_words(d, v, n);
#endif
        g_dirty_groups |= 1u << kSgAluConst;
        if (g_classify) rprof::g_reg_dirty |= 1;
        shadow_mark(first, n);
        return;
#else
        if (memcmp(d, v, n * 4) != 0) {
#ifdef WWHD_NATIVE_DRAW
            // (inside the declared instance register ranges of the packet drawn last: its next instance patches them)
            if (!native_draw::instance_regs(first - mmSQ_ALU_CONSTANT0_0, n)) ++native_draw::g_epoch;
#endif
#ifdef WWHD_HAS_DEKO3D
            draw_batch::state_broken() = true;  // (6.3) the uniform registers changed: no continuation
#endif
            g_dirty_groups |= 1u << kSgAluConst;
            if (g_classify) rprof::g_reg_dirty |= 1;
            copy_words(d, v, n);
            if (first < mmSQ_ALU_CONSTANT0_0 + 0x400) ++g_alu_bank_seq[0];
            if (first + n > mmSQ_ALU_CONSTANT0_0 + 0x400) ++g_alu_bank_seq[1];
        }
        shadow_mark(first, n);
        return;
#endif
    }
#ifdef WWHD_HAS_DEKO3D
    // Uniform blocks are 7 words (address, size, constants). The general path's per-word bookkeeping
    // only needs the block's changed bit; a vertex block's non-address words still go through the
    // shader-key tables. The fast path handles aligned writes that stay inside one block.
    if (n == 7 && !g_collect_stats) {
        const bool inPs = first >= mmSQ_PS_UNIFORM_BLOCK_START && first + 7 <= mmSQ_PS_UNIFORM_BLOCK_START + 7 * 16;
        const bool inVs = first >= mmSQ_VTX_UNIFORM_BLOCK_START && first + 7 <= mmSQ_VTX_UNIFORM_BLOCK_START + 7 * 16;
        const uint32_t base = inPs ? mmSQ_PS_UNIFORM_BLOCK_START : mmSQ_VTX_UNIFORM_BLOCK_START;
        if ((inPs || inVs) && (first - base) % 7 == 0) {
            uint32* d = &g_regs[first];
            bool changed = false;
            for (uint32 i = 0; i < 7; i++) if (d[i] != v[i]) { changed = true; break; }
            if (!changed) { shadow_mark(first, 7); return; }
            const uint32_t bit = 1u << ((first - base) / 7);
#ifdef WWHD_NATIVE_DRAW
            if (!native_draw::checked_regs(first, 7)) {
                ++native_draw::g_epoch;
                ++native_draw::g_journalBumps;
            }
#endif
            if (inPs) {
                draw_batch::state_broken() = true;
                draw_batch::ps_blocks_changed() |= bit;
            } else {
                bool stateBump = false, regsBump = false;
                uint32 cats = 0;
                const bool classify = g_classify;
                const RegClasses& classes = reg_classes();
                for (uint32 i = 0; i < 7; i++) {
                    const uint32 reg = first + i, old = d[i];
                    if (old == v[i]) continue;
#ifdef WWHD_NATIVE_DRAW
                    native_draw::journal(reg, old);
#endif
                    if (i == 0) {
                        draw_batch::vs_blocks_changed() |= bit;
                        continue;
                    }
                    if (!draw_batch::immediate_broken()) {
                        draw_batch::immediate_broken() = true;
                        draw_batch::broke_reg() = reg;
                    }
#ifndef __SWITCH__
                    note_state_change(g_reg_class[reg], old, v[i]);
#endif
                    if (classify) classify_reg(g_reg_class[reg], reg);
                    const uint8 ccls = classes.kind[reg];
                    cats |= ccls >> kRegCatShift;
                    if (!(ccls & kRegShaderBits) || ((ccls & kRegMasked) && !((old ^ v[i]) & classes.mask[reg]))) continue;
                    stateBump = true;
                    if (!(ccls & kRegProgram)) regsBump = true;
                }
                if (cats) bump_categories(cats);
                g_shader_state_gen += stateBump;
                g_shader_regs_gen += regsBump;
            }
            for (uint32 i = 0; i < 7; i++) d[i] = v[i];
            shadow_mark(first, 7);
            return;
        }
    }
#endif
#ifdef WWHD_HAS_VULKAN
    // Vulkan renderer only (the Metal renderer keeps the original bulk path)
    if (g_fused_small && n <= 16) {
        apply_small_regs(first, v, n);
        return;
    }
#endif
    if (!same_words(&g_regs[first], v, n)) {  // (this fork: inline for short writes)
        const bool classify = g_classify;
#ifdef WWHD_NATIVE_DRAW
        if (!native_draw::checked_regs(first, n)) {
            ++native_draw::g_epoch;
            ++native_draw::g_journalBumps;
        }
#endif
        // (this fork) the shader-state counters and the register categories (gx2.h) from one table
        // (reg_classes: with the backend's shader_key_mask), in the same pass over the changed registers
        const RegClasses& classes = reg_classes();
        bool stateBump = false, regsBump = false;
        uint32 cats = 0;
        // (this fork) a register with no shader key bits, no category and no classified word needs nothing at all
        // after the copy (g_reg_nowork; WWHD_DK_REG_NOWORK)
        bool brokeOnce = false;
#ifdef WWHD_HAS_DEKO3D
        // (2026-12-08) The whole write being outside the vertex stage's block words ends a same-state run; which
        // registers end a *continuation* is decided per changed word below, because a game state block can carry a
        // followable register (the alpha-test reference) together with ones that are not (blend constants, the
        // stencil reference, the alpha test's enable word).
        const bool insideVsBlocks = first >= mmSQ_VTX_UNIFORM_BLOCK_START &&
                                    first + n <= mmSQ_VTX_UNIFORM_BLOCK_START + 7 * 16;
        if (!insideVsBlocks) {
            brokeOnce = true;
            draw_batch::state_broken() = true;  // some word of this write changed (same_words was false)
        }
#endif
        const bool nowork = brokeOnce && !classify;  // (no shader key bits, no category, not a block address)
        for (uint32 i = 0; i < n; i++) {
            const uint32 reg = first + i, old = g_regs[reg];
            if (old == v[i]) continue;
#ifdef WWHD_HAS_DEKO3D
            // (2026-12-08) What a continuation can follow, per changed word: the alpha-test reference (a loose value
            // of the pixel stage's packed block - backend.cpp's shader-key mask calls it a uniform), a vertex
            // buffer's registers (it rebinds that stream), a pixel-shader uniform block (it rebinds that stage's),
            // a vertex-shader uniform block address (it rebinds that block), the fetch shader's program (it resolves
            // the fetch shader again). Anything else is a binding or a state the continuation would keep using: it
            // ends the sequence here, with the register named for the [dk] line.
            if (reg == Latte::REGADDR::SX_ALPHA_REF) {
                draw_batch::alu_changed() |= 4u;  // (the pack rewrites the loose values, the registers did not move)
                continue;
            }
            if (reg - mmSQ_VTX_ATTRIBUTE_BLOCK_START < 7 * 16) {
                draw_batch::vs_buffers_changed() |= 1u << ((reg - mmSQ_VTX_ATTRIBUTE_BLOCK_START) / 7);
                continue;
            }
            if (reg - mmSQ_PS_UNIFORM_BLOCK_START < 7 * 16) {
                draw_batch::ps_blocks_changed() |= 1u << ((reg - mmSQ_PS_UNIFORM_BLOCK_START) / 7);
                continue;
            }
            if (reg - mmSQ_VTX_UNIFORM_BLOCK_START < 7 * 16 && g_reg_vsblk[reg]) {
                draw_batch::vs_blocks_changed() |= g_reg_vsblk[reg];
                continue;
            }
            if (reg >= mmSQ_PGM_START_FS && reg <= mmSQ_PGM_START_FS + 2) {
                draw_batch::fs_changed() = true;
                continue;
            }
            if (!draw_batch::immediate_broken()) {
                draw_batch::immediate_broken() = true;
                draw_batch::broke_reg() = reg;
            }
#endif
            if (nowork && g_reg_nowork[reg]) continue;
#ifdef WWHD_NATIVE_DRAW
            native_draw::journal(reg, old);
#endif
#ifdef __SWITCH__
            // (this fork) the state groups are the Vulkan renderer's: no class table lookup per changed register
            if (classify) classify_reg(g_reg_class[reg], reg);
#else
            const uint8 cls = g_reg_class[reg];
            note_state_change(cls, old, v[i]);
            if (classify) classify_reg(cls, reg);
#endif
            const uint8 c = classes.kind[reg];
            cats |= c >> kRegCatShift;
            if (!(c & kRegShaderBits) || ((c & kRegMasked) && !((old ^ v[i]) & classes.mask[reg]))) continue;
            stateBump = true;
            if (!(c & kRegProgram)) regsBump = true;
        }
        if (cats) bump_categories(cats);
        const bool collectStats = g_collect_stats;
        if(collectStats) {  // (this fork: otherwise the counters above)
            bool baselineBump = false, actualBump = false;
            uint64_t maskedWords = 0;
            for(uint32 i = 0; i < n; ++i) {
                uint32 reg = first + i;
                if(g_regs[reg] == v[i] || (g_reg_class[reg] & kRcShaderIrrelevant)) continue;
                baselineBump = true;
                if(!g_key_bits.changed(reg, g_regs[reg], v[i])) {
                    if(collectStats) ++maskedWords;
                } else actualBump = true;
                if(actualBump && !collectStats) break;
            }
            if(actualBump) { ++g_shader_state_gen; ++g_shader_regs_gen; }
            if(collectStats) {
                ++shaderKeyDirtyStats.changedBatches;
                shaderKeyDirtyStats.baselineWouldBumps += baselineBump;
                shaderKeyDirtyStats.actualBumps += actualBump;
                shaderKeyDirtyStats.avoidedBumps += baselineBump && !actualBump;
                shaderKeyDirtyStats.maskedWords += maskedWords;
            }
        } else
        {
            g_shader_state_gen += stateBump;  // (this fork)
            g_shader_regs_gen += regsBump;
        }
        memcpy(&g_regs[first], v, n * 4);
    }
    shadow_mark(first, n);
}

// ---------------------------------------------------------------- display list recording
// Display lists being recorded: one slot per recording thread, found by the thread's identity (its
// thread pointer where there is one) instead of a thread_local, which cost a TLS lookup on every
// emit of every thread (in a dlopened library, as on Android, a call into the TLS resolver). A slot
// is written only by its owner; an emit while no thread records skips the scan. The owners sit
// apart from the positions, which the recording thread advances per command. Idea from the
// GreenNaugahyde Android fork (v0.9.5).
struct alignas(64) Recording {
    uint32 start = 0, pos = 0, end = 0;
    uint32 dropped = 0;  // bytes of commands that didn't fit (said once, when the list ends)
    uint32 last = 0;  // the last recorded command's header (round 45: register writes merge into it), 0 = none
    uint32 recorded = 0, merged = 0;  // (the [gx2] line's counts: per thread, added up at GX2EndDisplayList)
};
constexpr int kMaxRecorders = 64;
alignas(64) static std::atomic<uintptr_t> g_rec_owner[kMaxRecorders];
static Recording g_recs[kMaxRecorders];
alignas(64) static std::atomic<int> g_recording{0};  // slots in use
static std::atomic<int> g_rec_slots{0};               // slots ever claimed (the scan's end)
static inline uintptr_t self_id() { return thread_identity(); }
static inline Recording* find_rec(uintptr_t id) {
    for (int i = 0, n = g_rec_slots.load(std::memory_order_acquire); i < n; i++)
        if (g_rec_owner[i].load(std::memory_order_acquire) == id) return &g_recs[i];
    return nullptr;
}
static inline bool valid_list_buffer(uint32_t start, uint32_t size) {
    if (!start) return true;
    if (start >= mem::kMem2Start && start <= mem::kMem2End && size <= mem::kMem2End - start) return true;
    if (start >= mem::kMem1 && start <= mem::kMem1 + mem::kMem1Size && size <= mem::kMem1 + mem::kMem1Size - start)
        return true;
    return false;
}
#ifdef __SWITCH__
// (2026-12-16) the hot emit path keeps its slot in a direct-mapped hint keyed by thread_identity()
// (one TPIDRRO_EL0 read), not a thread_local (soft TLS calls __aarch64_read_tp on every access).
// The hint is only a cache of one pointer: its owner is checked in g_rec_owner before use, so a
// colliding thread overwriting or clearing the hint can never hand out another thread's slot.
struct RecHint {
    std::atomic<Recording*> rec{nullptr};
};
constexpr int kRecHint = 64;
static RecHint g_rec_hints[kRecHint];
static inline int rec_hash(uintptr_t id) { return int((id >> 4) & (kRecHint - 1)); }
static inline bool rec_owned_by(const Recording* r, uintptr_t id) {
    if (!r || r < g_recs || r >= g_recs + kMaxRecorders) return false;
    return g_rec_owner[r - g_recs].load(std::memory_order_acquire) == id;
}
static inline Recording* rec_hint_set(uintptr_t id, Recording* r) {
    g_rec_hints[rec_hash(id)].rec.store(r, std::memory_order_release);
    return r;
}
static inline void rec_hint_forget(uintptr_t id) {
    RecHint& h = g_rec_hints[rec_hash(id)];
    if (rec_owned_by(h.rec.load(std::memory_order_relaxed), id))
        h.rec.store(nullptr, std::memory_order_release);
}
#endif
static inline Recording* recording() {
    if (!g_recording.load(std::memory_order_acquire)) return nullptr;
    const uintptr_t id = self_id();
#ifdef __SWITCH__
    Recording* r = g_rec_hints[rec_hash(id)].rec.load(std::memory_order_acquire);
    if (rec_owned_by(r, id)) return r;
#endif
    return find_rec(id);
}
static Recording* claim_rec() {
    const uintptr_t id = self_id();
    if (Recording* r = find_rec(id)) {
#ifdef __SWITCH__
        return rec_hint_set(id, r);  // (this fork)
#endif
        return r;
    }
    for (int i = 0; i < kMaxRecorders; i++) {
        uintptr_t free = 0;
        if (g_rec_owner[i].compare_exchange_strong(free, id)) {
            int n = g_rec_slots.load();
            while (n < i + 1 && !g_rec_slots.compare_exchange_weak(n, i + 1)) {}
            g_recording++;
#ifdef __SWITCH__
            return rec_hint_set(id, &g_recs[i]);  // (this fork)
#endif
            return &g_recs[i];
        }
    }
    LOG("[gx2] too many threads recording display lists");
    return nullptr;
}
static void release_rec(Recording* r) {
    *r = Recording{};
#ifdef __SWITCH__
    rec_hint_forget(self_id());
#endif
    g_rec_owner[r - g_recs].store(0, std::memory_order_release);
    g_recording--;
}
// a display list is being recorded on this thread
bool recording_display_list() {
    const Recording* rec = recording();
    return rec && rec->start;
}
// a command that does not fit: dropped, counted for the line at GX2EndDisplayList
static void record_overflow(Recording* rec, uint32 bytes) {
    if (!rec->dropped) {
        static std::atomic<unsigned> full{0};
        if (full.fetch_add(1) < 8) LOG("[gx2] display list at %08X (%u bytes) is full; its further commands are dropped", rec->start, rec->end - rec->start);
    }
    rec->dropped += bytes;  // the total is said at GX2EndDisplayList (a line per command filled the disk)
}

static void execute_one(Op op, const uint32* p, uint32 n);
// draw runs (draw_runs.h; WWHD_VK_BATCH_RUNS, WWHD_VK_INDEX_RUNS; on by default in the normal build, =0 turns one off)
#include "draw_runs.h"
bool draw_runs::hold_allowed() {
#ifdef WWHD_NATIVE_DRAW
    // (a J3D draw's name or a described J3D draw waiting for the site's draw belongs to the next draw alone)
    if (native_draw::g_j3dKey || native_draw::j3ddesc::g_pending) return false;
#endif
    return true;
}

// ---------------------------------------------------------------- submitted uniform blocks
// (submitted_uniforms.h) WWHD_GX2_SUBMITTED_UNIFORMS=0 turns it off: draws in display lists then read
// uniform blocks from guest memory whenever the render thread executes them (the old behaviour).
static bool submitted_uniforms_compute() {
    static const bool on = [] {
        const char* e = getenv("WWHD_GX2_SUBMITTED_UNIFORMS");
        // Every renderer reads these snapshots. Without them the render thread can copy a
        // display list's uniform blocks after the game has rewritten them for the next frame
        // (Windfall's lighthouse: timing-dependent dark/blue lighting on deko3d).
        const bool v = !e || atoi(e) != 0;
        LOG("[gx2] display-list uniform blocks: %s", v ? "as submitted (default)" : "read when executed (WWHD_GX2_SUBMITTED_UNIFORMS=0)");
        return v;
    }();
    return on;
}
// (this fork) asked at every uniform-block bind and display-list call: a plain read after the first
int g_submitted_uniforms = -1;  // (gx2_cmd.h)
static inline bool submitted_uniforms_on() {
    int v = g_submitted_uniforms;
    if (__builtin_expect(v < 0, 0)) g_submitted_uniforms = v = submitted_uniforms_compute() ? 1 : 0;
    return v != 0;
}
static submitted::DisplayListIndex g_dl_index;
// per recording slot: the blocks bound and lists called while recording
static std::vector<submitted::Range> g_rec_blocks[kMaxRecorders];
static std::vector<uint32> g_rec_calls[kMaxRecorders];
static std::mutex g_snap_mutex;
static std::vector<submitted::Snapshot*> g_snap_free;
static uint64_t g_snap_ids = 0;  // submitting thread (the game's GX2 thread)
static submitted::Snapshot* g_snap_active = nullptr;  // render thread

void note_uniform_block_on(uint32 addr, uint32 size) {
    if (!submitted_uniforms_on()) return;
    if (Recording* rec = recording(); rec && rec->start) g_rec_blocks[rec - g_recs].push_back({addr, size});
}
const uint8_t* submitted_uniform_block(uint32 addr, uint32 size) {
    return g_snap_active ? g_snap_active->find(addr, size) : nullptr;
}
const uint8_t* submitted_uniform_block_held(uint32 addr, uint32 size, uint32& held) {
    held = 0;
    if (!g_snap_active) return nullptr;
#if defined(WWHD_DECOMP_FAST) || defined(WWHD_HAS_DEKO3D)
    uint32 got = 0;
    const uint8_t* bytes = g_snap_active->find_held(addr, got);
    held = got;
    return got >= size ? bytes : nullptr;
#else
    return g_snap_active->find(addr, size);  // (other renderers: the plain lookup; held stays 0)
#endif
}
uint64_t submitted_uniforms_id() { return g_snap_active ? g_snap_active->id() : 0; }
#if defined(WWHD_DECOMP_FAST) || defined(WWHD_HAS_DEKO3D)
bool submitted_uniform_covers(uint32 addr, uint32 size) { return g_snap_active && g_snap_active->covers(addr, size); }  // (drawoff)
#endif
static bool snapshot_readable(uint32 addr, uint32 size) {
    const uint64_t end = uint64_t(addr) + size + submitted::Snapshot::kTail;
    auto in = [&](uint64_t lo, uint64_t hi) { return addr >= lo && end <= hi; };
    return in(mem::kMem2Start, mem::kMem2End) || in(mem::kRuntimeStart, mem::kRuntimeEnd) ||
           in(mem::kMem1, uint64_t(mem::kMem1) + mem::kMem1Size) || in(mem::kFgBucket, uint64_t(mem::kFgBucket) + mem::kFgBucketSize);
}
// a display-list call from the command stream: its blocks as they are now go with it
static submitted::Snapshot* submit_snapshot(uint32 list, uint32 size) {
    if (!submitted_uniforms_on()) return nullptr;
    static thread_local std::vector<submitted::Range> ranges;
    ranges.clear();
    if (!g_dl_index.blocks(list, size, ranges) || ranges.empty()) return nullptr;
    submitted::Snapshot* s = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_snap_mutex);
        if (!g_snap_free.empty()) { s = g_snap_free.back(); g_snap_free.pop_back(); }
    }
    if (!s) s = new submitted::Snapshot;
    const size_t bytes = s->build(++g_snap_ids, ranges, [](uint32 a) { return (const uint8_t*)mem::ptr(a); }, snapshot_readable, true);
    // debug: WWHD_GX2_SUBMITTED_STATS=1 logs the copies made, every 1000 submissions
    static const bool stats = getenv("WWHD_GX2_SUBMITTED_STATS") != nullptr;
    if (stats) {
        static uint64_t blocks = 0, total = 0;
        blocks += s->blocks();
        total += bytes;
        if (g_snap_ids % 1000 == 0) {
            LOG("[gx2] submitted uniforms: %llu submissions, last 1000: %.1f blocks and %.1f KB each; %zu lists indexed",
                (unsigned long long)g_snap_ids, blocks / 1000.0, total / 1000.0 / 1024, g_dl_index.size());
            blocks = total = 0;
        }
    }
    return s;
}
#ifdef WWHD_DECOMP_FAST
static auto ib_readable = [](uint32 a, uint32 n) { return snapshot_readable(a, n); };
const submitted::Snapshot* active_snapshot() { return g_snap_active; }  // (render thread; cheapib b1)
void apply_alu_regs(uint32_t first, const uint32_t* values, uint32_t count) { apply_regs(first, values, count); }
#endif
static void set_active_snapshot(submitted::Snapshot* s) {  // render thread
    if (g_snap_active) {
        std::lock_guard<std::mutex> lk(g_snap_mutex);
        g_snap_free.push_back(g_snap_active);
    }
    g_snap_active = s;
}

// ---------------------------------------------------------------- render thread
// Like the real GPU, command execution runs asynchronously to the game: GX2 calls append to a
// queue that a render thread turns into Metal work. WWHD_NO_RENDER_THREAD=1 executes inline.
static const bool g_render_thread = getenv("WWHD_NO_RENDER_THREAD") == nullptr;
// never destroyed (no_destroy.h): the detached render thread waits on g_q_cv (with no timeout while idle) and uses the
// queue until the process ends, also when it leaves through std::exit (the game's exit(), its main thread returning)
static NoDestroy<std::mutex> g_q_mutex_store;
static std::mutex& g_q_mutex = g_q_mutex_store.value;
static NoDestroy<std::condition_variable> g_q_cv_store, g_q_done_cv_store;
static std::condition_variable& g_q_cv = g_q_cv_store.value;
static std::condition_variable& g_q_done_cv = g_q_done_cv_store.value;
// (2026-12-09, docs/submission-pipeline-design.md D1) The queue is a list of command BUFFERS, not one flat stream:
// a thread that stages commands hands its buffer over instead of copying every word into a shared vector (and taking
// the queue's mutex for the copy). Each buffer has exactly one owner at a time - the staging thread, then the queue,
// then the render thread's work list, then the free list - and no buffer is ever shared or swapped between two
// threads. (A first attempt swapped the staging vector into the flat queue when it was empty and crashed: the
// producer's new buffer was a recycled one with a small capacity, and stage_regs' stale header reference then wrote
// into the freed heap on the first reallocation.)
static NoDestroy<std::vector<std::vector<uint32>>> g_q_queue_store, g_q_free_store, g_q_work_store;
static std::vector<std::vector<uint32>>& g_q_queue = g_q_queue_store.value;  // (published, waiting to be executed)
static std::vector<std::vector<uint32>>& g_q_free = g_q_free_store.value;    // (executed, cleared, reusable)
static std::vector<std::vector<uint32>>& g_q_work = g_q_work_store.value;    // (the render thread's, while it executes)
// a recycled buffer as big as a full staging block, or a fresh one: a staging buffer never reallocates while a block
// is being filled (stage_regs' index-into-the-buffer arithmetic relies on the block boundaries, kStageWords)
constexpr size_t kStageReserve = 1024 + 1024;
static std::vector<uint32> take_buffer() {
    if (g_q_free.empty()) return std::vector<uint32>();
    std::vector<uint32> b = std::move(g_q_free.back());
    g_q_free.pop_back();
    b.clear();
    if (b.capacity() < kStageReserve) b.reserve(kStageReserve);
    return b;
}
static size_t queue_words() {
    size_t n = 0;
    for (const std::vector<uint32>& b : g_q_queue) n += b.size();
    return n;
}

static bool g_q_waiting = false;
// (2026-12-10, docs/core1-wait-plan.md P4') how long the render thread spins (hint instruction iterations) before it
// sleeps: ~4,000 `yield` hints are a few tens of microseconds, the range of one queue wake
static constexpr int kQueueSpinHints = 4000;
// (2026-12-10, docs/core1-wait-plan.md P4') Is there work queued? Written by the publishers and cleared by the render
// thread when it takes the queue; read by the render thread's bounded spin, which needs it without the queue's mutex
// (reading g_q_queue.empty() there would race with the publishers).
static std::atomic<bool> g_q_ready{false};
static uint64_t g_fence_issued = 0, g_fence_done = 0;
static std::atomic<uint64_t> g_render_wait_ns{0};
uint64_t render_thread_wait_ns() { return g_render_wait_ns.load(std::memory_order_relaxed); }

std::atomic<const char*> g_render_stage{nullptr};
// The render thread's progress for the watchdog, on a cache line of its own: these are written for
// every command, and next to the queue's mutex and vectors (which the game's main thread writes for
// every GX2 call) each write took the line away from the main thread. Only the render thread writes
// them, so the count is a plain load and store (the locked increment was ~12% of the render thread).
struct alignas(64) RenderProgress {
    std::atomic<uint32> op{0xFF};          // command being executed (0xFF: none)
    std::atomic<bool> idle{true};          // waiting for commands
    std::atomic<uint64_t> commands{0};     // commands executed so far
};
static RenderProgress g_progress;

static int64_t steady_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
#ifdef __SWITCH__
// the render thread's handle: the debug server's "rtcores" moves it between cores while the game runs (a test)
uint32_t g_render_thread_handle = 0;
#endif
static void render_thread_main() {
    host::set_thread_name("GX2 render");
    host::place_thread(2);  // (this fork) the render thread: host core 2, or 0 and 2 with WWHD_CORE_LAYOUT
#ifdef __SWITCH__
    g_render_thread_handle = threadGetCurHandle();
    // (this fork) one core, not cores 0 and 2: allowed both, the thread moved between them and lost its caches each
    // time; pinned to either core it was 0.4-0.5 fps faster at Outset (2026-10-22, A/B in one boot: core 2 26.18,
    // core 0 26.15, cores 0 and 2 25.74). WWHD_RENDER_PIN=0 ([dev]) restores the two-core mask.
    if (host::core_layout_on()) {
        const char* e = getenv("WWHD_RENDER_PIN");
        if (!(e && *e == '0')) host::set_thread_cores(2, 0x4);
    }
#endif
    // the game thread waits at its swap for depth-peek answers: wake this thread's command wait so it
    // retires the copies (gfx/depth_peek.h)
    gfx::depth_peek::set_render_wake([] { { std::lock_guard<std::mutex> lk(g_q_mutex); } g_q_cv.notify_all(); });
    if (!r5_slow_render::apply("GX2 render")) host::boost_thread_priority();
    perf_hint::add_current_thread();
    thread_sampler::add_current_thread("render");
    switchcache::set_render_batching(true);
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(g_q_mutex);
            g_q_waiting = true;
            if (g_q_queue.empty()) {
                fprof::Scope fprofWait(fprof::kRenderWait);  // (frame_profile.h)
                g_progress.idle.store(true, std::memory_order_relaxed);
                auto waitStart = std::chrono::steady_clock::now();
                // (2026-12-10, docs/core1-wait-plan.md P4') A short spin before sleeping. The game publishes a command
                // block every few hundred microseconds of its frame and this thread has ~7 ms of idle per frame, so it
                // is usually asleep when a block arrives: the notify is a kernel wake, and the game thread's
                // GX2DrawDone then waits for a fence this thread has not reached yet (0.70 ms a frame, 100% of the game
                // thread's blocking wait). A bounded spin on the hint instruction avoids most of those wakes. It runs
                // only while the queue is empty (it can never delay work) and is short enough not to delay a due
                // present by more than tens of microseconds.
                {
                    lk.unlock();
                    for (int i = 0; i < kQueueSpinHints && !g_q_ready.load(std::memory_order_acquire); i++) {
#if defined(__aarch64__)
                        asm volatile("yield");
#elif defined(__x86_64__)
                        __builtin_ia32_pause();
#endif
                    }
                    lk.lock();
                }
#ifdef WWHD_VK_SMOOTH
                const gfxvk::frame_breakdown::Scope idlePart(gfxvk::frame_breakdown::Idle);  // (gfx/vulkan/frame_breakdown.h)
#endif
                const uint64_t idle = rprof::enabled() ? rprof::now_ns() : 0;
                // even frame delivery: a held frame is presented at its time while no commands come
                // (a timed wait wakes up to a millisecond late: it ends 0.3 ms early, the rest yields)
                for (int64_t due; g_q_queue.empty() && (due = render::present_due()) != 0;) {
                    const int64_t now = steady_ns();
                    if (now < due - 300'000) {
                        g_q_cv.wait_until(lk, std::chrono::steady_clock::time_point(std::chrono::nanoseconds(due - 300'000)));
                        continue;
                    }
                    if (now < due) {
                        lk.unlock();
                        std::this_thread::yield();
                        lk.lock();
                        continue;
                    }
                    lk.unlock();
                    {
                        std::lock_guard<std::recursive_mutex> ex(g_exec_mutex);
                        render::with_autorelease_pool([] { render::service_present(); });
                    }
                    lk.lock();
                }
                // the game waits at its swap for depth-peek answers: retire their copy now (depth_peek.h)
                while (g_q_queue.empty() && gfx::depth_peek::wanted()) {
                    lk.unlock();
                    {
                        std::lock_guard<std::recursive_mutex> ex(g_exec_mutex);
                        render::with_autorelease_pool([] { render::peek_retire(); });
                    }
                    lk.lock();
                    if (gfx::depth_peek::wanted()) g_q_cv.wait_for(lk, std::chrono::microseconds(200));
                }
                g_q_cv.wait(lk, [] { return !g_q_queue.empty() || gfx::depth_peek::wanted(); });
                if (g_q_queue.empty()) { lk.unlock(); continue; }  // woken for depth-peek answers: retire them
                if (idle) rprof::add_idle(rprof::now_ns() - idle);
                g_progress.idle.store(false, std::memory_order_relaxed);
                g_render_wait_ns.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               std::chrono::steady_clock::now() - waitStart).count()),
                                           std::memory_order_relaxed);
            }
            g_q_waiting = false;
            g_q_work.swap(g_q_queue);  // (the buffers to execute; the queue is empty again)
            g_q_ready.store(false, std::memory_order_release);  // (P4: nothing queued now)
        }
        {
            switchcache::drain_render_cleans();
            std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
            render::with_autorelease_pool([] {
                // buffer by buffer: a command never spans two buffers (the staging thread only hands over whole
                // commands), so executing them in order is the same stream as before
                for (std::vector<uint32>& b : g_q_work) execute(b.data(), (uint32)b.size());
#ifdef WWHD_NATIVE_DRAW
                native_draw::flush_mdi();  // (the chunk's collected multi-draw batch: nothing outside the commands records it)
                native_draw::flush_batch();  // (the chunk's collected shader-rewrite batch: nothing outside the commands records it)
                native_draw::j3ddesc::d1::foreign();  // (J3D described draws' run: every reader outside the commands sees it)
#endif
            });
        }
        {
            // hand the buffers back for reuse (bounded: more than a frame's worth would only keep memory)
            std::lock_guard<std::mutex> lk(g_q_mutex);
            for (std::vector<uint32>& b : g_q_work) {
                b.clear();
                if (g_q_free.size() < 16) {
                    g_q_free.push_back(std::move(b));
                }
            }
        }
        g_q_work.clear();
    }
}

// Staged commands (WWHD_GX2_STAGING, on unless =0). Every GX2 call of the game's main thread took the
// queue's mutex to append its command (tens of thousands a frame), and the vectors' cache lines
// moved between it and the render thread. The guest threads of emulated core 1 (the main thread and
// the game's Prepare Thread, the only ones that issue GX2 commands) now collect commands in a buffer
// of their own and hand them over in blocks: when the block is large, when the render thread has
// run out of work, at commands that wait for or present the GPU's work, and whenever the thread gives
// up its emulated core (threads.cpp core_release). Two threads of one core never run at once, so
// the commands keep the order they were issued in. Threads of other cores append directly as before.
namespace {
constexpr size_t kStageWords = 1024;
struct Staging {
    std::vector<uint32> words;
    int eligible = -1;  // -1: not decided yet
    size_t last = SIZE_MAX;  // the last staged command's header (round 45: register writes merge into it)
    uint32 staged = 0, merged = 0;  // (the [gx2] line's counts, added up when the block is handed over)
};
// Round 45. While the render thread waits for work, a block was handed over at every command: near Dragon Roost
// and the volcano (the render thread ~75% busy, ~55,000 commands a frame) that was a queue lock and often a kernel
// wake-up for nearly every GX2 call, on the main thread, which limits the frame rate there. An idle render thread
// now gets the block once it holds WWHD_GX2_IDLE_PUBLISH words (default 512; 0 = at once, as before), or at a
// flush, wait, fence or swap, or when the thread gives up its core.
const size_t g_idlePublishWords = [] {
    const char* e = getenv("WWHD_GX2_IDLE_PUBLISH");
    return e && *e ? size_t(strtoul(e, nullptr, 10)) : size_t(512);
}();
// Round 45: single-register writes (shader binds write 10-16 of them one at a time) merge into one OP_SET_REG_PAIRS
// command, and a write of the registers right after the previous OP_SET_REGS command's extends it
// (WWHD_GX2_COALESCE=0: every write its own command, as before)
const bool g_coalesce = [] {
    const char* e = getenv("WWHD_GX2_COALESCE");
    return !(e && *e == '0');
}();
std::atomic<uint64_t> g_publishes{0}, g_wakes{0}, g_staged{0}, g_merged{0}, g_recorded{0};
#ifdef __SWITCH__
// (2026-12-16) one Staging per issuing host thread, found through thread_identity() (one mrs) instead of a
// thread_local (a soft-TLS call per GX2 command). The slot belongs to its thread and is released at exit.
struct alignas(64) StagingSlot {
    std::atomic<uintptr_t> owner{0};
    Staging s;
};
constexpr int kMaxStagingSlots = 64;
static StagingSlot g_staging_slots[kMaxStagingSlots];
struct StagingHint {
    std::atomic<uintptr_t> id{0};
    std::atomic<Staging*> slot{nullptr};
};
static StagingHint g_staging_hints[64];
static inline int staging_hash(uintptr_t id) { return int((id >> 4) & 63); }
static Staging* find_staging() {
    const uintptr_t id = self_id();
    StagingHint& h = g_staging_hints[staging_hash(id)];
    return h.id.load(std::memory_order_relaxed) == id ? h.slot.load(std::memory_order_relaxed) : nullptr;
}
static Staging* get_staging() {
    const uintptr_t id = self_id();
    StagingHint& h = g_staging_hints[staging_hash(id)];
    if (h.id.load(std::memory_order_relaxed) == id) return h.slot.load(std::memory_order_relaxed);
    for (int i = 0; i < kMaxStagingSlots; i++) {
        uintptr_t owner = g_staging_slots[i].owner.load(std::memory_order_relaxed);
        if (owner == id || (owner == 0 && g_staging_slots[i].owner.compare_exchange_strong(owner, id))) {
            h.slot.store(&g_staging_slots[i].s, std::memory_order_relaxed);
            h.id.store(id, std::memory_order_relaxed);
            return &g_staging_slots[i].s;
        }
    }
    return nullptr;
}
static void release_staging() {
    const uintptr_t id = self_id();
    StagingHint& h = g_staging_hints[staging_hash(id)];
    if (h.id.load(std::memory_order_relaxed) == id) {
        h.slot.store(nullptr, std::memory_order_relaxed);
        h.id.store(0, std::memory_order_relaxed);
    }
    for (auto& slot : g_staging_slots)
        if (slot.owner.load(std::memory_order_relaxed) == id) {
            slot.s = Staging{};
            slot.owner.store(0, std::memory_order_relaxed);
        }
}
#else
static thread_local Staging t_stage;
static Staging* find_staging() { return &t_stage; }
static Staging* get_staging() { return &t_stage; }
#endif
bool staging_on() {
    static const bool on = [] {
        const char* e = getenv("WWHD_GX2_STAGING");
        return !(e && *e == '0');
    }();
    return on;
}
}  // namespace

// (R4) native JPA particle batch: a run of particle draws recorded as one compact command (gx2_fast.h API,
// hooks_jpa.cpp emits it, draw.cpp renders it). A thread's committed records stay in `words` until the next other
// command (emit/emit_host), the end of the display list, a staging hand-over, or the thread leaving its core; the
// pending particle record is filled by the apply hook (bind_previous_uniform_block) between begin and end.
namespace {
constexpr uint32_t kJpaRecordWords = 16;
constexpr uint32_t kJpaMaxRecords = 8;
#if defined(__SWITCH__) && defined(WWHD_HAS_DEKO3D) && !defined(WWHD_HAS_VULKAN) && !defined(WWHD_DECOMP_FAST) && !defined(WWHD_NATIVE_DRAW)
#define WWHD_JPA_BATCH_ON 1
#else
#define WWHD_JPA_BATCH_ON 0
#endif
#if WWHD_JPA_BATCH_ON
struct JpaBatchState {
    bool active = false, pending = false, flushing = false;
    uint32_t rec[kJpaRecordWords] = {};
    uint32_t args[6] = {};
    uint32_t words[7 + kJpaMaxRecords * kJpaRecordWords] = {};
    uint32_t n = 0, records = 0;
};
static thread_local JpaBatchState t_jpa;
std::atomic<uint64_t> g_jpaBatches{0}, g_jpaRecords{0};
// non-zero while any thread has committed records waiting in its `words`; emit checks this without a TLS access
std::atomic<uint32_t> g_jpaPending{0};
#endif

static void flush_jpa_batch_impl() {
#if WWHD_JPA_BATCH_ON
    JpaBatchState& b = t_jpa;
    if (b.flushing || !b.n) return;
    b.flushing = true;
    emit(OP_JPA_BATCH, b.words, b.n);
    b.flushing = false;
    b.n = b.records = 0;
    g_jpaPending.fetch_sub(1, std::memory_order_relaxed);
#endif
}
}  // namespace
bool jpa_batch_supported() {
#if WWHD_JPA_BATCH_ON
    static const bool on = [] {
        const char* e = getenv("WWHD_DK_JPA_BATCH");
        return !(e && *e == '0');
    }();
    return on && !forward::g_check && !run_census::on();
#else
    return false;
#endif
}
bool jpa_batch_active() {
#if WWHD_JPA_BATCH_ON
    return t_jpa.active;
#else
    return false;
#endif
}
void jpa_batch_begin() {
#if WWHD_JPA_BATCH_ON
    JpaBatchState& b = t_jpa;
    if (!jpa_batch_supported()) return;
    b.rec[0] = 0;
    b.active = b.pending = true;
#endif
}
void jpa_batch_add_uniform_block(int stage, uint32_t location, uint32_t size, uint32_t data) {
#if WWHD_JPA_BATCH_ON
    JpaBatchState& b = t_jpa;
    if (!b.pending) return;
    uint32_t* r = b.rec;
    if (stage == 0) {  // pixel
        r[0] |= 1u;
        r[1] = location; r[2] = size; r[3] = data;
    } else if (stage == 1) {  // vertex
        r[0] |= 2u;
        r[4] = location; r[5] = size; r[6] = data;
    } else if (stage == 2) {  // geometry
        r[0] |= 4u;
        r[7] = location; r[8] = size; r[9] = data;
    }
#endif
}
void jpa_batch_set_attrib(uint32_t index, uint32_t data, uint32_t size, uint32_t stride) {
#if WWHD_JPA_BATCH_ON
    JpaBatchState& b = t_jpa;
    if (!b.pending) return;
    b.rec[0] |= 8u;
    b.rec[10] = index; b.rec[11] = data; b.rec[12] = size; b.rec[13] = stride;
#endif
}
void jpa_batch_clear_attrib() {
#if WWHD_JPA_BATCH_ON
    if (t_jpa.pending) t_jpa.rec[0] &= ~8u;
#endif
}
void jpa_batch_set_fetch(uint32_t w0, uint32_t w1) {
#if WWHD_JPA_BATCH_ON
    if (!t_jpa.pending) return;
    t_jpa.rec[0] |= 16u;
    t_jpa.rec[14] = w0; t_jpa.rec[15] = w1;
#endif
}
void jpa_batch_clear_fetch() {
#if WWHD_JPA_BATCH_ON
    if (t_jpa.pending) t_jpa.rec[0] &= ~16u;
#endif
}
void jpa_batch_commit(uint32_t prim, uint32_t count, uint32_t indexType, uint32_t indexAddr, uint32_t baseVertex,
                      uint32_t instances) {
#if WWHD_JPA_BATCH_ON
    JpaBatchState& b = t_jpa;
    if (!b.pending) return;
    const uint32_t args[6] = {prim, count, indexType, indexAddr, baseVertex, instances};
    if (b.n) {
        bool same = true;
        for (int i = 0; i < 6; i++) if (b.args[i] != args[i]) { same = false; break; }
        if (!same || b.records >= kJpaMaxRecords) flush_jpa_batch_impl();
    }
    if (!b.n) {
        g_jpaPending.fetch_add(1, std::memory_order_relaxed);
        for (int i = 0; i < 6; i++) { b.args[i] = args[i]; b.words[1 + i] = args[i]; }
        b.n = 7;
        b.records = 0;
        g_jpaBatches.fetch_add(1, std::memory_order_relaxed);
    }
    std::memcpy(&b.words[b.n], b.rec, sizeof b.rec);
    b.n += kJpaRecordWords;
    b.records++;
    b.words[0] = b.records;
    g_jpaRecords.fetch_add(1, std::memory_order_relaxed);
#endif
}
void jpa_batch_end() {
#if WWHD_JPA_BATCH_ON
    t_jpa.pending = false;
    t_jpa.active = false;
#endif
}
void jpa_batch_stats_take(uint64_t& batches, uint64_t& records) {
#if WWHD_JPA_BATCH_ON
    batches = g_jpaBatches.exchange(0, std::memory_order_relaxed);
    records = g_jpaRecords.exchange(0, std::memory_order_relaxed);
#else
    batches = records = 0;
#endif
}

// (R4) render thread: apply one OP_JPA_BATCH record's writes. Uniform blocks use apply_regs_now's 7-word
// PS/VS/GS paths; a vertex attribute buffer has the same bookkeeping the general path gives its words (the
// continuation rebinds the moved streams).
static void apply_jpa_attrib(uint32_t index, uint32_t data, uint32_t size, uint32_t stride) {
    if (index >= 16) return;
    const uint32_t first = mmSQ_VTX_ATTRIBUTE_BLOCK_START + index * 7;
    const uint32_t w[7] = {data, size - 1u, (stride & 0xFFFFu) << 11, 0, 0, 0, 0xC0000000u};
    ensure_reg_tables();
    g_register_blocks.touch(first, 7);
    uint32_t* const d = &g_regs[first];
    bool changed = false;
    for (uint32_t i = 0; i < 7; i++) if (d[i] != w[i]) { changed = true; break; }
    if (!changed) { shadow_mark(first, 7); return; }
    // What apply_regs_now's deko3d branch does for a moved vertex buffer: state broken, stream marked for rebind.
    draw_batch::state_broken() = true;
    draw_batch::vs_buffers_changed() |= 1u << index;
    for (uint32_t i = 0; i < 7; i++) d[i] = w[i];
    shadow_mark(first, 7);
}
static void apply_jpa_fetch(uint32_t w0, uint32_t w1) {
    const uint32_t first = mmSQ_PGM_START_FS;
    ensure_reg_tables();
    g_register_blocks.touch(first, 2);
    const uint32_t old0 = g_regs[first], old1 = g_regs[first + 1];
    if (old0 == w0 && old1 == w1) { shadow_mark(first, 2); return; }
    draw_batch::state_broken() = true;
    // Each JPA particle pool carries its own identical fetch-shader program at a different address; the register
    // address changes, the program bytes the renderer decodes do not. Only a content change ends the continuation.
    bool sameBytes = false;
    if (old0 && w0) {
        const uint64_t oldAddr = uint64_t(old0) << 8, newAddr = uint64_t(w0) << 8;
        const uint64_t oldSize = uint64_t(old1) << 3, newSize = uint64_t(w1) << 3;
        if (oldSize == newSize && oldSize && oldSize <= 0x1000 && oldAddr >= 0x10000000ull && newAddr >= 0x10000000ull &&
            oldAddr + oldSize <= 0x50000000ull && newAddr + newSize <= 0x50000000ull)
            sameBytes = std::memcmp(mem::ptr(uint32_t(oldAddr)), mem::ptr(uint32_t(newAddr)), size_t(oldSize)) == 0;
    }
    if (!sameBytes) draw_batch::fs_changed() = true;
    g_regs[first] = w0;
    g_regs[first + 1] = w1;
    shadow_mark(first, 2);
}
void apply_jpa_particle_record(const uint32_t* r) {
    const uint32_t flags = r[0];
    uint32_t w[7];
    auto block = [&](uint32_t base, uint32_t loc, uint32_t size, uint32_t data) {
        if (loc >= 16) return;
        const uint32_t v[7] = {data, size - 1u, 0, 1, 0, 0, 0xC0000000u};
        std::memcpy(w, v, sizeof w);
        apply_regs_now(base + loc * 7, w, 7);
    };
    if (flags & 1u) block(mmSQ_PS_UNIFORM_BLOCK_START, r[1], r[2], r[3]);
    if (flags & 2u) block(mmSQ_VTX_UNIFORM_BLOCK_START, r[4], r[5], r[6]);
    if (flags & 4u) block(mmSQ_GS_UNIFORM_BLOCK_START, r[7], r[8], r[9]);
    if (flags & 8u) apply_jpa_attrib(r[10], r[11], r[12], r[13]);
    if (flags & 16u) apply_jpa_fetch(r[14], r[15]);
}

static void publish_staged(Staging& s) {
    if (s.words.empty()) return;
    {
        std::lock_guard<std::mutex> lk(g_q_mutex);
        // (2026-12-09, docs/submission-pipeline-design.md D1) the block itself goes to the queue: no copy of its
        // words, and the mutex is not held for a memcpy of the whole block any more. The thread takes a recycled
        // buffer back (or a fresh one) for the next block.
        g_q_queue.push_back(std::move(s.words));
        s.words = take_buffer();
        g_q_ready.store(true, std::memory_order_release);  // (P4': the render thread's spin sees it without the mutex)
        g_publishes.fetch_add(1, std::memory_order_relaxed);
        g_staged.fetch_add(s.staged, std::memory_order_relaxed);
        g_merged.fetch_add(s.merged, std::memory_order_relaxed);
        if (g_q_waiting) {
            g_q_cv.notify_one();
            g_wakes.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // a block is filled up to kStageWords and published, so this buffer never grows while it is being filled (the
    // reserve is here, outside the queue's mutex, and the buffer keeps it for as long as it lives)
    if (s.words.capacity() < kStageReserve) s.words.reserve(kStageReserve);
    s.last = SIZE_MAX;
    s.staged = s.merged = 0;
}

void publish_staged() {
    flush_jpa_batch_impl();
    if (Staging* s = find_staging()) publish_staged(*s);
}

void thread_exit_cleanup() {
    publish_staged();
#ifdef __SWITCH__
    release_staging();
    const uintptr_t id = self_id();
    rec_hint_forget(id);
    for (int i = 0; i < kMaxRecorders; i++)
        if (g_rec_owner[i].load(std::memory_order_relaxed) == id) {
            g_recs[i] = Recording{};
            g_rec_owner[i].store(0, std::memory_order_release);
            g_recording--;
        }
#endif
}

// (the command-stream figures of the 5 s [gx2] line: hand-overs to the render thread, kernel wake-ups among them,
// commands staged, register writes merged into an earlier command)
void staging_stats(uint64_t& publishes, uint64_t& wakes, uint64_t& staged, uint64_t& merged, uint64_t& recorded) {
    recorded = g_recorded.exchange(0, std::memory_order_relaxed);
    publishes = g_publishes.exchange(0, std::memory_order_relaxed);
    wakes = g_wakes.exchange(0, std::memory_order_relaxed);
    staged = g_staged.exchange(0, std::memory_order_relaxed);
    merged = g_merged.exchange(0, std::memory_order_relaxed);
}

// a register write into the staging buffer: merged into the last command where it can be (round 45)
// (2026-12-09) The header is never held as a reference across an insert/push_back: those can reallocate the buffer,
// and writing the header through a pointer into the freed one corrupted the heap (it crashed on the console once the
// staging buffer stopped being a per-thread vector reserved for ever - see publish_staged and the ownership queue).
static bool stage_regs(Staging& s, uint32 first, const uint32* values, uint32 count) {
    if (!g_coalesce || s.last == SIZE_MAX || s.last >= s.words.size()) return false;
    const uint32 hdr = s.words[s.last];
    const uint32 lastOp = hdr & 0xFF, lastN = hdr >> 8;
    if (lastOp == OP_SET_REGS && lastN >= 1 && s.last + 1 < s.words.size() &&
        s.words[s.last + 1] + (lastN - 1) == first && lastN + count < (1u << 24)) {
        s.words.insert(s.words.end(), values, values + count);  // the next registers: one longer write
        s.words[s.last] = OP_SET_REGS | ((lastN + count) << 8);
        s.merged++;
        return true;
    }
    if (count == 1 && lastOp == OP_SET_REG_PAIRS && lastN + 2 < (1u << 24)) {
        s.words.push_back(first);
        s.words.push_back(values[0]);
        s.words[s.last] = OP_SET_REG_PAIRS | ((lastN + 2) << 8);
        s.merged++;
        return true;
    }
    if (count == 1 && lastOp != OP_SET_REG_PAIRS) {  // a single write starts a pairs command (the next ones join it)
        s.last = s.words.size();
        s.words.push_back(OP_SET_REG_PAIRS | (2u << 8));
        s.words.push_back(first);
        s.words.push_back(values[0]);
        return true;
    }
    return false;
}

static void start_render_thread() {
    static std::once_flag once;
    static std::atomic<bool> started{false};
    if (__builtin_expect(started.load(std::memory_order_acquire), 1)) return;
    std::call_once(once, [] {
        host::start_thread([] { exception_report::boundary("GX2 render thread", render_thread_main); }, 8 << 20);
        started.store(true, std::memory_order_release);
    });
}
static void enqueue(Op op, const uint32* payload, uint32 n) {
#ifdef WWHD_DECOMP_FAST
    if (cheapib::drop_op(op)) return;
    ib_census::top(op, payload, n, ib_readable);
#endif
    start_render_thread();
    Staging* sp = get_staging();
    if (sp) {
        Staging& s = *sp;
        if (s.eligible < 0) {
            s.eligible = staging_on() && threads::current_core() == 1;
            if (s.eligible) s.words.reserve(kStageWords + 1024);
        }
        if (s.eligible) {
            s.staged++;
            if (!(op == OP_SET_REGS && n >= 2 && stage_regs(s, payload[0], payload + 1, n - 1))) {
                s.last = s.words.size();
                s.words.push_back(op | (n << 8));
                const size_t at = s.words.size();  // (worklog S7) resize+copy beats range-insert's checks per command
                s.words.resize(at + n);
                for (uint32 i = 0; i < n; i++) s.words[at + i] = payload[i];
            }
            if (s.words.size() >= kStageWords || (op >= OP_FLUSH && op <= OP_FENCE) ||
                (g_progress.idle.load(std::memory_order_relaxed) && s.words.size() >= g_idlePublishWords))
                publish_staged(s);
            return;
        }
        publish_staged(s);  // (a thread that stages never gets here)
    }
    std::lock_guard<std::mutex> lk(g_q_mutex);
    // a command of a thread that does not stage (not the game's main thread): into the queue's last buffer, which
    // keeps the order - or a recycled buffer when the queue is empty (the render thread has already taken the rest)
    if (g_q_queue.empty()) g_q_queue.push_back(take_buffer());
    std::vector<uint32>& b = g_q_queue.back();
    b.push_back(op | (n << 8));
    const size_t at = b.size();  // (worklog S7)
    b.resize(at + n);
    for (uint32 i = 0; i < n; i++) b[at + i] = payload[i];
    g_q_ready.store(true, std::memory_order_release);  // (P4: the render thread's spin sees it without the mutex)
    if (g_q_waiting) g_q_cv.notify_one();
}


// block the game thread until the render thread has executed everything queued so far
static std::atomic<uint64_t> g_sync_wait_ns{0}, g_syncs{0};
uint64_t game_sync_wait_ns() { return g_sync_wait_ns.load(std::memory_order_relaxed); }
uint64_t game_syncs() { return g_syncs.load(std::memory_order_relaxed); }
// debug: WWHD_SYNC_STATS=1 logs, every 5 s, how often each caller waited for the render thread to
// catch up (render_sync) and for how long
enum SyncSite { kSyncShutdown, kSyncFlip, kSyncDrawDone, kSyncVsyncUncapped, kSyncVsyncFlip, kSyncSaveState, kSyncCopySurface, kSyncSites };
static void sync_stat(int site, std::chrono::steady_clock::duration waited) {
    static const bool on = getenv("WWHD_SYNC_STATS") != nullptr;
    if (!on) return;
    static std::mutex mu;
    static uint64_t count[kSyncSites], ns[kSyncSites];
    static auto t0 = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(mu);
    count[site]++;
    ns[site] += std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count();
    const auto now = std::chrono::steady_clock::now();
    if (now - t0 < std::chrono::seconds(5)) return;
    const double secs = std::chrono::duration<double>(now - t0).count();
    static const char* names[kSyncSites] = {"shutdown", "flip", "DrawDone", "vsync-uncapped", "vsync-flip", "savestate", "CopySurface"};
    char buf[400];
    int k = snprintf(buf, sizeof buf, "[gx2] render_sync per second:");
    for (int i = 0; i < kSyncSites; i++)
        if (count[i]) k += snprintf(buf + k, sizeof buf - k, " %s %.1f x %.2f ms", names[i], count[i] / secs, ns[i] / 1e6 / count[i]);
    LOG("%s", buf);
    memset(count, 0, sizeof count); memset(ns, 0, sizeof ns);
    t0 = now;
}
static void render_sync(int site = kSyncShutdown) {
    if (!g_render_thread) return;
    if (g_jpaPending.load(std::memory_order_relaxed)) flush_jpa_batch_impl();
    struct Timed {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        ~Timed() {
            g_sync_wait_ns.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - start).count()),
                                     std::memory_order_relaxed);
            g_syncs.fetch_add(1, std::memory_order_relaxed);
        }
    } timed;
    const auto started = std::chrono::steady_clock::now();
    struct Done {
        int site;
        std::chrono::steady_clock::time_point t;
        ~Done() {
            const auto waited = std::chrono::steady_clock::now() - t;
            const uint64_t waitedNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count());
            sync_stat(site, waited);
            fprof::add(fprof::kMainWait, waitedNs);  // (frame_profile.h)
#ifdef WWHD_VK_SMOOTH
            if (gfxvk::frame_breakdown::enabled()) {  // (gfx/vulkan/frame_breakdown.h)
                const auto end = std::chrono::steady_clock::now();
                gfxvk::frame_breakdown::game_wait(site, int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>((end - waited).time_since_epoch()).count()),
                                                  int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(end.time_since_epoch()).count()));
            }
#endif
            if (rprof::enabled())
                rprof::add_sync(site == kSyncDrawDone ? rprof::kSyncDrawDone : site == kSyncCopySurface ? rprof::kSyncCopySurface
                                : site == kSyncFlip || site == kSyncVsyncFlip ? rprof::kSyncFlip : rprof::kSyncOther,
                                waitedNs);
        }
    } done{site, started};
    uint64_t id;
    {
        std::lock_guard<std::mutex> lk(g_q_mutex);
        id = ++g_fence_issued;
    }
    uint32 w = (uint32)id;
    enqueue(OP_FENCE, &w, 1);
    std::unique_lock<std::mutex> lk(g_q_mutex);
    g_q_done_cv.wait(lk, [&] { return g_fence_done >= id; });
}
#ifdef WWHD_DECOMP_FAST
// drawoff (drawoff/drawoff.h): render_sync in two halves, the fence now and the wait later (as a DrawDone wait)
uint64_t drawoff_fence() {
    if (!g_render_thread) return 0;
    uint64_t id;
    {
        std::lock_guard<std::mutex> lk(g_q_mutex);
        id = ++g_fence_issued;
    }
    uint32 w = (uint32)id;
    enqueue(OP_FENCE, &w, 1);
    return id;
}
bool drawoff_fence_done(uint64_t id) {
    std::lock_guard<std::mutex> lk(g_q_mutex);
    return g_fence_done >= id;
}
void drawoff_wait(uint64_t id) {
    if (!g_render_thread || !id) return;
    BlockingScope b;
    const auto t = std::chrono::steady_clock::now();
    {
        std::unique_lock<std::mutex> lk(g_q_mutex);
        g_q_done_cv.wait(lk, [&] { return g_fence_done >= id; });
    }
    const auto waited = std::chrono::steady_clock::now() - t;
    const uint64_t waitedNs = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(waited).count());
    sync_stat(kSyncDrawDone, waited);
    fprof::add(fprof::kMainWait, waitedNs);
    #ifdef WWHD_VK_SMOOTH
    if (gfxvk::frame_breakdown::enabled()) {  // (gfx/vulkan/frame_breakdown.h)
        const auto end = std::chrono::steady_clock::now();
        gfxvk::frame_breakdown::game_wait(kSyncDrawDone, int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>((end - waited).time_since_epoch()).count()),
                                          int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(end.time_since_epoch()).count()));
    }
#endif
    if (rprof::enabled()) rprof::add_sync(rprof::kSyncDrawDone, waitedNs);
}
#endif

std::string (*g_draw_context_provider)() = nullptr;
static std::mutex g_draw_context_mutex;
static std::vector<std::string> g_draw_context_texts{"-"};
static std::unordered_map<std::string, uint32_t> g_draw_context_ids;
static std::atomic<uint32_t> g_draw_context{0};
std::string current_draw_context() {
    std::lock_guard<std::mutex> lk(g_draw_context_mutex);
    const uint32_t id = g_draw_context.load(std::memory_order_relaxed);
    return id < g_draw_context_texts.size() ? g_draw_context_texts[id] : "-";
}
// (this fork) emit's debug draw context (WWHD_VK_PIPELINE_WHO), out of its hot path
[[maybe_unused]] static __attribute__((noinline, cold)) void describe_draw_context(Op op) {
    static thread_local bool describing = false;
    if (describing || !(op == OP_DRAW || op == OP_DRAW_INDEXED || op == OP_CALL) || (recording() && recording()->start))
        return;
    describing = true;
    const std::string text = g_draw_context_provider();
    uint32 id;
    {
        std::lock_guard<std::mutex> lk(g_draw_context_mutex);
        auto [it, fresh] = g_draw_context_ids.try_emplace(text, uint32_t(g_draw_context_texts.size()));
        if (fresh) g_draw_context_texts.push_back(text);
        id = it->second;
    }
    emit(OP_DEBUG_CONTEXT, &id, 1);
    describing = false;
}
void emit(Op op, const uint32* payload, uint32 n) {
    // A zero-word command (OP_HUD_MARK) has no payload. memcpy and vector::insert still require a valid
    // range: null+0 is undefined and can fault in libc/libstdc++ builds.
    static const uint32 no_payload = 0;
    if (n == 0) payload = &no_payload;
    if (op != OP_JPA_BATCH && g_jpaPending.load(std::memory_order_relaxed)) flush_jpa_batch_impl();
#ifdef WWHD_NATIVE_DRAW
    // a J3D description being defined (native_j3d_desc.h): the bind callees' commands are captured, never emitted
    if (native_draw::j3ddesc::t_capturing && native_draw::j3ddesc::capture(op, payload, n)) return;
#endif
    // (this fork) the debug draw context (WWHD_VK_PIPELINE_WHO) in a cold function: here only the provider's null
    // check (the thread_local it reads is a call on the Switch, at every command)
#ifndef __SWITCH__  // (this fork) a debug of the Vulkan backend (dsweep.cpp): no load at every command on the Switch
    if (__builtin_expect(g_draw_context_provider != nullptr, 0)) describe_draw_context(op);
#endif
    if (Recording* rec = recording(); rec && rec->start) {
        rec->recorded++;
        // (this fork, round 45) a register write merged into the list's last command, as in the staging buffer: most
        // of the game's commands come from display lists (~44,000 executed a frame at Outset for ~85 staged calls)
        if (g_coalesce && op == OP_SET_REGS && n >= 2 && rec->last) {
            uint32* hdr = (uint32*)mem::ptr(rec->last);
            const uint32 lastOp = *hdr & 0xFF, lastN = *hdr >> 8, count = n - 1;
            if (lastOp == OP_SET_REGS && lastN >= 1 && hdr[1] + (lastN - 1) == payload[0] &&
                rec->pos + 4 * count <= rec->end && lastN + count < (1u << 24)) {
                memcpy(mem::ptr(rec->pos), payload + 1, count * 4);  // the next registers: one longer write
                rec->pos += 4 * count;
                *hdr = OP_SET_REGS | ((lastN + count) << 8);
                rec->merged++;
                return;
            }
            if (count == 1 && lastOp == OP_SET_REG_PAIRS && rec->pos + 8 <= rec->end && lastN + 2 < (1u << 24)) {
                uint32* w = (uint32*)mem::ptr(rec->pos);
                w[0] = payload[0];
                w[1] = payload[1];
                rec->pos += 8;
                *hdr = OP_SET_REG_PAIRS | ((lastN + 2) << 8);
                rec->merged++;
                return;
            }
            if (count == 1) op = OP_SET_REG_PAIRS;  // (same words: the next single writes can join it)
        }
        uint32 bytes = 4 * (n + 1);
        if (rec->end < rec->start || !valid_list_buffer(rec->start, rec->end - rec->start) ||
            rec->pos < rec->start || rec->pos > rec->end || bytes > rec->end - rec->pos) {
            record_overflow(rec, bytes);
            return;
        }
        uint32* w = (uint32*)mem::ptr(rec->pos);
        w[0] = op | (n << 8);
        if (n <= 8) {  // (worklog S7) most commands carry a few words: stores beat a memcpy call per command
            for (uint32 i = 0; i < n; i++) w[1 + i] = payload[i];
        } else
            memcpy(w + 1, payload, n * 4);
        rec->last = rec->pos;  // (this fork)
        rec->pos += bytes;
#ifdef WWHD_DECOMP_FAST
        if (cheapib::on()) cheapib::note_recorded(bytes);
#endif
        return;
    }
    if (g_render_thread) {
        enqueue(op, payload, n);
        return;
    }
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    host::with_autorelease_pool([&] { execute_one(op, payload, n); });
}

// host-only commands never go into display lists
static void emit_host(Op op, std::initializer_list<uint32> payload) {
    if (g_jpaPending.load(std::memory_order_relaxed)) flush_jpa_batch_impl();
    if (g_render_thread) {
        enqueue(op, payload.begin(), (uint32)payload.size());
        return;
    }
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    host::with_autorelease_pool([&] { execute_one(op, payload.begin(), (uint32)payload.size()); });
}

// (frame_profile.h) the pass tag: host-only, so it keeps the order it was written in even while a display

#ifdef WWHD_DECOMP_FAST
// cheapib stage 2 (game thread, top level): a replayed pass's vertex writes, in order with its calls
void cheapib_vtx_emit(void* writes) {
    emit_host(OP_CHEAPIB_VTX, {uint32(uintptr_t(writes)), uint32(uint64_t(uintptr_t(writes)) >> 32)});
}
#endif

// 60 fps (generated, framegen.h): the camera of the frame being drawn, host-only (also while a display
// list is being recorded: the camera belongs to the frame, not to the list). Never called while off.
void framegen_camera(const uint32* words, uint32 n) {
    if (g_jpaPending.load(std::memory_order_relaxed)) flush_jpa_batch_impl();
    if (g_render_thread) {
        enqueue(OP_FRAMEGEN_CAMERA, words, n);
        return;
    }
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    host::with_autorelease_pool([&] { execute_one(OP_FRAMEGEN_CAMERA, words, n); });
}

#ifdef WWHD_HAS_VULKAN
static gfxvk::BackgroundCheckpoint& background_cache_checkpoint() {
    static gfxvk::BackgroundCheckpoint worker([] {
        host::set_thread_name("Vulkan cache save");
        // If a periodic write was already in flight, wait outside execution
        // and take a second snapshot for any newer revision before returning.
        for (int pass = 0; pass < 2; ++pass) {
            std::function<void()> wait;
            {
                std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
                host::with_autorelease_pool([&] { wait = gfxvk::background_renderer_caches(); });
            }
            if (wait) wait();
        }
    });
    return worker;
}
void request_background_vulkan_cache_checkpoint() {
    // SDL can send lifecycle events while main-thread Vulkan initialization is still running.
    // Do not create the saver or inspect renderer/cache objects until publication completes.
    if (!gfxvk::background_renderer_caches_ready()) return;
    background_cache_checkpoint().request();
}
#ifdef __ANDROID__
void quiesce_quest_presentation() {
    if (!gfxvk::background_renderer_caches_ready()) return;
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    gfxvk::wait_idle();
}
#endif
void checkpoint_present_observer() {
    if (!present_observer::enabled()) return;
    render_sync();
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    host::with_autorelease_pool([] { gfxvk::flush_present_observer(); });
}
void checkpoint_vulkan_caches() {
    render_sync();
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    host::with_autorelease_pool([] { gfxvk::save_renderer_caches(); });
}
void shutdown_vulkan_caches() {
    // The background saver may be waiting for g_exec_mutex. Join before locking.
    gfxvk::disable_background_renderer_caches();
    background_cache_checkpoint().stop();
    render_sync();
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    host::with_autorelease_pool([] { gfxvk::shutdown_renderer_caches(); });
}
#endif

void set_regs(uint32 first, const uint32* values, uint32 count) {
    if (!count) return;
#ifdef WWHD_NATIVE_DRAW
    // a J3D description being defined (native_j3d_desc.h): register writes are captured as emit's commands are
    if (native_draw::j3ddesc::t_capturing && native_draw::j3ddesc::capture_regs(first, values, count)) return;
#endif
    // (this fork) through emit: a recorded write can merge into the list's last command and a staged one into the
    // staging buffer's (round 45); most writes: up to 64 registers on the stack
    const uint32 n = count + 1;
    uint32 small[1 + 64];
    if (count <= 64) {
        small[0] = first;
        memcpy(&small[1], values, count * 4);
        emit(OP_SET_REGS, small, n);
        return;
    }
    std::vector<uint32> buf(n);
    buf[0] = first;
    memcpy(&buf[1], values, count * 4);
    emit(OP_SET_REGS, buf.data(), n);
}
void set_reg(uint32 reg, uint32 value) { emit(OP_SET_REGS, {reg, value}); }

void execute(const uint32* words, uint32 count) {
    uint32 i = 0;
    uint64_t executed = 0;
    while (i < count) {
        uint32 hdr = words[i];
        Op op = (Op)(hdr & 0xFF);
        uint32 n = hdr >> 8;
#ifdef WWHD_NATIVE_DRAW
        if ((op >= OP_COUNT && op != OP_PACKET_DEFINE && op != OP_PACKET_DRAW && op != OP_J3D_SHAPE &&
             (op < OP_PASS_BEGIN || op > OP_PASS_VIEWPORT) && op != OP_J3D_DESC_DRAW
#ifdef WWHD_DECOMP_FAST
             && op != OP_CHEAPIB_VTX
#endif
             ) ||
            i + 1 + n > count) {
#else
        if (op >= OP_COUNT || i + 1 + n > count) {
#endif
            LOG("[gx2] corrupt display list command %08X", hdr);
            return;
        }
        g_progress.op.store(op, std::memory_order_relaxed);
        // register writes (~80% of the commands) straight to apply_regs: no dispatch through execute_one and
        // execute_op unless the profiler counts them (round 43). A draw run still has to see them (draw_runs.h:
        // otherwise a held run is never broken by the state change and its pieces draw with the next draw's state).
        if (op == OP_SET_REGS && n && !rprof::enabled()) {
            if (draw_runs::intercept_regs()) draw_runs::before_op(op, &words[i + 1], n);
            apply_regs(words[i + 1], &words[i + 2], n - 1);
        } else if (op == OP_SET_REG_PAIRS && !rprof::enabled()) {
            if (draw_runs::intercept_regs()) draw_runs::before_op(op, &words[i + 1], n);
            for (uint32 k = 0; k + 1 < n; k += 2) apply_regs(words[i + 1 + k], &words[i + 2 + k], 1);
        } else if (op == OP_JPA_BATCH && !rprof::enabled()) {
            render::jpa_batch(&words[i + 1], n);
        } else execute_one(op, &words[i + 1], n);
        i += 1 + n;
        executed++;
    }
    // (once per batch: the watchdog only needs to see progress; op is left at the last command, 0xFF after)
    g_progress.op.store(0xFF, std::memory_order_relaxed);
    g_progress.commands.store(g_progress.commands.load(std::memory_order_relaxed) + executed, std::memory_order_relaxed);
}

static void set_context(uint32 ctx) {
    shadow_flush();  // the outgoing context's shadow gets what was written to the registers
    if (!ctx) {
        g_shadow = nullptr;
        g_shadowExact = true;
        return;
    }
    auto it = g_contexts.find(ctx);
    if (it == g_contexts.end()) {
        g_shadow = nullptr;
        g_shadowExact = true;
        return;
    }
    g_shadow = it->second.data();
#ifdef WWHD_DECOMP_FAST
    CHEAPIB_B1_ALU_WRITTEN(mmSQ_ALU_CONSTANT0_0, 0x1000)  // (cheapib b1: a context load may restore any of them)
#endif
    // Draw writes primitive type without updating the context shadow.
    g_register_blocks.touch(uint32(REGADDR::VGT_PRIMITIVE_TYPE), 1);
    // (deko3d, 6.3) a context load writes the register file directly: whatever a continuation would have reused is gone
    draw_batch::state_broken() = true;
    draw_batch::immediate_broken() = true;
    ensure_reg_tables();
    if (g_register_blocks.restore(g_regs, g_shadow, [](uint32 reg, uint32 old, uint32 value) {
        return !(g_reg_class[reg] & kRcShaderIrrelevant) && g_key_bits.changed(reg, old, value);
    })) { ++g_shader_state_gen; ++g_shader_regs_gen; }
    shadow_clear_dirty();
    g_shadowExact = true;  // restore made g_regs equal this context's shadow
    note_full_state_change();
    bump_all_categories();  // (this fork) gx2.h RegCategory
    ++g_alu_bank_seq[0];
    ++g_alu_bank_seq[1];  // a context restore rewrote the register file (R2)
    rprof::g_reg_dirty |= 2;  // draw classifier: a context load counts as a full state change
}

constexpr uint32 kColorBufferWords = 0x9C / 4, kDepthBufferWords = 0xAC / 4, kSurfaceWords = 0x74 / 4;
// struct copies carried in a command, placed back in guest memory for the renderer (commands run
// one at a time, so a couple of fixed slots suffice)
static uint32 unpack_struct(const uint32* words, uint32 count, int slot) {
    static uint32 scratch = 0;
    if (!scratch) scratch = mem::host_alloc(2 * 0x100, 0x40);
    uint32 addr = scratch + slot * 0x100;
    memcpy(mem::ptr(addr), words, count * 4);
    return addr;
}

// Vulkan: GX2DrawDone queues the work instead of waiting for an idle device (the default on every
// platform since 2026-10-07; WWHD_VK_LAZY_DRAW_DONE=0 restores the full wait). The Metal renderer
// reads large vertex buffers straight from guest memory, so it keeps the real GPU wait.
static bool lazy_draw_done() {
    static const bool on = [] {
        const char* e = getenv("WWHD_VK_LAZY_DRAW_DONE");
        return render::vulkan() && (!e || atoi(e) != 0);
    }();
    return on;
}

static void execute_op(Op op, const uint32* p, uint32 n);
// every op is counted and (sampled) timed for the render-thread profiler (render_prof.h); display-list
// calls are not timed themselves: their ops are
static void execute_one(Op op, const uint32* p, uint32 n) {
#ifdef WWHD_DECOMP_FAST
    if (drawoff::g_census) drawoff::g_tag = op;  // (the census notes which command read a range)
#endif
    rprof::Op kind;
    // (draw_runs.h) OP_CALL has no register effect of its own (the nested commands are intercepted as they
    // execute); NOP and DEBUG_CONTEXT change nothing. Skipping the hook for them takes it off most commands.
    if (op != OP_CALL && op != OP_NOP && op != OP_DEBUG_CONTEXT && draw_runs::any_on() &&
        draw_runs::before_op(op, p, n))
        return;
#ifdef WWHD_HAS_DEKO3D
    // (deko3d, docs/grass-batching-o1-draw-time.md 6.3) A command that is neither a register write (apply_regs notes
    // what each one changed) nor a draw (the renderer compares its arguments, programs and block addresses) may change
    // what a draw does without a register showing it: the next draw cannot continue the last one. Run detection has no
    // other business in the command loop.
    if (!keeps_sequence(op))
        draw_batch::state_broken() = true, draw_batch::immediate_broken() = true, draw_batch::broke_reg() = 0x10000000u | uint32_t(op);
#endif
    if (run_census::on()) [[unlikely]] {  // (diagnostics: draw_run_census.h)
        if (op == OP_SET_REGS) { if (n && p[0] < kNumRegs && n - 1 <= kNumRegs - p[0]) run_census::regs(g_regs, p[0], p + 1, n - 1); }
        else if (op == OP_DRAW || op == OP_DRAW_INDEXED) run_census::draw(g_regs, op, p, n, op == OP_DRAW_INDEXED);
        else if (op == OP_SWAP) { run_census::other_op(false); run_census::frame_end(); }
#ifdef WWHD_NATIVE_DRAW
        else if (op == OP_PACKET_DRAW) run_census::other_op(true);
#endif
        else if (op != OP_NOP && op != OP_DEBUG_CONTEXT && op != OP_SUBMITTED_UNIFORMS && op != OP_CALL) run_census::other_op(false);
    }
#ifdef WWHD_NATIVE_DRAW
    // J3D described draws (native_j3d_desc_draw.h, mode 2): a command that may read or write registers ends the run
    // (its register effects settled first)
    if (op != OP_J3D_DESC_DRAW && op != OP_NOP && op != OP_DEBUG_CONTEXT && op != OP_SUBMITTED_UNIFORMS &&
        op != OP_INVALIDATE)
        native_draw::j3ddesc::d1::foreign();
    // a collected multi-draw or shader-rewrite batch is drawn before any other command but register writes and packet
    // definitions (define: when it changes the packet; register writes: the next instance's replayable check) and pass
    // descriptions (they record nothing: native_pass.h)
    if (op != OP_PACKET_DRAW && op != OP_PACKET_DEFINE && op != OP_SET_REGS && op != OP_NOP &&
        (op < OP_PASS_BEGIN || op > OP_PASS_VIEWPORT) &&
        (op != OP_J3D_DESC_DRAW || native_draw::j3ddesc::mode() != 1)) {  // (mode 1: a description, records nothing)
        if (native_draw::g_mdiPending) native_draw::flush_mdi();
        if (native_draw::g_batchPending) native_draw::flush_batch();
        // WWHD_VK_BATCH_AT_PASS_END: a deferred draw-batch submission, once no pass is open (never before the swap's)
        if (native_draw::g_batchSubmitPending) {
            if (op == OP_SWAP) native_draw::g_batchSubmitPending = false;
            else native_draw::batch_submit_point();
        }
    }
    // native_pass.h: every draw checked against the open pass description
    if ((op == OP_DRAW || op == OP_DRAW_INDEXED || (op == OP_PACKET_DRAW && n >= 2 && p[1] != native_draw::kNoDraw)) &&
        native_pass::on())
        native_pass::note_draw(g_regs);
    // shadow-slice instancing (native_draw/j3d_desc_depth_inst.h): collected depth draws are drawn before a command
    // that may touch or read their cascade
    if (native_draw::j3ddesc::depth::g_instPending) native_draw::j3ddesc::depth::inst_before_op(op, p, n, g_regs);
#endif
    switch (op) {
    case OP_DEBUG_CONTEXT: g_draw_context.store(n ? p[0] : 0, std::memory_order_relaxed); return;
    case OP_SUBMITTED_UNIFORMS:
#ifdef WWHD_DECOMP_FAST
        // drawoff c2 (drawoff/drawoff.h): words 2-3 the call's vertex copies; 5 words: a bind's copy outside lists
        if (n == 5) { drawoff::render_vertex_overlay((void*)(uintptr_t(p[2]) | (uint64_t(p[3]) << 32))); return; }
        if (drawoff::g_vertex_on || drawoff::g_census) drawoff::render_vertex_snapshot(n >= 4 ? (void*)(uintptr_t(p[2]) | (uint64_t(p[3]) << 32)) : nullptr);
#endif
#ifdef WWHD_NATIVE_DRAW
        ++native_draw::g_epoch;
#endif
        set_active_snapshot(n >= 2 ? (submitted::Snapshot*)(uintptr_t(p[0]) | (uint64_t(p[1]) << 32)) : nullptr);
        return;
#ifdef WWHD_DECOMP_FAST
    case OP_CHEAPIB_VTX:
        if (n >= 2) cheapib::vtx_apply((void*)(uintptr_t(p[0]) | (uint64_t(p[1]) << 32)));
        return;
#endif
    case OP_CALL: execute_op(op, p, n); return;
    case OP_SET_REGS: case OP_SET_PROJ_REGS: case OP_SET_REG_PAIRS: kind = rprof::kOpRegs; break;
    case OP_DRAW: case OP_DRAW_INDEXED: case OP_JPA_BATCH: kind = rprof::kOpDraw; rprof::classify_draw(); break;
#ifdef WWHD_NATIVE_DRAW
    case OP_PACKET_DRAW: kind = rprof::kOpDraw; rprof::classify_draw(); break;
#endif
    case OP_CLEAR_COLOR: case OP_CLEAR_DEPTH: case OP_CLEAR_BUFFERS: kind = rprof::kOpClear; break;
    case OP_COPY_SURFACE: kind = rprof::kOpCopy; break;
    case OP_COPY_TO_SCAN: kind = rprof::kOpScan; break;
    case OP_INVALIDATE: kind = rprof::kOpInvalidate; break;
    case OP_PEEK_Z: kind = rprof::kOpCopy; break;
    case OP_FLUSH: kind = rprof::kOpFlush; break;
    case OP_DRAW_DONE: kind = rprof::kOpDrawDone; break;
    case OP_SWAP: kind = rprof::kOpSwap; break;
    default: kind = rprof::kOpOther; break;
    }
    // even frame delivery: a held frame is presented when its time has come (checked before each
    // draw, clear and copy, which is fine-grained enough: one takes a few microseconds)
    if (kind != rprof::kOpOther && kind != rprof::kOpRegs) {
        const int64_t due = render::present_due();
        if (due && (due_ticks::enabled() ? due_ticks::reached(due, steady_ns) : steady_ns() >= due)) render::service_present();
        if (due && due_ticks::enabled() && (due_ticks::g_converted == 1 || due_ticks::g_converted == 1000)) {
            LOG("[gx2] WWHD_PRESENT_DUE_TICKS=1: held-frame due checks on the CPU counter (%llu held frames)",
                (unsigned long long)due_ticks::g_converted);
            ++due_ticks::g_converted;  // (logged once per mark: 1 -> 2, 1000 -> 1001)
        }
    }
    const uint64_t started = rprof::op_begin(kind);
    execute_op(op, p, n);
    rprof::op_end(kind, started);
    if (op == OP_SWAP) {
        rprof::frame_end(n >= 2 && p[1]);  // applies a change of the profiling setting
        fprof::frame_end();  // (frame_profile.h: the frame profile's window)
        g_classify = rprof::enabled();
    }
}

// Test only: WWHD_TEST_RENDER_LOAD_MS=x / WWHD_TEST_GAME_LOAD_MS=x busy-wait x ms per frame on the
// render thread (before each swap is executed) / on the game thread (at each GX2SwapScanBuffers):
// the frame time of a slower computer, for measuring frame pacing (docs/performance.md).
// WWHD_TEST_GAME_LOAD_MS=x:y busy-waits x ms at the swap of a logic step's frame and y ms at an
// in-between frame's (the uneven passes of a phone whose game thread is the bottleneck).
// WWHD_TEST_RENDER_LOAD_MS=x:y likewise on the render thread (a logic frame's and an in-between frame's swap).
static void test_frame_load(const char* name, bool hold = false) {
    const char* e = getenv(name);
    const char* colon = e ? strchr(e, ':') : nullptr;
    const double ms = e ? (hold && colon ? atof(colon + 1) : atof(e)) : 0;
    if (ms <= 0) return;
    const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(int64_t(ms * 1e6));
    while (std::chrono::steady_clock::now() < until) {}
}

static void execute_op(Op op, const uint32* p, uint32 n) {
#ifdef WWHD_NATIVE_DRAW
    // a packet's lowered state holds while only register writes that change nothing and its own instances come
    // (native_draw.h); any other command may change what the full draw would resolve (a packet definition: when it
    // changes the packet, native_draw::define; pass descriptions: native_pass.h, no state; a layout projection: its
    // register writes decide, as OP_SET_REGS: native_draw::projection_as_regs)
    // (J3D descriptions: no state, native_j3d_desc.h)
    if (op != OP_NOP && op != OP_SET_REGS && op != OP_CALL && op != OP_PACKET_DRAW && op != OP_PACKET_DEFINE &&
        (op < OP_PASS_BEGIN || op > OP_PASS_VIEWPORT) && (op != OP_SET_PROJ_REGS || !native_draw::projection_as_regs()) &&
        op != OP_J3D_DESC_DRAW)
        ++native_draw::g_epoch;
    // a J3D draw's name holds for the draw right after it (register writes may come in between)
    if (op != OP_NOP && op != OP_SET_REGS && op != OP_DRAW_INDEXED && op != OP_J3D_SHAPE && op != OP_J3D_DESC_DRAW)
        native_draw::g_j3dKey = 0;
    if (native_draw::j3ddesc::g_trace && op != OP_SET_REGS && op != OP_NOP) native_draw::j3ddesc::trace_op(op, p, n);
    // a J3D description waiting for the site's draw (verify): any other command in between is counted
    // (an invalidate writes no register: the site's shader-mode bind makes one)
    if (native_draw::j3ddesc::g_pending && op != OP_NOP && op != OP_SET_REGS && op != OP_CALL && op != OP_DRAW_INDEXED &&
        op != OP_J3D_SHAPE && op != OP_INVALIDATE)
        native_draw::j3ddesc::command(op);
#endif
    switch (op) {
    case OP_NOP: break;
    case OP_SET_REGS:
#ifdef WWHD_NATIVE_DRAW
        if (native_draw::j3ddesc::g_trace) native_draw::j3ddesc::trace_write(p[0], n - 1);  // (debug)
#endif
        apply_regs(p[0], p + 1, n - 1);
        break;
    case OP_SET_REG_PAIRS:
        for (uint32 i = 0; i + 1 < n; i += 2) apply_regs(p[i], &p[i + 1], 1);
        break;
    case OP_DRAW:
        if (forward::g_check) [[unlikely]] forward_check_draw();
        render::draw(g_regs, p[0], p[1], 0, 0, p[2], p[3]);
        if (forward::g_check) [[unlikely]] forward_check_drawn();
        break;
    case OP_DRAW_INDEXED:
        if (forward::g_check) [[unlikely]] forward_check_draw();
#ifdef WWHD_NATIVE_DRAW
        if (native_draw::j3ddesc::g_pending) native_draw::j3ddesc::site_draw(g_regs, p, n);  // (verify)
#endif
        render::draw(g_regs, p[0], p[1], p[2], p[3], p[4], p[5]);
        if (forward::g_check) [[unlikely]] forward_check_drawn();
#ifdef WWHD_NATIVE_DRAW
        native_draw::g_j3dKey = 0;  // (taken by the Vulkan draw; any other renderer leaves it)
#endif
        break;
    case OP_JPA_BATCH:
        render::jpa_batch(p, n);
        break;
    case OP_CLEAR_COLOR: {
        const uint32* q = p + kColorBufferWords;
        float rgba[4] = {bitsf(q[0]), bitsf(q[1]), bitsf(q[2]), bitsf(q[3])};
        render::clear_color(g_regs, unpack_struct(p, kColorBufferWords, 0), rgba);
        break;
    }
    case OP_CLEAR_DEPTH: {
        const uint32* q = p + kDepthBufferWords;
        render::clear_depth_stencil(g_regs, unpack_struct(p, kDepthBufferWords, 0), bitsf(q[0]), q[1], q[2]);
        break;
    }
    case OP_CLEAR_BUFFERS: {
        uint32 cb = unpack_struct(p, kColorBufferWords, 0), db = unpack_struct(p + kColorBufferWords, kDepthBufferWords, 1);
        const uint32* q = p + kColorBufferWords + kDepthBufferWords;
        float rgba[4] = {bitsf(q[0]), bitsf(q[1]), bitsf(q[2]), bitsf(q[3])};
        render::clear_color(g_regs, cb, rgba);
        render::clear_depth_stencil(g_regs, db, bitsf(q[4]), q[5], q[6]);
        break;
    }
    case OP_COPY_SURFACE: {
        // debug: WWHD_GX2_DELAY_COPY=ms stalls the render thread before each surface copy (a slow
        // or busy render thread; reproduced the agl boot crash every time before GX2CopySurface waited)
        static const int delay = getenv("WWHD_GX2_DELAY_COPY") ? atoi(getenv("WWHD_GX2_DELAY_COPY")) : 0;
        if (delay) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        uint32 src = unpack_struct(p, kSurfaceWords, 0);
        const uint32* q = p + kSurfaceWords;
        uint32 dst = unpack_struct(q + 2, kSurfaceWords, 1);
        const uint32* r = q + 2 + kSurfaceWords;
        render::copy_surface(src, q[0], q[1], dst, r[0], r[1]);
        break;
    }
    case OP_COPY_TO_SCAN: render::copy_to_scan(unpack_struct(p, kColorBufferWords, 0), p[kColorBufferWords]); break;
#ifdef WWHD_DECOMP_FAST
    case OP_CALL: {
        static thread_local int depth = 0;  // (drawoff: top-level calls in its trace, every list in its census)
        // cheapib b1 (cheapib_b1.h): a top-level call of a replayed in-between re-emits the logic pass's commands
        if (depth == 0 && cheapib::b1_call_begin(p[0], p[1])) break;
        if (drawoff::g_census || drawoff::g_trace) drawoff::render_call(p[0], p[1], true, depth);
        depth++;
        // c2 (drawoff/drawoff.h): the list's body as it was when its top-level call was made
        const uint8_t* body = drawoff::g_vertex_on ? drawoff::vertex_bytes(p[0], p[1]) : nullptr;
        execute(body ? (const uint32*)body : (const uint32*)mem::ptr(p[0]), p[1] / 4);
        depth--;
        if (drawoff::g_trace) drawoff::render_call(p[0], p[1], false, depth);
        if (depth == 0) cheapib::b1_call_end();
        break;
    }
#else
    case OP_CALL: execute((const uint32*)mem::ptr(p[0]), p[1] / 4); break;
#endif
    case OP_SET_CONTEXT: set_context(p[0]); break;
    case OP_INVALIDATE: render::invalidate(p[0], p[1], p[2]); break;
    case OP_EXPAND_COLOR: case OP_EXPAND_DEPTH: break;  // MSAA/HiZ decompression: nothing to do on the host
    case OP_PEEK_Z: render::peek_z(p, n); break;  // answered (gfx::depth_peek) when its copy completes
    case OP_FLUSH: render::guest_flush(); break;  // Vulkan: asynchronous submission
    case OP_DRAW_DONE:
        // The Vulkan renderer writes GPU results back to guest memory only for linear surfaces (guest data is copied
        // into fenced upload slices when work is recorded), so GX2DrawDone needs this op executed
        // (render_sync in the HLE), not an idle GPU. Lazy DrawDone (lazy_draw_done(), the default)
        // queues the work instead of waiting for the whole device every frame. A payload word of 1
        // (save states) always waits for the idle GPU (a platform backend's gpu_idle, else wait_idle),
        // then the CPU reads back linear render targets (backend_hooks.h).
        draw_done(lazy_draw_done(), n && p[0]);
        break;
    case OP_SWAP: {
        static const bool load = getenv("WWHD_TEST_RENDER_LOAD_MS") != nullptr;
        if (load) test_frame_load("WWHD_TEST_RENDER_LOAD_MS", n >= 2 && p[1]);  // (x:y: y ms for an in-between frame)
        if (n) render::set_frame_aspect(gx2::bitsf(p[0]));  // aspect ratio from the next frame on (aspect.cpp)
        if (n >= 3 && p[2]) render::request_capture();
        if (n >= 5 && present_observer::enabled())
            present_observer::render_swap(uint64_t(p[3]) | (uint64_t(p[4]) << 32), render::frame_count());
        render::set_present_interval(n >= 6 ? p[5] : 0u, n >= 2 && p[1]);
        if (latency_test::on()) {  // (test: latency_test.h; OP_SWAPs execute in the game's swap order)
            static uint64_t swaps = 0;
            latency_test::render_swap(++swaps, render::frame_count());
        }
        gfx::capture_schedule::g_pass_dump = n >= 7 ? p[6] : 0u;  // (WWHD_DUMP_PASS)
        render::swap();
#ifdef WWHD_DECOMP_FAST
        if (drawoff::flip_time()) ::note_frames_done();
#endif
        if (latency_test::on()) {
            static uint64_t swapped = 0;
            latency_test::render_swapped(++swapped);
        }
#ifdef WWHD_DECOMP_FAST
        if (drawoff::g_census || drawoff::g_trace || drawoff::g_vertex_on) drawoff::render_swap();  // (the render frame's end)
#endif
#ifdef WWHD_NATIVE_DRAW
        native_draw::frame_end();
        if (native_pass::on()) native_pass::frame_end();
        native_draw::j3ddesc::d1::frame_end();
#endif
        break;
    }
    case OP_SET_PROJ_REGS: {
        uint32 v[16];
        memcpy(v, p + 1, sizeof v);
        float kx, ky;
        if (n == 17 && render::target_aspect_factors(g_regs[mmCB_COLOR0_TILE] & 0xFFFF, g_regs[mmCB_COLOR0_FRAG], kx, ky))
            for (int i = 0; i < 4; i++) {  // rows x and y: the 16:9 layout space centred in the wider picture
                v[i] = fbits(bitsf(v[i]) / kx);
                v[4 + i] = fbits(bitsf(v[4 + i]) / ky);
            }
        apply_regs(p[0], v, std::min<uint32>(n - 1, 16));
        if (n == 17) stereo::tag_layout(p[0], v);
        break;
    }
    case OP_LAYOUT_CONTENT:
        aspect::set_content_clip(n && p[0]);
        if (n >= 2) stereo::layout_draw(p[1] != 0);
        // A photo pane samples the canonical captured image. Changing that
        // policy invalidates continued texture bindings, even with identical registers.
        if (const bool photo = n >= 3 && p[2]; photo != stereo::layoutPhotograph) {
            stereo::layoutPhotograph = photo;
            note_full_state_change();
        }
        break;
    case OP_CLOUDS_BEGIN:
        cloud_proto::g_active_seq = n ? p[0] : 0;
        cloud_proto::g_drawn = false;
        if (render::g_backend->sky_clouds_begin && cloud_proto::g_active_seq)
            render::g_backend->sky_clouds_begin(g_regs, cloud_proto::g_active_seq);
        break;
    case OP_CLOUDS_END:
        if (cloud_proto::g_on_end && cloud_proto::g_active_seq) cloud_proto::g_on_end();
        cloud_proto::g_active_seq = 0;
        break;
    case OP_GAMEPAD_BACKDROP:
        if (render::g_backend->gamepad_backdrop_scope)
            render::g_backend->gamepad_backdrop_scope(g_regs, n && p[0]);
        break;
    case OP_LAYOUT_ROOT: {
        float kx, ky;
        aspect::layout_root_target(p[0], render::target_aspect_factors(g_regs[mmCB_COLOR0_TILE] & 0xFFFF, g_regs[mmCB_COLOR0_FRAG], kx, ky));
        // (this fork, #58) a layout begins in the bound target: the renderer's HUD start (deko3d's FXAA)
        if (render::g_backend->hud_mark) render::g_backend->hud_mark(g_regs);
        break;
    }
    case OP_HUD_MARK:  // (this fork, #58) the same, emitted at 16:9 while FXAA is on (aspect.cpp)
        if (render::g_backend->hud_mark) render::g_backend->hud_mark(g_regs);
        break;
    // 60 fps (generated, framegen.h): only emitted while it is on
    case OP_FRAMEGEN_CAMERA:
        if (render::g_backend->framegen_camera) render::g_backend->framegen_camera(p, n);
        break;
    case OP_HUD_LAYOUT:  // (60 fps (generated), FXAA before the HUD: hud_layout.h)
        if (render::g_backend->hud_layout)
            render::g_backend->hud_layout(g_regs[mmCB_COLOR0_BASE], g_regs[mmCB_COLOR0_TILE] & 0xFFFF, g_regs[mmCB_COLOR0_FRAG],
                                               g_regs[mmDB_DEPTH_BASE]);
        break;
#ifdef WWHD_NATIVE_DRAW
    case OP_PACKET_DEFINE: native_draw::define(p, n); break;
    case OP_PASS_BEGIN: native_pass::begin(p, n); break;
    case OP_PASS_LOAD: native_pass::load(p, n); break;
    case OP_PASS_END: native_pass::end(p, n); break;
    case OP_PASS_COPY: native_pass::copy(p, n); break;
    case OP_PASS_VIEWPORT: native_pass::viewport(p, n); break;
    case OP_J3D_SHAPE: native_draw::j3d_shape(p, n); break;
    case OP_J3D_DESC_DRAW:  // (mode 2: the draw, native_j3d_desc_draw.h; else D0's describe and verify)
        if (native_draw::j3ddesc::d1::on()) native_draw::j3ddesc::d1::draw(g_regs, apply_regs, p, n);
        else native_draw::j3ddesc::draw(g_regs, p, n);
        break;
    case OP_PACKET_DRAW: {
        // the instance's register effects, exactly as the site's skipped calls make them, in the site's order:
        // GX2Set{Pixel,Vertex,Geometry}UniformBlock (gx2_resources.cpp uniform_block), GX2SetFetchShader and
        // GX2SetAttribBuffer per buffer; they belong to the instance, so they keep the packet's state valid
        using namespace native_draw;
        const Packet* pk = n >= kDrawHead ? packet(p[0]) : nullptr;
        if (!pk) break;
#ifdef WWHD_DECOMP_FAST
        if (drawoff::g_census) drawoff::g_tag = OP_PACKET_DRAW | (pk->site << 8);
#endif
        const uint32 kind = p[1], blocks = p[2] & 0xFF, hasVertex = (p[2] >> 8) & 1, noFetch = (p[2] >> 9) & 1,
                     buffers = (p[2] >> 12) & 0xF, hasRange = (p[2] >> 16) & 1, regRanges = (p[2] >> 20) & 0xF;
        const uint32 fixedWords = kDrawHead + blocks * kBlockWords +
                                  (hasVertex ? (noFetch ? 0 : kVertexHead) + buffers * kBufferWords : 0) +
                                  (hasRange ? kRangeWords : 0);
        uint32 regEnd = fixedWords;  // the register ranges: each {key, count, values}
        for (uint32 i = 0; i < regRanges && regEnd + kRegHead <= n; ++i) regEnd += kRegHead + p[regEnd + 1];
        if (blocks > kMaxBlocks || buffers > kMaxBuffers || regRanges > kMaxRegRanges || n != regEnd ||
            (kind != kNoDraw && kind >= pk->meshCount))
            break;
        const uint64_t epoch = g_epoch, bumps = g_journalBumps;
        static const uint32 stageBase[3] = {mmSQ_VTX_UNIFORM_BLOCK_START, mmSQ_PS_UNIFORM_BLOCK_START,
                                            mmSQ_GS_UNIFORM_BLOCK_START};
        const uint32* q = p + kDrawHead;
        for (uint32 i = 0; i < blocks; ++i, q += kBlockWords) {
            const uint32 stage = q[0] >> 16, location = q[0] & 0xFFFF;
            const uint32 w[7] = {q[1], q[2] - 1, 0, 1, 0, 0, 0xC0000000};
            if (stage < 3) apply_regs(stageBase[stage] + location * 7, w, 7);
        }
        if (hasVertex) {
            if (!noFetch) {  // (no-fetch: GX2SetAttribBuffer alone)
                apply_regs(mmSQ_PGM_START_FS, q, 1);
                apply_regs(mmSQ_PGM_START_FS + 1, q + 1, 1);
                q += kVertexHead;
            }
            for (uint32 i = 0; i < buffers; ++i, q += kBufferWords) {
                const uint32 w[7] = {q[1], q[2] - 1, (q[3] & 0xFFFF) << 11, 0, 0, 0, 0xC0000000};
                apply_regs(mmSQ_VTX_ATTRIBUTE_BLOCK_START + q[0] * 7, w, 7);
            }
        }
        if (hasRange) q += kRangeWords;
        // GX2Set{Vertex,Pixel}UniformReg (gx2_resources.cpp uniform_regs: the ALU constants, + 0x400 for vertex; the
        // count was made a multiple of 4 and clamped by the site); a range outside the packet's declared ones ends the
        // lowered state like any register write
        bool outside = false;
        for (uint32 i = 0; i < regRanges; ++i) {
            const uint32 stage = q[0] >> 16, offset = q[0] & 0xFFFF, words = q[1];
            if (stage < 2 && offset + words <= 0x400) {
                if (!reg_declared(*pk, stage, offset, words)) outside = true;
                apply_regs(mmSQ_ALU_CONSTANT0_0 + reg_first(q[0]), q + kRegHead, words);
            }
            q += kRegHead + words;
        }
        if (outside) count(pk->site, kRegOutside);
        else {
            g_epoch = epoch;
            g_journalBumps = bumps;  // (their writes stay in the journal)
        }
        q = p + fixedWords - (hasRange ? kRangeWords : 0);
        Mesh range;
        if (hasRange && kind != kNoDraw) range = {pk->mesh[kind].prim, q[0], pk->mesh[kind].indexType, q[1]};
        if (kind != kNoDraw) draw(g_regs, *pk, kind, hasRange ? &range : nullptr);
        break;
    }
#endif
    case OP_SETUP_CONTEXT:
        shadow_flush();
        g_contexts[p[0]].assign(kNumRegs, 0);
        g_shadow = g_contexts[p[0]].data();
        shadow_clear_dirty();
        g_shadowExact = false;  // the new shadow is all zero while g_regs keeps the live state
        break;
    case OP_FENCE: {
        std::lock_guard<std::mutex> lk(g_q_mutex);
        g_fence_done = std::max<uint64_t>(g_fence_done, p[0]);
        g_q_done_cv.notify_all();
#ifdef WWHD_DECOMP_FAST
        if (drawoff::g_trace) drawoff::render_fence(p[0]);
#endif
        break;
    }
    case OP_LOCKSTEP: lockstep::render_tag(p, n); break;  // (this fork, #67)
    default: break;
    }
}

// ---------------------------------------------------------------- default state
static void set_default_state() {
    // GX2SetShaderModeEx(UNIFORM_REGISTER, ...)
    LATTE_SQ_CONFIG sq;
    sq.set_DX9_CONSTS(true).set_ALU_INST_PREFER_VECTOR(true).set_PS_PRIO(3).set_VS_PRIO(2).set_GS_PRIO(1).set_ES_PRIO(0);
    set_reg(REGADDR::SQ_CONFIG, sq.getRawValue());
    set_reg(REGADDR::VGT_GS_MODE, 0);
    LATTE_PA_CL_VTE_CNTL vte{};
    vte.set_VPORT_X_OFFSET_ENA(true).set_VPORT_X_SCALE_ENA(true).set_VPORT_Y_OFFSET_ENA(true).set_VPORT_Y_SCALE_ENA(true);
    vte.set_VPORT_Z_OFFSET_ENA(true).set_VPORT_Z_SCALE_ENA(true).set_VTX_W0_FMT(true);
    set_reg(REGADDR::PA_CL_VTE_CNTL, vte.getRawValue());
    set_reg(REGADDR::DB_DEPTH_CONTROL, (1 << 1) | (1 << 2) | (1 << 4));  // z test + write, LESS
    LATTE_SX_ALPHA_TEST_CONTROL at;
    at.set_ALPHA_FUNC(LATTE_SX_ALPHA_TEST_CONTROL::E_ALPHA_FUNC::LESS).set_ALPHA_TEST_ENABLE(false);
    set_reg(REGADDR::SX_ALPHA_TEST_CONTROL, at.getRawValue());
    set_reg(REGADDR::SX_ALPHA_REF, 0);
    LATTE_PA_SU_SC_MODE_CNTL pm{};
    pm.set_FRONT_FACE(LATTE_PA_SU_SC_MODE_CNTL::E_FRONTFACE::CCW);
    pm.set_FRONT_POLY_MODE(LATTE_PA_SU_SC_MODE_CNTL::E_PTYPE::TRIANGLES).set_BACK_POLY_MODE(LATTE_PA_SU_SC_MODE_CNTL::E_PTYPE::TRIANGLES);
    set_reg(REGADDR::PA_SU_SC_MODE_CNTL, pm.getRawValue());
    set_reg(REGADDR::VGT_MULTI_PRIM_IB_RESET_INDX, 0xFFFFFFFF);
    set_reg(REGADDR::CB_TARGET_MASK, 0xFFFFFFFF);
    for (int i = 0; i < 4; i++) set_reg(REGADDR::CB_BLEND_RED + i, 0);
    set_reg(REGADDR::PA_SU_POINT_SIZE, LATTE_PA_SU_POINT_SIZE().set_WIDTH(8).set_HEIGHT(8).getRawValue());
    LATTE_CB_COLOR_CONTROL cc;
    cc.set_SPECIAL_OP(LATTE_CB_COLOR_CONTROL::E_SPECIALOP::NORMAL).set_ROP(LATTE_CB_COLOR_CONTROL::E_LOGICOP::COPY);
    set_reg(REGADDR::CB_COLOR_CONTROL, cc.getRawValue());
    LATTE_PA_CL_CLIP_CNTL clip{};
    clip.set_DX_LINEAR_ATTR_CLIP_ENA(true);
    set_reg(REGADDR::PA_CL_CLIP_CNTL, clip.getRawValue());
    set_reg(mmDB_DEPTH_CLEAR, fbits(1.0f));
}

}  // namespace gx2

using namespace gx2;

// ---------------------------------------------------------------- init / timing
// Display timing, modelled on the hardware: vsync ticks at 60 Hz on its own clock, and a requested
// flip executes on the first vsync that is at least `swap interval` vsyncs after the previous flip.
// Games pace themselves by waiting for vsync until their flips have executed.
// 120/240 fps frame interpolation needs 4/8 flips per logic step: the virtual vsync then ticks 2/4
// times per 59.94 Hz vsync, and 40 fps (4 flips per 3 steps) every 1.5 vsyncs. The clock counts
// quarter vsyncs ("ticks"); a vsync at the current rate is a granule of ticks (interp::
// vsync_granule_ticks: 4, 2, 1; 6 at 40 fps), and every vsync count below is in ticks, rounded to
// granules, so at 30/60 fps (granule 4) one step or frame is exactly one kVsyncPeriod.
static uint64_t g_swap_count = 0, g_flip_count = 0;
#ifdef WWHD_DECOMP_FAST
static bool g_c2_swapped = false;  // drawoff c2: no GX2WaitForVsync since the last swap (game thread)
#endif
namespace gx2 { uint64_t flips_presented() { return __atomic_load_n(&g_flip_count, __ATOMIC_RELAXED); } }  // live fps in the title
static std::atomic<uint32> g_swap_interval{1};  // as set by the game (frame interpolation halves it)
namespace gx2 { uint32_t swap_interval() { return g_swap_interval.load(std::memory_order_relaxed); } }
namespace interp { uint32_t effective_swap_interval(uint32_t game); uint64_t logic_steps(); uint32_t vsync_granule_ticks(); uint64_t step_ticks(uint32_t game); bool paced_step_schedule(); int64_t frame_interval_ns(); int mode(); bool dump_pass_take(int want, uint64_t* step); }
static std::mutex g_flip_mutex;
static const auto g_vsync_epoch = std::chrono::steady_clock::now();
#if defined(__SWITCH__)
// The Switch compositor runs the panel/TV output at 60.000 Hz. Keeping the guest at Wii U's
// 59.94 Hz makes 30 fps drift against the hardware by one refresh every ~15 s, which turns a
// steady 2-vblank cadence into periodic 1/3-vblank holds. Match the compositor instead.
static constexpr std::chrono::nanoseconds kVsyncPeriod(16666667);  // 60.000 Hz
#else
static constexpr std::chrono::nanoseconds kVsyncPeriod(16683333);  // 59.94 Hz
#endif
static constexpr uint64_t kTicksPerVsync = 4;
// a flip also waits for the GPU to finish that frame, as on hardware: the game reuses a frame's
// buffers once its flip has executed
// (at: when it was swapped; step: the first frame of a logic step, not an interpolation hold pass)
struct PendingFlip { uint64_t swap; std::chrono::steady_clock::time_point at; bool step; };
static std::deque<PendingFlip> g_pending_flips;
static uint64_t g_last_flip_vsync = 0;  // tick (a granule boundary)
static uint64_t g_last_flip_time = 0;  // timebase
static int64_t g_count_offset = 0;     // guest-visible swap/flip counts minus ours (set by a loaded save state)

// The clock is advanced (g_vsync_shift) when a late flip moves the grid (vsync_pacing.h).
static constexpr vsync_pacing::Clock kVsyncClock{kVsyncPeriod.count(), kTicksPerVsync};
static std::atomic<int64_t> g_vsync_shift{0};  // ns; written with g_flip_mutex held
static int64_t vsync_clock_now() {  // ns since the epoch on the vsync's clock (the game's clock when it runs faster)
    if (!game_clock::shifted()) return (std::chrono::steady_clock::now() - g_vsync_epoch).count();
    const auto epoch = std::chrono::duration_cast<std::chrono::nanoseconds>(g_vsync_epoch.time_since_epoch()).count();
    return game_clock::sample().guest - epoch;
}
static uint64_t vsync_index() {  // in ticks
    return kVsyncClock.index(vsync_clock_now(), g_vsync_shift.load(std::memory_order_relaxed));
}
static uint64_t g_late_flips = 0;  // (this fork) flips that moved the vsync grid (vsync_pacing.h), for the [gx2] line
static uint64_t vsync_granule() {  // ticks per vsync at the current rate: 4 (30/60 fps), 6 (40), 2 (120), 1 (240)
    return interp::vsync_granule_ticks();
}
static std::chrono::steady_clock::time_point tick_time(uint64_t tick) {
    const auto at = std::chrono::nanoseconds(kVsyncClock.time(tick, g_vsync_shift.load(std::memory_order_relaxed)));
    if (!game_clock::shifted())
        return g_vsync_epoch + at;
    const auto sample = game_clock::sample();
    const auto target = g_vsync_epoch + at;
    const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(target.time_since_epoch()).count() - sample.guest;
    return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(sample.host + std::max<int64_t>(0, (left + sample.rate - 1) / sample.rate)));
}
// Step slots (vsync_pacing.h): with paced frame interpolation (60, 120 and 240 fps) a logic step's
// first frame is due on its step's slot (ns on the vsync's clock, -1: none), two vsyncs after the
// previous step's
static int64_t g_step_slot = -1;  // g_flip_mutex held
static bool step_slots() { return interp::paced_step_schedule(); }
static int64_t step_ns() {  // the frames of a step, one (virtual) vsync each: the game's swap interval, two vsyncs
    return kVsyncClock.granule_ns(interp::step_ticks(g_swap_interval.load(std::memory_order_relaxed)));
}
// the first tick at which this flip may execute: `swap interval` vsyncs after the previous flip, and
// a step's first frame not before its step's slot. (On hardware also the vsync after its swap, which
// is the same for a swap made before that tick; a later swap, a frame that missed its vsync, flips
// as soon as it is ready: vsync_pacing.h.)
static uint64_t flip_due(const PendingFlip& f) {
    const uint64_t g = vsync_granule();
    const uint64_t due =
        g_last_flip_vsync + interp::effective_swap_interval(g_swap_interval.load(std::memory_order_relaxed)) * g;
    if (!f.step || !step_slots()) return due;
    return vsync_pacing::step_due(kVsyncClock, due, g_step_slot, g_vsync_shift.load(std::memory_order_relaxed), g);
}
// paced interpolation (interp.cpp): a logic pass more than a step late drops the schedule (the next
// logic frame starts a new one)
void gx2::drop_step_slot() {
    std::lock_guard<std::mutex> lk(g_flip_mutex);
    g_step_slot = -1;
}
// paced interpolation (interp.cpp): when the next logic step's frame is due, if there is a slot
bool gx2::next_step_time(std::chrono::steady_clock::time_point& at) {
    std::lock_guard<std::mutex> lk(g_flip_mutex);
    if (g_step_slot < 0 || !step_slots()) return false;
    at = tick_time(vsync_pacing::slot_tick(kVsyncClock, g_step_slot, g_vsync_shift.load(std::memory_order_relaxed), vsync_granule()));
    return true;
}
// paced interpolation at 40 fps (interp.cpp): the frames the next logic step has before the step
// after it is due (1 or 2), 0 without a slot
int gx2::step_frames() {
    std::lock_guard<std::mutex> lk(g_flip_mutex);
    if (g_step_slot < 0 || !step_slots()) return 0;
    return vsync_pacing::step_frames(kVsyncClock, g_step_slot, step_ns(), g_vsync_shift.load(std::memory_order_relaxed), vsync_granule());
}
// Uncapped (gx2.h): debug, to see how fast the renderer can go; GPU completion ordering is kept
static std::atomic<int> g_uncapped{-1};  // -1: not read from the environment yet
bool gx2::uncapped() {
    int v = g_uncapped.load(std::memory_order_relaxed);
    if (v < 0) {
        const char* any = getenv("WWHD_UNCAPPED");
        const char* vk = getenv("WWHD_VK_UNCAPPED");
        v = (any && !strcmp(any, "1")) || (vk && !strcmp(vk, "1") && render::vulkan()) ? 1 : 0;
        int expected = -1;
        g_uncapped.compare_exchange_strong(expected, v);
        v = g_uncapped.load(std::memory_order_relaxed);
    }
    return v == 1;
}
void gx2::set_uncapped(bool on) {
    if (uncapped() == on) return;
    g_uncapped = on ? 1 : 0;
    LOG("[gx2] uncapped %s", on ? "on (debug: no frame limit, no vsync; the game runs faster than real time)" : "off");
}
// Fast Forward has a selected rate even when debug uncapped is selected: remove
// only the host presentation limit, retaining the accelerated virtual-vsync waits.
static bool uncapped_benchmark() { return gx2::uncapped() && !mods::fast_forward_active(); }

// debug: WWHD_LOG_FLIP_PACING=1 logs, every 300 flips, the intervals between flips (the frame times
// the game sees) and what the flips waited for
static void log_flip_pacing(const PendingFlip& f) {
    static const bool on = getenv("WWHD_LOG_FLIP_PACING") != nullptr;
    if (!on) return;
    using clk = std::chrono::steady_clock;
    static clk::time_point last{};
    static std::vector<float> intervals;
    static double waitSum = 0;
    const auto now = clk::now();
    if (last != clk::time_point{}) intervals.push_back(std::chrono::duration<float, std::milli>(now - last).count());
    last = now;
    waitSum += std::chrono::duration<double, std::milli>(now - f.at).count();
    if (intervals.size() < 300) return;
    std::vector<float> v = intervals;
    std::sort(v.begin(), v.end());
    double sum = 0;
    int over25 = 0, over34 = 0;
    for (float x : v) { sum += x; over25 += x > 25; over34 += x > 34; }
    LOG("[gx2 flips] %.1f flips/s, interval p50 %.2f p95 %.2f p99 %.2f max %.2f ms, >25 ms %d, >34 ms %d of %zu; swap to flip %.2f ms",
        1000.0 * v.size() / sum, v[v.size() / 2], v[v.size() * 95 / 100], v[v.size() * 99 / 100], v.back(), over25, over34, v.size(),
        waitSum / v.size());
    intervals.clear();
    waitSum = 0;
}
// debug: WWHD_TRACE_FLIPS=file writes a line per flip: when it executed, when its frame was
// swapped, when it was due (steady clock, ms), the tick it was due on and the tick it counts as
// (they differ when it moved the grid), whether it was an in-between frame, and the granule. With
// WWHD_TRACE_STEPS (interp.cpp) for the frame pacing at 120/240 fps.
static FILE* trace_flips_file() {
    static FILE* out = getenv("WWHD_TRACE_FLIPS") ? fopen(getenv("WWHD_TRACE_FLIPS"), "w") : nullptr;
    return out;
}
static void trace_flip(const PendingFlip& f, std::chrono::steady_clock::time_point dueAt, uint64_t due, uint64_t at) {
    FILE* out = trace_flips_file();
    if (!out) return;
    const auto ms = [](std::chrono::steady_clock::time_point t) { return std::chrono::duration<double, std::milli>(t.time_since_epoch()).count(); };
    fprintf(out, "%.3f %.3f %.3f %llu %llu %d %d\n", ms(std::chrono::steady_clock::now()), ms(f.at), ms(dueAt), (unsigned long long)due,
            (unsigned long long)at, int(!f.step), int(vsync_granule()));
}
#ifdef WWHD_DECOMP_FAST
// drawoff c2 (drawoff::flip_time): when the render thread finished each frame (vsync clock), so a flip the game notices
// only at its next GX2 call counts at the time it could have executed
static std::atomic<uint64_t> g_done_id[64];
static std::atomic<int64_t> g_done_t[64];
static void note_frames_done() {  // render thread, after a swap
    static uint64_t last = 0;
    const uint64_t v = render::frames_completed();
    if (v <= last) return;
    const int64_t t = vsync_clock_now();
    for (uint64_t k = std::max(last + 1, v >= 63 ? v - 63 : 0); k <= v; ++k) {
        g_done_t[k % 64].store(t, std::memory_order_relaxed);
        g_done_id[k % 64].store(k, std::memory_order_release);
    }
    last = v;
}
static bool frame_done_time(uint64_t swap, int64_t& t) {
    if (g_done_id[swap % 64].load(std::memory_order_acquire) != swap) return false;
    t = g_done_t[swap % 64].load(std::memory_order_relaxed);
    return g_done_id[swap % 64].load(std::memory_order_acquire) == swap;
}
#endif
static void update_flips() {  // g_flip_mutex held
    static const bool observeDeadlines = present_observer::enabled();
    uint64_t now = vsync_index();
    while (!g_pending_flips.empty()) {
        const uint64_t due = flip_due(g_pending_flips.front());
        if ((!uncapped_benchmark() && due > now) || render::frames_completed() < g_pending_flips.front().swap) break;
        uint64_t at = now / vsync_granule() * vsync_granule();
        // Preserve the actual scheduler target BEFORE this flip may move its grid.
#ifdef WWHD_VK_SMOOTH
        const bool breakdown = gfxvk::frame_breakdown::enabled();  // (gfx/vulkan/frame_breakdown.h)
#else
        constexpr bool breakdown = false;
#endif
        const auto dueAt = (trace_flips_file() || observeDeadlines || breakdown) ? tick_time(due) : std::chrono::steady_clock::time_point{};
        const int64_t shiftBefore = observeDeadlines ? g_vsync_shift.load(std::memory_order_relaxed) : 0;
        if (!uncapped_benchmark()) {  // on its vsync, or late: then the grid may move (vsync_pacing.h)
            int64_t shift = g_vsync_shift.load(std::memory_order_relaxed);
            int64_t t = vsync_clock_now();
            const int64_t dueTime = kVsyncClock.time(due, shift);
#ifdef WWHD_DECOMP_FAST
            if (drawoff::flip_time()) {  // (the frame's render end, not before its due time)
                int64_t done;
                if (frame_done_time(g_pending_flips.front().swap, done)) t = std::min(t, std::max(dueTime, done));
            }
#endif
#ifdef WWHD_DECOMP_FAST
            // drawoff c2: a frame reaches the render thread a pass later (one swap in flight), so its flip may come up to a
            // frame later and keep the grid (drawoff::grid_keep_frames; WWHD_DRAWOFF_GRID_KEEP=0: off). Counted as missed
            // vsyncs, a third of the c2 flips moved the grid (0.5 % without c2), and every move re-rounded the next step
            // slots by up to a frame: the logic frames came unevenly (phone p99 30.6 ms against 25.4 without c2)
            at = vsync_pacing::flip_executed(kVsyncClock, shift, due, t, vsync_granule(),
                                             drawoff::grid_keep_frames() * kVsyncClock.granule_ns(vsync_granule()));
#else
            at = vsync_pacing::flip_executed(kVsyncClock, shift, due, t, vsync_granule());
            g_late_flips += at != due;
#endif
            g_vsync_shift.store(shift, std::memory_order_relaxed);
            now = std::max(now, at);
            if (g_pending_flips.front().step) {  // the next step's slot
                const bool slotted = g_step_slot >= 0 && step_slots();
                g_step_slot = step_slots() ? vsync_pacing::next_slot(slotted ? g_step_slot : dueTime, t, step_ns(),
                                                                       kVsyncClock.granule_ns(vsync_granule())) : -1;
            }
        } else {
            g_step_slot = -1;
        }
        if (observeDeadlines)
            present_observer::scheduler_due(g_pending_flips.front().swap,
                std::chrono::duration_cast<std::chrono::nanoseconds>(dueAt.time_since_epoch()).count(),
                due, shiftBefore, g_vsync_shift.load(std::memory_order_relaxed), uint32_t(vsync_granule()),
                game_clock::shifted(), uncapped_benchmark());
#ifdef WWHD_VK_SMOOTH
        if (breakdown) {
            const auto ns = [](std::chrono::steady_clock::time_point t) {
                return int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count()); };
            gfxvk::frame_breakdown::flip(g_pending_flips.front().swap, ns(g_pending_flips.front().at), ns(dueAt),
                                         ns(std::chrono::steady_clock::now()), !g_pending_flips.front().step);
        }
#endif
        log_flip_pacing(g_pending_flips.front());
        trace_flip(g_pending_flips.front(), dueAt, due, at);
        g_pending_flips.pop_front();
        g_last_flip_vsync = at;
        g_last_flip_time = timebase::simulation_now();
        g_flip_count++;
    }
}
// A flip whose vsync has come but whose frame is not ready yet (the game swapped late, or the
// renderer has not finished it): GX2WaitForVsync waits for that frame in short steps instead of
// sleeping to the next vsync, and returns when the flip has executed (vsync_pacing.h).
static bool late_flip_pending() {  // g_flip_mutex held
    if (g_pending_flips.empty()) return false;
    const auto& front = g_pending_flips.front();
    return flip_due(front) <= vsync_index() && render::frames_completed() < front.swap;
}
// GX2WaitForVsync's sleeps: hot_wait.h (WWHD_VSYNC_HOT_WAIT_US) spins the short ones
static uint64_t g_hot_waits = 0, g_hot_wait_ns = 0, g_cold_waits = 0;
// The default follows the frame rate mode, which Settings and the 6 key change while the game runs, so it is chosen
// per wait (game thread); each change of the applied value is logged with its reason.
static int64_t vsync_hot_wait_us() {  // 0: off
    static const char* const env = [] {  // null: not set
        const char* e = getenv("WWHD_VSYNC_HOT_WAIT_US");
        return e && *e ? e : nullptr;
    }();
    const char* why = env ? "WWHD_VSYNC_HOT_WAIT_US" : nullptr;  // (null: the off default of this device, not logged)
#ifdef WWHD_VK_SMOOTH
    const bool thirty = interp::mode() == 0;  // (gfx/vulkan/smooth_defaults.h)
    const int64_t v = gfxvk::smooth_defaults::vsync_hot_wait_applied_us(env, thirty);
    if (!env && gfxvk::smooth_defaults::vsync_hot_wait_us(false))
        why = thirty ? "phone / Steam Deck default off at 30 fps: no pacing gain there, the phone warms faster"
                     : "phone / Steam Deck default with frame interpolation";
#else
    const int64_t v = env ? std::max<int64_t>(0, atoll(env)) : 0;
#endif
    static int64_t logged = -1;
    if (v != logged) {
        if (why && v)  // (the first value too: which default applied and why)
            LOG("[gx2] hot vsync waits: GX2WaitForVsync waits up to %lld us spin instead of sleeping (%s)", (long long)v,
                why);
        else if (why)
            LOG("[gx2] hot vsync waits: off (%s)", why);
        logged = v;
    }
    return v;
}
// (END: the end of the whole wait, which decides; the late-flip polling parks in 250 us steps towards its deadline)
static void vsync_park(std::chrono::steady_clock::time_point tp, std::chrono::steady_clock::time_point end,
                       bool precise = false, void (*before_resume)() = nullptr) {
    const int64_t hot = vsync_hot_wait_us();
    if (!hot) return threads::park_sleep_until(tp, precise, before_resume);
    const auto now = std::chrono::steady_clock::now();
    if (end - now > std::chrono::microseconds(hot)) {
        ++g_cold_waits;
        return threads::park_sleep_until(tp, precise, before_resume);
    }
    threads::park_spin_until(tp, before_resume);
    ++g_hot_waits;
    if (tp > now) g_hot_wait_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(tp - now).count());
    static auto last = now;
    if (now - last >= std::chrono::seconds(30)) {
        LOG("[gx2] hot vsync waits: %llu spun (%.1f ms), %llu slept (longer than WWHD_VSYNC_HOT_WAIT_US) in %.0f s",
            (unsigned long long)g_hot_waits, g_hot_wait_ns / 1e6, (unsigned long long)g_cold_waits,
            std::chrono::duration<double>(now - last).count());
        g_hot_waits = g_hot_wait_ns = g_cold_waits = 0;
        last = now;
    }
}
static bool wait_for_late_flip(std::chrono::steady_clock::time_point deadline) {
    uint64_t flips;
    {
        std::lock_guard<std::mutex> lk(g_flip_mutex);
        flips = g_flip_count;
        update_flips();
        if (g_flip_count != flips) return true;
        if (!late_flip_pending()) return false;
    }
    constexpr auto kStep = std::chrono::microseconds(250);
    for (auto now = std::chrono::steady_clock::now(); now < deadline; now = std::chrono::steady_clock::now()) {
        vsync_park(std::min(deadline, now + kStep), deadline);
        std::lock_guard<std::mutex> lk(g_flip_mutex);
        update_flips();
        if (g_flip_count != flips) return true;
        if (!late_flip_pending()) return false;
    }
    return false;
}
#ifdef WWHD_HAS_VULKAN
static void ready_flip_before_resume() {
    bool needsSync;
    {
        std::lock_guard<std::mutex> lk(g_flip_mutex);
        if(g_pending_flips.empty()) return;
        const auto& front = g_pending_flips.front();
        const uint64_t at = flip_due(front);
        if(at > vsync_index()) return;
        needsSync = render::frames_completed() < front.swap;
    }
    if(needsSync) render_sync(kSyncFlip); // Core already released; no flip lock held.
    std::lock_guard<std::mutex> lk(g_flip_mutex);
    update_flips();
}
#endif

// Hang watchdog: when the game has not swapped a frame for 3 s, log what the render thread and every
// guest thread are doing (again every 15 s, at most 6 times per stall); the log file is written
// line by line, so the dump survives a force-stop. WWHD_NO_WATCHDOG=1 turns it off. A legitimate
// pause (the app in the background, a debugger) logs it too, at most 6 times.
// Idea from SwitchWakerHD (thanks @Pulpparty / @depende3000).
static std::atomic<uint64_t> g_watch_swaps{0};
static void watchdog_thread() {
    host::set_thread_name("watchdog");
    uint64_t lastSwaps = g_watch_swaps.load();
    auto lastChange = std::chrono::steady_clock::now();
    auto nextReport = lastChange + std::chrono::seconds(3);
    int reports = 0;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const auto now = std::chrono::steady_clock::now();
        const uint64_t swaps = g_watch_swaps.load(std::memory_order_relaxed);
        if (swaps != lastSwaps) {
            if (reports) LOG("[watchdog] frames again after %.1f s", std::chrono::duration<double>(now - lastChange).count());
            lastSwaps = swaps;
            lastChange = now;
            nextReport = now + std::chrono::seconds(3);
            reports = 0;
            continue;
        }
        if (now < nextReport || reports >= 6) continue;
        reports++;
        nextReport = now + std::chrono::seconds(15);
        size_t pending = 0;
        uint64_t issued = 0, done = 0;
        bool idle = false, locked = false;
        {
            std::unique_lock<std::mutex> lk(g_q_mutex, std::defer_lock);
            if ((locked = lk.try_lock())) {
                pending = queue_words();
                issued = g_fence_issued;
                done = g_fence_done;
                idle = g_q_waiting;
            }
        }
        if (locked)
            LOG("[watchdog] no frame for %.1f s (swap %llu). Render thread: %s; %zu command words queued; game syncs issued %llu, "
                "done %llu", std::chrono::duration<double>(now - lastChange).count(), (unsigned long long)swaps,
                idle ? "waiting for commands" : "executing", pending, (unsigned long long)issued, (unsigned long long)done);
        else
            LOG("[watchdog] no frame for %.1f s (swap %llu). Render queue locked", std::chrono::duration<double>(now - lastChange).count(),
                (unsigned long long)swaps);
        threads::dump_state();
#ifdef WWHD_DECOMP_FAST
        cheapib::watchdog_dump();  // (debug: the J3D pipeline's worker queues, cheapib.cpp)
#endif
    }
}

HLE(gx2, GX2Init) {
    static std::once_flag watchdog;
    std::call_once(watchdog, [] {
        const char* e = getenv("WWHD_NO_WATCHDOG");
        if (e && *e && strcmp(e, "0")) LOG("[watchdog] off (WWHD_NO_WATCHDOG)");
#ifdef __SWITCH__
        else host::start_thread(watchdog_thread, 256 << 10);  // (this fork) Horizon's default thread stack is small
#else
        else std::thread(watchdog_thread).detach();
#endif
    });
    set_default_state();
    LOG("[gx2] initialized (native GX2 -> %s)", render::api_name(render::active()));
    if(uncapped_benchmark())
        LOG("[gx2 benchmark] uncapped guest flips; GPU completion ordering retained; frame-based simulation accelerates while timebase/audio clocks remain real-time");
}

HLE(gx2, GX2SetupContextStateEx) {
    uint32 ctx = arg(c, 0);
    emit_host(OP_SETUP_CONTEXT, {ctx});
    set_default_state();
    // the context's "restore" display list lives inside the (0xA100 byte) context structure
    uint32 dl = ctx + 0x9800;
    uint32* w = (uint32*)mem::ptr(dl);
    w[0] = OP_SET_CONTEXT | (1u << 8);
    w[1] = ctx;
}
HLE(gx2, GX2SetContextState) { emit(OP_SET_CONTEXT, {arg(c, 0)}); }
HLE(gx2, GX2GetContextStateDisplayList) {
    if (arg(c, 1)) st32(arg(c, 1), arg(c, 0) + 0x9800);
    if (arg(c, 2)) st32(arg(c, 2), 8);
}

// ---------------------------------------------------------------- display lists
#ifdef WWHD_NATIVE_DRAW
static std::atomic<uint64_t> g_native_list_serial{1};
uint64_t native_draw::list_serial() { return g_native_list_serial.load(std::memory_order_relaxed); }
#define NATIVE_LIST_SERIAL() g_native_list_serial.fetch_add(1, std::memory_order_relaxed)
#else
#define NATIVE_LIST_SERIAL()
#endif
HLE(gx2, GX2BeginDisplayListEx) {
    flush_jpa_batch_impl();
    NATIVE_LIST_SERIAL();
#ifdef WWHD_DECOMP_FAST
    if (drawoff::g_trace) drawoff::note_begin_list(c->lr);
    if (drawoff::lists_on()) drawoff::list_begin(arg(c, 0));  // (its vertex copies: drawoff/drawoff.h)
#endif
    const uint32 listStart = arg(c, 0), listSize = arg(c, 1);
    if (listStart && !valid_list_buffer(listStart, listSize)) {
        static std::atomic<unsigned> bad{0};
        if (bad.fetch_add(1) < 8)
            LOG("[gx2] GX2BeginDisplayList invalid buffer %08X size %u; not recording", listStart, listSize);
        return;
    }
    if (Recording* rec = claim_rec()) {
        rec->start = rec->pos = listStart;
        rec->end = listStart + listSize;
        g_rec_blocks[rec - g_recs].clear();
        g_rec_calls[rec - g_recs].clear();
        if (!rec->start) release_rec(rec);  // as before: a null list records nothing
    }
}
HLE(gx2, GX2EndDisplayList) {
    flush_jpa_batch_impl();
    NATIVE_LIST_SERIAL();
#ifdef WWHD_DECOMP_FAST
    if (drawoff::lists_on()) {  // (its vertex ranges / copies: drawoff/drawoff.h)
        const Recording* r = recording();
        drawoff::list_end(r && r->start ? r->pos - r->start : 0);
    }
#endif
    uint32 size = 0;
    if (Recording* rec = recording()) {
        size = rec->pos - rec->start;
        if (rec->recorded) g_recorded.fetch_add(rec->recorded, std::memory_order_relaxed);  // (this fork)
        if (rec->merged) g_merged.fetch_add(rec->merged, std::memory_order_relaxed);
        if (submitted_uniforms_on() && rec->start) {
            const size_t slot = rec - g_recs;
            g_dl_index.publish(rec->start, size, g_rec_blocks[slot], g_rec_calls[slot]);
            g_rec_blocks[slot].clear();
            g_rec_calls[slot].clear();
        }
        if (rec->dropped) {
            static unsigned said = 0;
            if (said < 32 && ++said) LOG("[gx2] display list overflow at %08X (%u bytes): %u bytes of commands dropped%s", rec->start, rec->end - rec->start, rec->dropped,
                                         said == 32 ? " (no more of these lines)" : "");
        }
        release_rec(rec);
    }
    ret(c, size);
}
HLE(gx2, GX2GetCurrentDisplayList) {
    const Recording* rec = recording();
    const uint32 start = rec ? rec->start : 0;
    if (arg(c, 0)) st32(arg(c, 0), start);
    if (arg(c, 1)) st32(arg(c, 1), start ? rec->end - rec->start : 0);
    ret(c, start != 0);
}
// A list called while another is recorded runs with that one (its blocks are noted for it); a call
// from the command stream takes the blocks of the list as they are now with it (submitted_uniforms.h).
static void call_display_list(uint32 list, uint32 size) {
    if (!submitted_uniforms_on()) {  // (this fork) the Switch's default: the call as before (no recording slot look-up)
        emit(OP_CALL, {list, size});
        return;
    }
    NATIVE_LIST_SERIAL();
    if (Recording* rec = recording(); rec && rec->start) {
        if (submitted_uniforms_on()) g_rec_calls[rec - g_recs].push_back(list);
#ifdef WWHD_DECOMP_FAST
        if (drawoff::c2_notes()) drawoff::nested_call(list);  // (its vertex ranges join this list's: drawoff/drawoff.h)
#endif
        emit(OP_CALL, {list, size});
        return;
    }
#ifdef WWHD_DECOMP_FAST
    if (cheapib::drop_call(list, size)) return;  // (WWHD_CHEAPIB=9: a replayed painter's call)
    if (drawoff::g_trace) drawoff::note_call(list, size);
    if (drawoff::copies_on()) drawoff::list_call(list);  // (a list recorded with vertex copies in an earlier pass: drain)
    if (void* v = drawoff::vertex_snapshot(list, size)) {  // c2: the list's dynamic vertex ranges as they are now
        submitted::Snapshot* s = submit_snapshot(list, size);
        const uint64_t sp = uint64_t(uintptr_t(s)), vp = uint64_t(uintptr_t(v));
        emit_host(OP_SUBMITTED_UNIFORMS, {uint32(sp), uint32(sp >> 32), uint32(vp), uint32(vp >> 32)});
        emit(OP_CALL, {list, size});
        emit_host(OP_SUBMITTED_UNIFORMS, {});
        return;
    }
#endif
    submitted::Snapshot* s = submit_snapshot(list, size);
    if (s) emit_host(OP_SUBMITTED_UNIFORMS, {uint32(uintptr_t(s)), uint32(uint64_t(uintptr_t(s)) >> 32)});
    emit(OP_CALL, {list, size});
    if (s) emit_host(OP_SUBMITTED_UNIFORMS, {});
}
#ifdef WWHD_DECOMP_FAST
// drawoff c2 (gx2_resources.cpp GX2SetAttribBuffer outside lists): the bind's copy goes to the render thread in order
void gx2::drawoff_vertex_overlay(void* v) {
    if (!v) return;
    const uint64_t vp = uint64_t(uintptr_t(v));
    emit_host(OP_SUBMITTED_UNIFORMS, {0u, 0u, uint32(vp), uint32(vp >> 32), 1u});
}
#endif
HLE(gx2, GX2CallDisplayList) { NATIVE_COVERAGE(kCallList, c->lr, 1, arg(c, 0)); call_display_list(arg(c, 0), arg(c, 1)); }
HLE(gx2, GX2DirectCallDisplayList) { NATIVE_COVERAGE(kCallList, c->lr, 1, arg(c, 0)); call_display_list(arg(c, 0), arg(c, 1)); }

// ---------------------------------------------------------------- draws
// (native_coverage.h: a draw recorded into a display list counts as "list")
#ifdef WWHD_NATIVE_DRAW
#define COVERAGE_DRAW(count_, mesh_)                                                                              \
    do {                                                                                                          \
        if (native_draw::coverage::on()) {                                                                        \
            const Recording* r_ = recording();                                                                    \
            native_draw::coverage::op(r_ && r_->start ? native_draw::coverage::kList : native_draw::coverage::kDraw, \
                                      c->lr, count_, mesh_);                                                      \
        }                                                                                                         \
    } while (0)
#else
#define COVERAGE_DRAW(count_, mesh_) ((void)0)
#endif
HLE(gx2, GX2DrawEx) { COVERAGE_DRAW(arg(c, 1), arg(c, 2)); mod_actor_shadow_proof::draw_submitted(arg(c,1));emit(OP_DRAW, {arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3)}); }
HLE(gx2, GX2DrawIndexedEx) { COVERAGE_DRAW(arg(c, 1), arg(c, 3)); mod_actor_shadow_proof::draw_submitted(arg(c,1));emit(OP_DRAW_INDEXED, {arg(c, 0), arg(c, 1), arg(c, 2), arg(c, 3), arg(c, 4), arg(c, 5)}); }

// ---------------------------------------------------------------- clears and copies
static float farg(Cpu* c, int i) { return (float)c->f[1 + i].ps0; }
// Struct parameters are copied into the command (as GX2 encodes them into the command buffer):
// games reuse one GX2ColorBuffer/GX2DepthBuffer and change its view between calls, also while
// recording display lists that run later.
static void put_struct(std::vector<uint32>& p, uint32 addr, uint32 words) {
    size_t at = p.size();
    p.resize(at + words);
    if (addr) memcpy(&p[at], mem::ptr(addr), words * 4);
}
HLE(gx2, GX2ClearColor) {
    NATIVE_COVERAGE(kClear, c->lr, 1, 0);
    std::vector<uint32> p;
    put_struct(p, arg(c, 0), kColorBufferWords);
    for (int i = 0; i < 4; i++) p.push_back(fbits(farg(c, i)));
    emit(OP_CLEAR_COLOR, p.data(), (uint32)p.size());
}
HLE(gx2, GX2ClearDepthStencilEx) {
    NATIVE_COVERAGE(kClear, c->lr, 1, 0);
    std::vector<uint32> p;
    put_struct(p, arg(c, 0), kDepthBufferWords);
    p.insert(p.end(), {fbits(farg(c, 0)), arg(c, 1) & 0xFF, arg(c, 2)});
    emit(OP_CLEAR_DEPTH, p.data(), (uint32)p.size());
}
HLE(gx2, GX2ClearBuffersEx) {
    NATIVE_COVERAGE(kClear, c->lr, 1, 0);
    std::vector<uint32> p;
    put_struct(p, arg(c, 0), kColorBufferWords);
    put_struct(p, arg(c, 1), kDepthBufferWords);
    p.insert(p.end(), {fbits(farg(c, 0)), fbits(farg(c, 1)), fbits(farg(c, 2)), fbits(farg(c, 3)), fbits(farg(c, 4)),
                       arg(c, 2) & 0xFF, arg(c, 3)});
    emit(OP_CLEAR_BUFFERS, p.data(), (uint32)p.size());
}
HLE(gx2, GX2SetClearDepthStencil) {
    auto* db = (GX2::GX2DepthBuffer*)mem::ptr(arg(c, 0));
    db->clearDepth = farg(c, 0);
    db->clearStencil = arg(c, 1) & 0xFF;
}
HLE(gx2, GX2CopySurface) {
    NATIVE_COVERAGE(kCopy, c->lr, 1, 0);
    // debug: WWHD_COPYDBG=1 logs each copy as issued (thread, caller, source and destination images)
    static const bool dbg = getenv("WWHD_COPYDBG") != nullptr;
    if (dbg)
        LOG("[copydbg] issue t=%.3f thread %08X lr %08X src %08X img %08X dst %08X img %08X size %X", timebase::now() / (double)timebase::kTicksPerSec,
            threads::current_thread(), c->lr, arg(c, 0), ld32(arg(c, 0) + 0x24), arg(c, 3), ld32(arg(c, 3) + 0x24), ld32(arg(c, 3) + 0x20));
    std::vector<uint32> p;
    put_struct(p, arg(c, 0), kSurfaceWords);
    p.insert(p.end(), {arg(c, 1), arg(c, 2)});
    put_struct(p, arg(c, 3), kSurfaceWords);
    p.insert(p.end(), {arg(c, 4), arg(c, 5)});
    emit(OP_COPY_SURFACE, p.data(), (uint32)p.size());
    // The copy is complete when GX2CopySurface returns: the game uses the result (and frees the
    // surfaces) right away. agl's tile-mode conversion (027B5EEC) copies into a temporary surface,
    // OSBlockMoves it back and frees it at once; executed later on the render thread, the copy
    // wrote into the freed memory after the heap had reused it (boot crash: agl shader program
    // array 21EFE28C, program 0's +0x7c zeroed). Not for display lists (they run when called).
    if (Recording* rec = recording(); !rec || !rec->start) {
        BlockingScope b;
        render_sync(kSyncCopySurface);
    }
}
namespace interp { void dump_pass_copy(uint32_t lr, uint32_t target); }
HLE(gx2, GX2CopyColorBufferToScanBuffer) {
    NATIVE_COVERAGE(kCopy, c->lr, 1, 1);
    interp::dump_pass_copy(c->lr, arg(c, 1));  // (test aid WWHD_DUMP_PASS: the TV image's pass)
    std::vector<uint32> p;
    put_struct(p, arg(c, 0), kColorBufferWords);
    p.push_back(arg(c, 1));
    emit(OP_COPY_TO_SCAN, p.data(), (uint32)p.size());
}
HLE(gx2, GX2ExpandAAColorBuffer) { NATIVE_COVERAGE(kExpand, c->lr, 1, 0); emit(OP_EXPAND_COLOR, {arg(c, 0)}); }
HLE(gx2, GX2ExpandDepthBuffer) { NATIVE_COVERAGE(kExpand, c->lr, 1, 1); emit(OP_EXPAND_DEPTH, {arg(c, 0)}); }
HLE(gx2, GX2Invalidate) { emit(OP_INVALIDATE, {arg(c, 0), arg(c, 1), arg(c, 2)}); }

// ---------------------------------------------------------------- submission and presentation
HLE(gx2, GX2Flush) { emit_host(OP_FLUSH, {}); }
HLE(gx2, GX2DrawDone) {
    BlockingScope b;
    emit_host(OP_DRAW_DONE, {});
#ifdef WWHD_DECOMP_FAST
    if (drawoff::g_census) drawoff::census_dd();
    if (drawoff::defer_draw_done(c->lr)) {  // (WWHD_DRAWOFF=1: waited for before the next painter)
        ret(c, 1);
        return;
    }
#endif
    render_sync(kSyncDrawDone);
#ifdef WWHD_DECOMP_FAST
    if (drawoff::g_census) drawoff::draw_done_returned();
#endif
    ret(c, 1);
}
namespace dtrace { void on_swap(uint64_t swap, uint64_t steps); }
namespace test_aids { uint64_t origin_step(); }  // test_aids.cpp: the scenario origin (0 before it)
HLE(gx2, GX2SwapScanBuffers) {
#ifdef WWHD_DECOMP_FAST
    if (drawoff::g_trace || drawoff::g_census) drawoff::note_swap();
#endif
#ifdef WWHD_NATIVE_DRAW
    if (native_draw::coverage::on()) native_draw::coverage::swap();
    native_draw::j3ddesc::game_swap();
#endif
    const uint64_t watchSwap = g_watch_swaps.fetch_add(1, std::memory_order_relaxed) + 1;
    // test aid for the watchdog: WWHD_TEST_HANG_AT=<swap>:<seconds> stops the game's thread in that swap
    static const std::pair<uint64_t, unsigned> hangAt = [] {
        const char* e = getenv("WWHD_TEST_HANG_AT");
        unsigned long long at = 0;
        unsigned secs = 0;
        if (e && sscanf(e, "%llu:%u", &at, &secs) == 2) return std::pair<uint64_t, unsigned>{at, secs};
        return std::pair<uint64_t, unsigned>{0, 0};
    }();
    if (hangAt.first && watchSwap == hangAt.first) {
        LOG("[test] WWHD_TEST_HANG_AT: the game's thread stops for %u s at swap %llu", hangAt.second, (unsigned long long)watchSwap);
        std::this_thread::sleep_for(std::chrono::seconds(hangAt.second));
    }
    // debug: WWHD_TRACE_SWAP=n logs the guest call chain of the first n swaps
    static int trace = getenv("WWHD_TRACE_SWAP") ? atoi(getenv("WWHD_TRACE_SWAP")) : 0;
    if (trace > 0) {
        trace--;
        char buf[256];
        int n = snprintf(buf, sizeof buf, "[gx2] swap from lr=%08X", c->lr);
        uint32_t sp = c->r[1];
        for (int i = 0; i < 8 && sp; i++) {
            uint32_t prev = ld32(sp);
            if (!prev || prev <= sp) break;
            n += snprintf(buf + n, sizeof buf - n, " <- %08X", ld32(prev + 4));
            sp = prev;
        }
        LOG("%s", buf);
    }
    gfx::display_read_gamepad_ui(); // read-only; no guest reads outside auto or a pending pause view
    float a = aspect::on_swap();  // aspect ratio of the next frame (game projections, render targets)
    uint32 ab;
    memcpy(&ab, &a, 4);
    // debug: WWHD_DEBUG_FRAME_MS=n adds n ms of work to every frame on the game thread (frame pacing tests
    // on a fast machine, e.g. WWHD_RELAXED_VSYNC with frames just over two vblanks)
    if (static const int d = getenv("WWHD_DEBUG_FRAME_MS") ? atoi(getenv("WWHD_DEBUG_FRAME_MS")) : 0; d) {
        auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(d);
        while (std::chrono::steady_clock::now() < until) {}
    }
    // the frame drew no new logic step (an interpolation hold pass): for the render-thread profiler
    static uint64_t lastSteps = ~0ull;
    const uint64_t steps = interp::logic_steps();
    const bool hold = steps == lastSteps;
    lastSteps = steps;
    {
        static const bool load = getenv("WWHD_TEST_GAME_LOAD_MS") != nullptr;
        if (load) test_frame_load("WWHD_TEST_GAME_LOAD_MS", hold);
    }
    // Opt-in correctness capture: select the guest frame before it enters
    // the asynchronous render queue. Renderer-frame parity is not a game clock.
    static const char* captureCounter = getenv("WWHD_TEST_CAPTURE_LOAD_COUNTER");
    static const char* captureStep = getenv("WWHD_TEST_CAPTURE_LOAD_STEP");
    bool capture = false;
    // the last full-state load; without one, a portable state's first frame in its stage (fixed seed)
    const bool fullLoad = ss::last_load_frame() != 0;
    const uint64_t loaded = fullLoad ? ss::last_load_frame() : ss::seeded_arrival_frame();
    if ((captureCounter || captureStep) && loaded) {
        static uint64_t capturedLoad = 0;
        const uint32_t counter = ld32(GD(0x101FF560));
        const uint64_t offset = captureStep ? steps - (fullLoad ? ss::last_load_step() : ss::seeded_arrival_step())
                                            : uint32_t(counter - (fullLoad ? ss::last_load_counter() : ss::seeded_arrival_counter()));
        const uint64_t target = strtoull(captureStep ? captureStep : captureCounter, nullptr, 10);
        if (capturedLoad != loaded && !hold && offset == target) {
            capturedLoad = loaded;
            capture = true;
            LOG("[test] capture at loaded %s +%llu (game counter %08X), full pass",
                captureStep ? "logic step" : "game counter",(unsigned long long)offset,counter);
        }
    }
    // (this fork, #67) lockstep frame hashes: this logic step's picture is hashed (the tag goes before its swap)
    if (!hold && lockstep::armed()) {
        uint32_t t[lockstep::kTagWords];
        if (lockstep::game_swap(steps, t)) emit_host(OP_LOCKSTEP, {t[0], t[1], t[2], t[3], t[4], t[5]});
    }
    static const bool observeSwap = present_observer::enabled();
    uint64_t observedSwap = 0;
    // even frame delivery (interp.h frame_interval_ns): the frame's intended distance to the
    // previous one travels with its swap (ns; 0: present it as soon as it is ready)
    const uint32_t interval = uncapped_benchmark() ? 0u : uint32_t(std::clamp<int64_t>(interp::frame_interval_ns(), 0, 1'000'000'000));
    if (observeSwap) {
        std::lock_guard<std::mutex> lk(g_flip_mutex);
        if (g_swap_count == UINT64_MAX) present_observer::fail("diagnostic swap ID overflow");
        else observedSwap = g_swap_count + 1;
    }
    // test aid WWHD_DUMP_PASS (gfx/capture_schedule.h): the frame dump is chosen here, on the pass that drew it,
    // and travels with the swap (word 6: step + 1); the renderers then dump only this
    static const int dumpPass = gfx::capture_schedule::pass_select(getenv("WWHD_DUMP_PASS"));
    if (dumpPass != -2) {
        static const auto dumpSteps = gfx::capture_schedule::parse(getenv("WWHD_DUMP_FRAMES"));
        // WWHD_DUMP_PASS_ORIGIN=1: steps counted from the scenario origin (nothing before it): the same steps of the
        // scenario in every run, wherever a state load lands
        static const bool fromOrigin = fixed_seed::enabled_value(getenv("WWHD_DUMP_PASS_ORIGIN"));
        uint64_t drawn = 0, at = 0;
        bool due = interp::dump_pass_take(dumpPass, &drawn);  // (the image's pass and step: interp.cpp)
        if (due && fromOrigin) {
            const uint64_t origin = test_aids::origin_step();
            due = origin && drawn >= origin;
            at = drawn - origin;
        } else if (due) {
            at = fixed_seed::step_clock() ? fixed_seed::script_frame(0) - (steps - drawn) : drawn;
        }
        due = due && gfx::capture_schedule::contains(dumpSteps, at);
        emit_host(OP_SWAP, {ab, hold ? 1u : 0u, capture ? 1u : 0u, uint32_t(observedSwap), uint32_t(observedSwap >> 32),
                            interval, due ? uint32_t(at + 1) : 0u});
    } else if (observeSwap) {
        // Explicit ID travels with this command; never sample mutable producer
        // counters or drawable-acquisition timing on the render thread.
        emit_host(OP_SWAP, {ab, hold ? 1u : 0u, capture ? 1u : 0u,
                           uint32_t(observedSwap), uint32_t(observedSwap >> 32), interval});
    } else if (interval) emit_host(OP_SWAP, {ab, hold ? 1u : 0u, capture ? 1u : 0u, 0u, 0u, interval});
    else if (capture) emit_host(OP_SWAP, {ab, hold ? 1u : 0u, 1u});
    else emit_host(OP_SWAP, {ab, hold ? 1u : 0u});
    {
        std::lock_guard<std::mutex> lk(g_flip_mutex);
        update_flips();
        g_swap_count++;
        if (observeSwap && (!observedSwap || observedSwap != g_swap_count))
            present_observer::fail("diagnostic swap ID ordering/reset mismatch");
        g_pending_flips.push_back({g_swap_count, std::chrono::steady_clock::now(), !hold});
    }
#ifdef WWHD_DECOMP_FAST
    g_c2_swapped = true;
    drawoff::note_swap_script(g_swap_count, ld32(GD(0x101FF560)));  // (test: dump names, drawoff.h; mTimer)
#endif
    if (latency_test::on()) latency_test::game_swap(g_swap_count);  // (test: latency_test.h)
    // depth peeks of this frame (the sun's glare test) are answered before the game's next step reads
    // them, as on the Wii U (gfx/depth_peek.h)
    gfx::depth_peek::wait_answered();
    dtrace::on_swap(g_swap_count, steps);
    // debug: WWHD_LOG_SLOW_SWAP=ms logs swaps that came more than ms after the previous one
    static const double slow_ms = getenv("WWHD_LOG_SLOW_SWAP") ? atof(getenv("WWHD_LOG_SLOW_SWAP")) : 0;
    if (slow_ms > 0) {
        static auto prev = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(now - prev).count();
        prev = now;
        if (ms > slow_ms) LOG("[gx2] slow swap %llu: %.1f ms", (unsigned long long)g_swap_count, ms);
    }
    // Console/file output is synchronous: routine performance reporting must not
    // introduce a stall on the game thread during ordinary play.
    static const bool report_stats = getenv("WWHD_VK_STATS") || getenv("WWHD_LOG_FLIP_PACING") || getenv("WWHD_SCHED_STATS");
    if (report_stats && g_swap_count % 300 == 1) {
        static auto last = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        double s = std::chrono::duration<double>(now - last).count();
        last = now;
        static uint64_t lastLate = 0;
        static uint64_t lastCommands = 0;
        const uint64_t commands = g_progress.commands.load(std::memory_order_relaxed);
        uint64_t publishes, wakes, staged, merged, recorded;
        staging_stats(publishes, wakes, staged, merged, recorded);
        LOG("[gx2] frame %llu, %.1f swaps/s, swap interval %u, late frames flipped at once %llu; "
            "%.0f GX2 commands per frame executed; per frame: %.0f GX2 calls recorded into display lists, %.0f staged "
            "by the main thread, %.0f register writes merged into the command before (WWHD_GX2_COALESCE), %.0f "
            "hand-overs to the render thread (%.0f woke it)",
            (unsigned long long)g_swap_count, 300 / s, g_swap_interval.load(std::memory_order_relaxed),
            (unsigned long long)(g_late_flips - lastLate),
            double(commands - lastCommands) / 300.0, double(recorded) / 300.0,
            double(staged) / 300.0, double(merged) / 300.0, double(publishes) / 300.0, double(wakes) / 300.0);
        lastCommands = commands;
        lastLate = g_late_flips;
        // WWHD_SCHED_STATS=1: report here, every 300 frames; =2: the scheduler thread reports every 5 s
        // (not both: two reporters split each other's measuring spans)
        static const char* sched = getenv("WWHD_SCHED_STATS");
        if (sched && atoi(sched) != 2) threads::report_sched();
    }
}
HLE(gx2, GX2GetSwapStatus) {
    std::lock_guard<std::mutex> lk(g_flip_mutex);
    update_flips();
#ifdef WWHD_DECOMP_FAST
    // drawoff c2 (drawoff/drawoff.h): one swap in flight counts as flipped, so sead's waitForSwap ends with the
    // flips one swap behind (the cap); further behind, the game waits as before
    if (const uint32_t ahead = drawoff::swaps_ahead(); ahead && g_swap_count > g_flip_count && g_swap_count - g_flip_count <= ahead) {
        drawoff::c2_note(1);
        if (arg(c, 0)) st32(arg(c, 0), (uint32)(g_flip_count + g_count_offset));
    } else
#endif
    if (arg(c, 0)) st32(arg(c, 0), (uint32)(g_swap_count + g_count_offset));
    if (arg(c, 1)) st32(arg(c, 1), (uint32)(g_flip_count + g_count_offset));
    if (arg(c, 2)) st64(arg(c, 2), timebase::to_guest(g_last_flip_time));
    if (arg(c, 3)) st64(arg(c, 3), timebase::guest_now());
}
HLE(gx2, GX2SetSwapInterval) { g_swap_interval.store(std::max<uint32>(arg(c, 0), 1), std::memory_order_relaxed); }
HLE(gx2, GX2WaitForVsync) {
    fprof::Scope fprofVsync(fprof::kMainWait);  // (frame_profile.h: the flip / display wait)
#ifdef WWHD_VK_SMOOTH
    struct VsyncRow {  // (gfx/vulkan/frame_breakdown.h)
        int64_t start = gfxvk::frame_breakdown::enabled() ? int64_t(gfxvk::frame_breakdown::now_ns()) : 0;
        ~VsyncRow() { if (start) gfxvk::frame_breakdown::game_vsync(start, int64_t(gfxvk::frame_breakdown::now_ns())); }
    } vsyncRow;
#endif
    if(uncapped_benchmark()) {
        BlockingScope b;
        // The queue fence follows earlier swaps, whose presentation path waits
        // for GPU completion. Never wait while holding the flip mutex.
        render_sync(kSyncVsyncUncapped);
        std::lock_guard<std::mutex> lk(g_flip_mutex);
        update_flips();
        return;
    }
#ifdef WWHD_DECOMP_FAST
    // (c2: the part of the wait before the awaited flip is due, the display's pacing, leaves interp's pass cost,
    // drawoff.h take_flip_wait_ns. The part after it, a frame the render thread has not finished yet, is the pass's
    // cost: left out too, a render thread slower than the game hid its frames' cost, interp planned in-between frames
    // that did not fit and the logic steps came late: 28.9 steps a second on the phone.)
    struct C2FlipWait {
        int64_t t = 0, due = INT64_MAX;  // due: when the oldest pending flip is due (none: the whole wait is pacing)
        C2FlipWait() {
            if (!drawoff::c2()) return;
            t = steady_ns();
            std::lock_guard<std::mutex> lk(g_flip_mutex);
            if (drawoff::render_cost() && !g_pending_flips.empty())  // (WWHD_DRAWOFF_RENDER_COST=0: all left out)
                due = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          tick_time(flip_due(g_pending_flips.front())).time_since_epoch()).count();
        }
        ~C2FlipWait() { if (t) drawoff::add_flip_wait_ns(std::clamp<int64_t>(due - t, 0, steady_ns() - t)); }
    } c2FlipWait;
    // drawoff c2 (drawoff/drawoff.h): the first vsync wait after a swap (sead's waitForSwap) returns at once while
    // the flips are at most one swap behind; any further wait is the vsync wait it always was
    if (g_c2_swapped) {
        g_c2_swapped = false;
        if (const uint32_t ahead = drawoff::swaps_ahead()) {
            std::lock_guard<std::mutex> lk(g_flip_mutex);
            update_flips();
            if (g_swap_count - g_flip_count <= ahead) {
                drawoff::c2_note(0);
                return;
            }
        }
    }
#endif
#ifdef WWHD_HAS_VULKAN
    static const bool readyFlipWait = [] {
        const char* value = getenv("WWHD_VK_READY_FLIP_WAIT");
        return render::vulkan() && value && !strcmp(value, "1");
    }();
    if(readyFlipWait) {
        bool eligible = false, needsSync = false;
        {
            std::lock_guard<std::mutex> lk(g_flip_mutex);
            if(!g_pending_flips.empty()) {
                const auto& front = g_pending_flips.front();
                const uint64_t at = flip_due(front);
                eligible = at <= vsync_index();
                if(eligible) needsSync = render::frames_completed() < front.swap;
            }
        }
        if(eligible) {
            if(needsSync) {
                BlockingScope b;
                render_sync(kSyncVsyncFlip); // Queued swap completion; never hold flip mutex.
            }
            std::lock_guard<std::mutex> lk(g_flip_mutex);
            update_flips(); // Retains minimum interval and FIFO GPU guards.
            return;
        }
    }
#endif
    static const bool preciseSleep = [] {
#ifdef WWHD_HAS_VULKAN
        // Vulkan renderer's pacing (docs/vulkan.md); the Metal renderer keeps plain sleeping
        if (!render::vulkan()) return false;
        const char* value = getenv("WWHD_VSYNC_PRECISE");
#ifdef __APPLE__
        // Avoid the measured macOS sleep overshoot; explicit zero opts out.
        return !value || atoi(value) != 0;
#else
        return value && atoi(value) != 0;
#endif
#else
        return false;
#endif
    }();
    const uint64_t granule = vsync_granule();
    const auto deadline = tick_time((vsync_index() / granule + 1) * granule);  // the next (virtual) vsync
    if (wait_for_late_flip(deadline)) return;
#ifdef WWHD_HAS_VULKAN
    static const bool readyFlipPark = [] {
        const char* value = getenv("WWHD_VK_READY_FLIP_PARK");
        return render::vulkan() && value && !strcmp(value, "1");
    }();
    vsync_park(deadline, deadline, preciseSleep,
        readyFlipPark ? ready_flip_before_resume : nullptr);
#else
    vsync_park(deadline, deadline, preciseSleep);
#endif
    std::lock_guard<std::mutex> lk(g_flip_mutex);
    update_flips();
    static uint64_t calls = 0;
    if (getenv("WWHD_LOG_VSYNC") && ++calls % 60 == 0)
        LOG("[gx2] vsync %llu: swaps %llu flips %llu pending %zu", (unsigned long long)vsync_index(),
            (unsigned long long)g_swap_count, (unsigned long long)g_flip_count, g_pending_flips.size());
}

// scan buffers: the game renders into its own color buffers and copies to "scan buffers";
// the renderer presents whatever was copied to the TV target.
// (buffer, size, mode, surfaceFormat, bufferingMode): an sRGB format means scan-out applies the encoding
HLE(gx2, GX2SetTVBuffer) {
    // mode: GX2TVRenderMode (1/2 = 480p, 3 = 720p, 5 = 1080p)
    LOG("[gx2] TV buffer format %X, mode %u", arg(c, 3), arg(c, 2));
    render::set_tv_format(arg(c, 3), true);
}
HLE(gx2, GX2SetDRCBuffer) { render::set_tv_format(arg(c, 3), false); }
HLE(gx2, GX2SetTVScale) {}
HLE(gx2, GX2SetDRCScale) {}
HLE(gx2, GX2SetTVEnable) {}
HLE(gx2, GX2SetDRCEnable) {}
HLE(gx2, GX2CalcTVSize) {
    // (mode, format, bufferingMode, uint32* size, bool* scaleNeeded)
    uint32 mode = arg(c, 0), buffers = std::max<uint32>(arg(c, 2), 1);
    uint32 w = mode >= 5 ? 1920 : mode <= 2 ? 854 : 1280, h = mode >= 5 ? 1080 : mode <= 2 ? 480 : 720;
    st32(arg(c, 3), w * h * 4 * buffers);
    st32(arg(c, 4), 0);
}
HLE(gx2, GX2CalcDRCSize) {
    st32(arg(c, 3), 854 * 480 * 4 * std::max<uint32>(arg(c, 2), 1));
    st32(arg(c, 4), 0);
}

// ---------------------------------------------------------------- misc queries
HLE(gx2, GX2TempGetGPUVersion) { ret(c, 2); }
HLE(gx2, GX2CalcGeometryShaderInputRingBufferSize) { ret(c, arg(c, 0) * 4 * 0x1000); }
HLE(gx2, GX2CalcGeometryShaderOutputRingBufferSize) { ret(c, arg(c, 0) * 4 * 0x1000); }
HLE(gx2, GX2CalcFetchShaderSizeEx) {
    uint32 n = arg(c, 0);
    uint32 cf = ((((n + 15) / 16) + 1) * 8 + 0xF) & ~0xFu;
    ret(c, std::max<uint32>(cf + n * 16, 16 + n * 16));
}
HLE(gx2, GX2GPUTimeToCPUTime) { ret64(c, arg64(c, 3)); }
HLE(gx2, GX2SampleTopGPUCycle) { if (arg(c, 0)) st64(arg(c, 0), timebase::guest_now()); }
HLE(gx2, GX2SampleBottomGPUCycle) { if (arg(c, 0)) st64(arg(c, 0), timebase::guest_now()); }

// ---------------------------------------------------------------- save states

// the game is frozen between frames: finish all queued GPU work and let pending flips execute, so no
// command reads guest memory while it is replaced and the swap/flip counts agree
void gx2_ss_drain() {
    emit_host(OP_DRAW_DONE, {1});  // full GPU wait, also with lazy DrawDone
    render_sync(kSyncSaveState);
    for (int i = 0; i < 300; i++) {
        {
            std::lock_guard<std::mutex> lk(g_flip_mutex);
            update_flips();
            if (g_pending_flips.empty()) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    LOG("[savestate] flips still pending after 300 ms");
}

void gx2_ss_save(ss::Writer& w) {
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    shadow_flush();  // the saved active context must hold the live register file
    w.u32(kNumRegs);
    w.bytes(g_regs, sizeof g_regs);
    uint32 active = 0;
    std::vector<uint32> keys;
    for (auto& [k, v] : g_contexts) {
        keys.push_back(k);
        if (g_shadow == v.data()) active = k;
    }
    std::sort(keys.begin(), keys.end());
    w.u32((uint32)keys.size());
    for (uint32 k : keys) {
        w.u32(k);
        w.u32((uint32)g_contexts[k].size());
        w.bytes(g_contexts[k].data(), g_contexts[k].size() * 4);
    }
    w.u32(active);
    w.u32(g_swap_interval.load(std::memory_order_relaxed));
    std::lock_guard<std::mutex> fl(g_flip_mutex);
    w.u64(g_swap_count + g_count_offset);
}

bool gx2_ss_validate(ss::Reader r, std::string& why) {
    if (!ss::metadata::gx2(r,kNumRegs)) { why = "corrupt gx2 section"; return false; }
    return true;
}

bool gx2_ss_check(ss::Reader r, std::string& why) {
    if (!gx2_ss_validate(r,why)) return false;
    if (r.u32() != kNumRegs) { why = "GX2 register file size differs"; return false; }
    return r.ok;
}

void gx2_ss_load(ss::Reader& r) {
    std::lock_guard<std::recursive_mutex> lk(g_exec_mutex);
    r.u32();
    r.bytes(g_regs, sizeof g_regs);
    forward::note(0, g_regs, kNumRegs);
    draw_batch::state_broken() = true;  // (deko3d, 6.3) every register was just rewritten
    draw_batch::immediate_broken() = true;
    g_register_blocks = {};
    g_register_blocks.include(g_regs);
    g_contexts.clear();
    uint32 n = r.u32();
    for (uint32 i = 0; i < n && r.ok; i++) {
        uint32 k = r.u32(), words = r.u32();
        auto& v = g_contexts[k];
        v.resize(words);
        r.bytes(v.data(), (size_t)words * 4);
        if (words == kNumRegs) g_register_blocks.include(v.data());
    }
    uint32 active = r.u32();
    auto it = g_contexts.find(active);
    g_shadow = active && it != g_contexts.end() ? it->second.data() : nullptr;
    shadow_clear_dirty();
    // saved active contexts (especially states made before the sparse shadow) may not have a shadow
    // equal to the live register file: use the range flush until the next context restore
    g_shadowExact = false;
    bump_all_categories();
    g_shader_state_gen++;
    note_full_state_change();
    g_shader_regs_gen++;
    ++g_alu_bank_seq[0];
    ++g_alu_bank_seq[1];  // save-state load rewrote the register file (R2)
    g_swap_interval.store(std::max<uint32>(r.u32(), 1), std::memory_order_relaxed);
    stereo::layoutDrawDepth = 0;
    uint64_t guest_swaps = r.u64();
    {
        std::lock_guard<std::mutex> fl(g_flip_mutex);
        g_count_offset = (int64_t)guest_swaps - (int64_t)g_swap_count;
    }
    render::ss_reset();  // the renderer forgets surface contents and shader memos (Vulkan)
    g_dl_index.clear();  // lists recorded before the load say nothing about the loaded ones
    set_active_snapshot(nullptr);
}
