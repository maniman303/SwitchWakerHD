/* Espresso (Wii U PowerPC) CPU state and helpers used by recompiled code.
 *
 * Guest memory is a 4 GiB window mapped at a fixed host address, so a guest
 * effective address converts to a host pointer with a single add.
 */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __SWITCH__
/* Horizon has no fixed-address mappings and a 39-bit address space: the window is placed at
 * start-up (core.cpp). The asm read has no memory dependencies, so the compiler keeps the base in
 * a register across guest stores instead of reloading a global after each one. */
extern uint8_t* ppc_mem_base_var;
#if defined(PPC_BASE_REG) && !defined(__cplusplus)
/* WWHD_SWITCH_BASE_REG (experimental): the generated code reads the base from x28. Every file of the
 * program is compiled not to use x28 (-ffixed-x28); it is callee-saved, so the libraries keep it;
 * guest_call sets it before game code runs (core.cpp GuestBaseScope). The asm read below was repeated
 * in every basic block that touches guest memory (1,470 times in the hottest file). */
register uint8_t* ppc_mem_base_reg __asm__("x28");
static inline __attribute__((always_inline)) uint8_t* ppc_mem_base(void) { return ppc_mem_base_reg; }
#else
static inline __attribute__((always_inline)) uint8_t* ppc_mem_base(void) {
    uint8_t* p;
    __asm__("adrp %0, ppc_mem_base_var\n\tldr %0, [%0, :lo12:ppc_mem_base_var]" : "=r"(p));
    return p;
}
#endif
#define PPC_MEM_BASE (ppc_mem_base())
#elif defined(__ANDROID__) || (defined(__linux__) && defined(__aarch64__))
/* arm64 Linux kernels (Android, Raspberry Pi OS and other 4K-page configurations) often have a 39-bit
   user address space (512 GiB), where 32 TiB is out of reach: stay well below it (64 GiB) */
#define PPC_MEM_BASE ((uint8_t*)0x1000000000ull)
#else
#define PPC_MEM_BASE ((uint8_t*)0x200000000000ull)
#endif

typedef struct Cpu {
    uint32_t r[32];
    uint32_t lr, ctr;
    uint8_t cr[32];         /* one byte per CR bit; bit 4n+0 = crN.lt, +1 gt, +2 eq, +3 so */
    uint8_t xer_so, xer_ov, xer_ca;
    uint8_t xer_bc;
    /* the scheduler asks the thread holding this core to yield at its next function entry
     * (threads.cpp); in what was padding, so the layout (and save states) stay the same */
    volatile uint8_t preempt;
    /* the game's main thread (the runtime-call marker of the main-thread sampler reads it here: a
     * thread_local is a function call per access on the Switch) */
    uint8_t main_thread;
    /* decomp build, host-side (a state save writes 0, a load keeps the live value):
       native_depth: native calls of decompiled code now running on this Cpu (the park guard: a thread must not park
       inside one), saturating at 255 (gabi.h NativeScope restores the caller's value on exit);
       decomp_running: the decompiled function whose code runs on this Cpu, slot index + 1 (0: none): the LR of its
       guest calls (decomp.cpp call_lr). On the Cpu instead of a thread_local: Android dlopens libmain.so, where
       every thread_local access goes through bionic's dynamic TLSDESC resolver. Upstream has no Cpu::preempt and
       fits these in its padding; this fork has one more byte, so a decomp build extends Cpu and compiles the game
       code with the same WWHD_DECOMP definition. The normal build keeps its original layout. */
#if defined(WWHD_DECOMP) || defined(GABI_GAME_BUILD)
    uint8_t native_depth;
    uint16_t decomp_running;
#endif
    struct { double ps0, ps1; } f[32];
    uint32_t fpscr;
    uint32_t gqr[8];
    uint32_t res_addr, res_val; /* lwarx/stwcx. reservation */
    uint32_t pc;               /* target for indirect dispatch */
    uint32_t core;             /* host-side: which emulated core this thread runs on */
    uint32_t mod_skip;         /* guest mods: the next entry of this function runs its original code
                                  (fills former padding: sizeof(Cpu) and save states are unchanged) */
    void* thread;              /* host-side: owning guest thread object */
} Cpu;

typedef void (*PpcFunc)(Cpu*);

/* runtime entry points */
void ppc_host_call(Cpu* c, PpcFunc fn);           /* guarded native hook/site entry */
/* (this fork) a runtime hook's entry (recomp.py): on the Switch a plain call, as before (the console's crash
 * report is its own, and the guarded entry adds a frame to every hooked call); elsewhere upstream's guarded one */
#ifdef __SWITCH__
#define PPC_HOOK_CALL(c, fn) fn(c)
#else
#define PPC_HOOK_CALL(c, fn) ppc_host_call(c, fn)
#endif
#ifdef __SWITCH__
/* hidden: its address is the base of every cached target (PPC_SITE_FN); a default-visibility symbol is loaded
 * through the GOT in this -fPIC build, an extra load at each of the 15,000 indirect call sites */
__attribute__((visibility("hidden")))
#endif
void ppc_dispatch(Cpu* c);                       /* call/jump to c->pc */
/* Indirect call (bctrl/blrl) with a one-entry cache per call site: most are virtual calls that
 * always reach the same function, and the dispatch table (32 MB) costs a cache miss per lookup.
 * The entry packs the guest address (high half) and the host function as a 32-bit offset from
 * ppc_dispatch, so one 64-bit load reads a consistent pair; the table never changes once filled. */
void ppc_icall_miss(Cpu* c, uint64_t* slot);
/* Two entries per site, the latest target first: a virtual call site often alternates between a few
 * object types (one entry missed each time it changed). */
#define PPC_SITE_FN(e) ((PpcFunc)((uintptr_t)ppc_dispatch + (intptr_t)(int32_t)(uint32_t)(e)))
#define PPC_ICALL(c, t) do {                                                                       \
        static uint64_t ic_[2];                                                                    \
        uint64_t e_ = __atomic_load_n(&ic_[0], __ATOMIC_RELAXED);                                  \
        if (__builtin_expect((uint32_t)(e_ >> 32) == (t), 1))                                      \
            PPC_SITE_FN(e_)(c);                                                                    \
        else if ((uint32_t)((e_ = __atomic_load_n(&ic_[1], __ATOMIC_RELAXED)) >> 32) == (t))       \
            PPC_SITE_FN(e_)(c);                                                                    \
        else                                                                                       \
            ppc_icall_miss(c, ic_);                                                                \
    } while (0)
/* Indirect jumps (bctr: mostly virtual tail calls) remember their last target the same way:
 * PPC_IJUMP(c) is the function for c->pc, for "MUSTTAIL return PPC_IJUMP(c)(c);". Through
 * ppc_dispatch every one looked the target up in a table of 8 bytes per instruction of the game
 * (cache misses: ~1% of the main thread on the desktop). */
PpcFunc ppc_ijump_resolve(Cpu* c, uint64_t* slot);
#define PPC_IJUMP(c) ({                                                                            \
        static uint64_t ij_[2];                                                                    \
        uint64_t e_ = __atomic_load_n(&ij_[0], __ATOMIC_RELAXED), f_;                              \
        __builtin_expect((uint32_t)(e_ >> 32) == (c)->pc, 1) ? PPC_SITE_FN(e_)                     \
        : (uint32_t)((f_ = __atomic_load_n(&ij_[1], __ATOMIC_RELAXED)) >> 32) == (c)->pc           \
            ? PPC_SITE_FN(f_)                                                                      \
            : ppc_ijump_resolve((c), ij_);                                                         \
    })
void ppc_unimplemented(Cpu* c, uint32_t addr, uint32_t insn);
void ppc_trap(Cpu* c, uint32_t addr);
uint64_t ppc_timebase(void);
/* ppc_fres / ppc_frsqrte: static inline further down (worklog P4, ex espresso_fp.c) */

#define MUSTTAIL __attribute__((musttail))

/* optional guest function-entry trace (runtime switch, see runtime/src/trace.cpp) */
extern int g_ppc_trace;
void ppc_trace_enter(uint32_t addr);
/* per-core scheduling: a higher-priority thread on this core is ready, yield at the next function entry */
extern volatile int g_core_preempt[3];
void ppc_preempt(Cpu* c);
#ifdef __SWITCH__
/* no guest trace on the console: saves a load and a branch on every guest function call */
#define PPC_ENTER(a) do {                                                     \
        if (__builtin_expect(c->preempt, 0)) ppc_preempt(c);                  \
    } while (0)
/* (this fork) The function entry of a recompiled game function (recomp.py): the same check, but the slow path is a
 * tail call that starts the function again after the yield, so the function itself makes no call that needs a stack
 * frame (11,000 of the 39,700 functions built a frame, x30 saved and restored on every call, for this one cold
 * call). ppc_preempt_again (threads.cpp) yields and then runs `self` from the top. Not in the inlined copies of
 * small leaves (a tail call cannot be inlined: PPC_ENTER stays there) nor off the Switch (the desktop's
 * entry parking walks the host frames of a function that called ppc_preempt). */
void ppc_preempt_again(Cpu* c, PpcFunc self);
#define PPC_ENTER_FN(a, self) do {                                            \
        if (__builtin_expect(c->preempt, 0)) MUSTTAIL return ppc_preempt_again(c, self); \
    } while (0)
#elif defined(PPC_NO_TRACE)
/* PPC_NO_TRACE (CMake -DWWHD_PPC_TRACE=OFF): game code without the trace check, one load and branch
   less per guest call; the WWHD_* trace and watch switches then see no function entries */
#define PPC_ENTER(a) do {                                                     \
        if (__builtin_expect(g_core_preempt[c->core], 0)) ppc_preempt(c);     \
    } while (0)
#define PPC_ENTER_FN(a, self) PPC_ENTER(a)
#else
#define PPC_ENTER(a) do {                                                     \
        if (__builtin_expect(g_ppc_trace, 0)) ppc_trace_enter(a);             \
        if (__builtin_expect(g_core_preempt[c->core], 0)) ppc_preempt(c);     \
    } while (0)
#define PPC_ENTER_FN(a, self) PPC_ENTER(a)
#endif

/* Callee-saved registers held in C locals across a call (tools/recomp/leaflocal.py
 * transform_nonleaf). The Switch trusts the PowerPC EABI: callees preserve r1, r14-r31 and f14-f31.
 * Desktop builds read them again (a save state may replace a thread's registers while it waits
 * inside a call). PPC_NONLEAF_CHECK (WWHD_RECOMP_NONLEAF_CHECK=1) aborts if a callee changed one. */
#if defined(PPC_NONLEAF_CHECK)
void ppc_keep_failed(Cpu* c, int reg, uint32_t fn);
#define PPC_KEEP_R(c, n, v, fn) do { if ((c)->r[n] != (v)) ppc_keep_failed(c, n, fn); } while (0)
#define PPC_KEEP_F(c, n, v0, v1, fn) do {                                                                 \
        double a_ = (c)->f[n].ps0, b_ = (c)->f[n].ps1, x_ = (v0), y_ = (v1);                             \
        if (memcmp(&a_, &x_, 8) || memcmp(&b_, &y_, 8)) ppc_keep_failed(c, 32 + (n), fn);              \
    } while (0)
#elif defined(__SWITCH__) || defined(PPC_ELIDE_SAVED_WB)  /* PPC_ELIDE_SAVED_WB: a desktop test of the Switch's form */
#define PPC_KEEP_R(c, n, v, fn) ((void)0)
#define PPC_KEEP_F(c, n, v0, v1, fn) ((void)0)
#else
#define PPC_KEEP_R(c, n, v, fn) ((v) = (c)->r[n])
#define PPC_KEEP_F(c, n, v0, v1, fn) ((v0) = (c)->f[n].ps0, (v1) = (c)->f[n].ps1)
#endif

/* (this fork) a callee-saved register's write-back before a direct call to an ordinary game function
 * (tools/recomp/leaflocal.py ELIDE_SAVED_REGS): such a callee only saves and restores it, and the caller keeps
 * its own copy (PPC_KEEP_R above), so the Switch leaves the store out. Desktop builds read the registers again
 * after a call and keep it; so does the checking build. PPC_ELIDE_SAVED_WB: a desktop test of the Switch's form. */
#if (defined(__SWITCH__) || defined(PPC_ELIDE_SAVED_WB)) && !defined(PPC_NONLEAF_CHECK)
#define PPC_WB_SAVED(x) ((void)0)
#else
#define PPC_WB_SAVED(x) ((void)(x))
#endif
/* (this fork) The volatile registers a caller reads back after a direct call to an ordinary game function although the
 * callee cannot have written them (tools/recomp/calleeregs.py): the local is still right, so the Switch leaves the load
 * out; the desktop reads them again with the rest, as before (save states). Same switches as PPC_WB_SAVED. */
#if (defined(__SWITCH__) || defined(PPC_ELIDE_SAVED_WB)) && !defined(PPC_NONLEAF_CHECK)
#define PPC_RELOAD_SKIPPED(...)
#else
#define PPC_RELOAD_SKIPPED(...) __VA_ARGS__
#endif

/* the return address of a direct call to an ordinary game function (tools/recomp/recomp.py link):
 * the recompiled code returns with C returns, so the value matters only to guest code that reads
 * its saved copy on the stack (stack walkers: the watchdog's traces, desktop save states). The
 * Switch build leaves it out: one store, and building the constant, less per call. */
#if defined(__SWITCH__) || defined(PPC_ELIDE_LR)  /* PPC_ELIDE_LR: a desktop test of the Switch's form */
#define PPC_SET_LR(c, v) ((void)0)
#else
#define PPC_SET_LR(c, v) ((c)->lr = (v))
#endif

/* guest mods (docs/mod-sdk-v2.md; game code generated with recomp.py --mod-hooks): every function body
   checks its flag byte; a set flag means a mod hooks or replaces it, and ppc_mod_run (c->pc = the
   function) runs the mods' hooks and the replacement or the original. The mod runtime calls the
   original code by setting c->mod_skip first. Code without --mod-hooks emits no check or hook metadata. */
#if defined(__GNUC__) && !defined(_WIN32)
__attribute__((visibility("hidden")))
#endif
extern uint8_t* g_mod_hook_flags;
void ppc_mod_run(Cpu* c);
/* Do not mark this branch unlikely: Apple clang 17 can outline a cold hook
   return into an i1-returning helper, invalidating the void musttail call.
   Keep the entry branch ordinary so musttail stays in its original function. */
#define PPC_MOD_HOOK(i, a) do {                                               \
        if (g_mod_hook_flags[i]) {                                           \
            if (c->mod_skip != (a)) { c->pc = (a); MUSTTAIL return ppc_mod_run(c); } \
            c->mod_skip = 0;                                                  \
        }                                                                     \
    } while (0)

/* loop back-edge (every backward branch inside a function): a compiler barrier. Guest memory is
   shared with the other guest threads, but the generated loads are plain loads, and Cpu is
   __restrict, so without it the compiler may load a guest word once before a call-free loop and spin
   on the stale value forever: games busy-wait on locks and flags (`while (*lock == 1);`) that another
   core changes (issue #62: LLVM 16/17, e.g. Apple clang 16 of Xcode 16, turn such a wait into
   `b .`). The barrier only forces guest memory to be read again on the next iteration; the register
   file stays in host registers (it is __restrict and not an operand). */
#define PPC_LOOP() __asm__ __volatile__("" ::: "memory")

/* ---- memory ---- */
static inline uint8_t* ppc_ptr(uint32_t ea) { return PPC_MEM_BASE + ea; }
static inline uint8_t ld8(uint32_t ea) { return *ppc_ptr(ea); }
static inline uint16_t ld16(uint32_t ea) { uint16_t v; memcpy(&v, ppc_ptr(ea), 2); return __builtin_bswap16(v); }
static inline uint32_t ld32(uint32_t ea) { uint32_t v; memcpy(&v, ppc_ptr(ea), 4); return __builtin_bswap32(v); }
static inline uint64_t ld64(uint32_t ea) { uint64_t v; memcpy(&v, ppc_ptr(ea), 8); return __builtin_bswap64(v); }
/* Local diagnostic (not for releases; CMake -DWWHD_WRITE_WATCH=ON, runtime/src/guest_write_watch.cpp): every store into the
 * blocks named by WWHD_WW_WINDOWS goes through a noinline function whose return address is the exact writer. Without the
 * define these are the plain stores and the code is unchanged. */
#ifdef WWHD_WRITE_WATCH
#ifdef __cplusplus
extern "C" {
#endif
extern uint8_t wwhd_ww_bm[1u << 21]; /* one bit per 256-byte block of the guest address space */
void wwhd_ww_store(uint32_t ea, const void* bytes, unsigned n);
void wwhd_ww_note(uint32_t ea, unsigned n); /* the bytes were stored already (stwcx.): take them over with this writer */
#ifdef __cplusplus
}
#endif
static inline __attribute__((always_inline)) int wwhd_ww_block(uint32_t ea) { return wwhd_ww_bm[ea >> 11] >> ((ea >> 8) & 7) & 1; }
#define WWHD_WW_HIT(ea, n) __builtin_expect(wwhd_ww_block(ea) | wwhd_ww_block((ea) + (n) - 1), 0)
static inline __attribute__((always_inline)) void st8(uint32_t ea, uint8_t v) { if (WWHD_WW_HIT(ea, 1)) wwhd_ww_store(ea, &v, 1); else *ppc_ptr(ea) = v; }
static inline __attribute__((always_inline)) void st16(uint32_t ea, uint16_t v) { v = __builtin_bswap16(v); if (WWHD_WW_HIT(ea, 2)) wwhd_ww_store(ea, &v, 2); else memcpy(ppc_ptr(ea), &v, 2); }
static inline __attribute__((always_inline)) void st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); if (WWHD_WW_HIT(ea, 4)) wwhd_ww_store(ea, &v, 4); else memcpy(ppc_ptr(ea), &v, 4); }
static inline __attribute__((always_inline)) void st64(uint32_t ea, uint64_t v) { v = __builtin_bswap64(v); if (WWHD_WW_HIT(ea, 8)) wwhd_ww_store(ea, &v, 8); else memcpy(ppc_ptr(ea), &v, 8); }
#else
static inline void st8(uint32_t ea, uint8_t v) { *ppc_ptr(ea) = v; }
static inline void st16(uint32_t ea, uint16_t v) { v = __builtin_bswap16(v); memcpy(ppc_ptr(ea), &v, 2); }
static inline void st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(ppc_ptr(ea), &v, 4); }
static inline void st64(uint32_t ea, uint64_t v) { v = __builtin_bswap64(v); memcpy(ppc_ptr(ea), &v, 8); }
#endif

/* ---- bit casts ---- */
static inline double u64_as_f64(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static inline uint64_t f64_as_u64(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static inline float u32_as_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t f32_as_u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* ---- signalling-NaN counter (local diagnostic, CMake -DWWHD_SNAN_COUNT=ON, logs with WWHD_SNAN_COUNT=1):
 * counts every float load/store of a signalling NaN (which the host float<->double conversions used to quiet;
 * ldf32 / stf32 / psq_* now move it bit-exactly), per call site (snan_count.cpp, captures/snan.log).
 * Not compiled in by default: then these are no-ops and the code is unchanged. */
#ifdef WWHD_SNAN_COUNT
#ifdef __cplusplus
extern "C" {
#endif
extern int wwhd_snan_on;
void wwhd_snan_hit(int kind, uint32_t ea, uint64_t bits);  /* noinline: its return address is the call site */
#ifdef __cplusplus
}
#endif
enum { WWHD_SNAN_LFS = 0, WWHD_SNAN_STFS = 1, WWHD_SNAN_PSQ_L = 2, WWHD_SNAN_PSQ_ST = 3 };
static inline __attribute__((always_inline)) uint32_t snan_chk32(uint32_t b, uint32_t ea, int kind) {
    if (__builtin_expect(wwhd_snan_on, 0) && (b & 0x7FC00000u) == 0x7F800000u && (b & 0x003FFFFFu))
        wwhd_snan_hit(kind, ea, b);
    return b;
}
static inline __attribute__((always_inline)) double snan_chk64(double d, uint32_t ea, int kind) {
    if (__builtin_expect(wwhd_snan_on, 0)) {
        uint64_t b = f64_as_u64(d);
        if ((b & 0x7FF8000000000000ull) == 0x7FF0000000000000ull && (b & 0x0007FFFFFFFFFFFFull))
            wwhd_snan_hit(kind, ea, b);
    }
    return d;
}
#else
#define snan_chk32(b, ea, kind) (b)
#define snan_chk64(d, ea, kind) (d)
#endif

/* ---- single-precision float load/store: bit-exact PowerPC semantics ----
 * lfs/lfsx/lfsu/lfsux and stfs/stfsx/stfsu/stfsux are not arithmetic on the PowerPC: they move bits.
 * A host (double)float or (float)double conversion is arithmetic: it quiets a signalling NaN (the
 * clang optimizer folds some load->store pairs into plain copies and some not, so the host even did
 * it inconsistently), and (float)d rounds where stfs truncates.
 *
 * Load (PowerPC User Instruction Set Architecture, Book I v2.01, 4.6.2 "Floating-Point Load
 * Instructions", p. 96): WORD in single format becomes FRT as
 *   normalized (0 < WORD1:8 < 255) and zero / infinity / NaN (WORD1:8 = 255 or WORD1:31 = 0):
 *     FRT0:1 = WORD0:1, FRT2:4 = 3 x WORD1 (normalized: 3 x not WORD1), FRT5:63 = WORD2:31 || 29 zeros
 *     -> a NaN keeps sign and payload and stays signalling;
 *   denormalized (WORD1:8 = 0, WORD9:31 != 0): normalized into double format (exact value).
 * The IBM 750CL User's Manual (Espresso's paired-single 750 family), "Paired-Single Load and Store
 * Instructions" p. 108: psq_l with a float GQR type passes the value "directly to the register
 * without any conversion. This includes the case where the operand is a denorm."
 * For every non-NaN word the IEEE single->double conversion of the host is exact and gives the same
 * bits, so only NaNs need the bit move (one well-predicted branch).
 *
 * Store (Book I v2.01, 4.6.3 "Floating-Point Store Instructions", p. 100; 750CL Table 2-44 "Store
 * Floating-Point Single Behavior", p. 105):
 *   no denormalization required (FRS1:11 > 896 or FRS1:63 = 0; includes zero / infinity / NaN):
 *     WORD0:1 = FRS0:1, WORD2:31 = FRS5:34  (a plain bit selection: no rounding, the low 29 fraction
 *     bits are dropped (truncation), a NaN is not quieted; a value too large for single format gives
 *     the "well-defined value" Book I describes, not infinity);
 *   denormalization required (874 <= FRS1:11 <= 896): sign, exponent 0, and the mantissa 1.FRS12:63
 *     shifted right one bit at a time until the exponent is -126, WORD9:31 = frac1:23 (truncated);
 *   FRS1:11 < 874: Book I says "undefined"; the 750CL table says "denormalize and store" for a
 *     normalized double and "store zero" for a denormalized double, which both give a signed zero.
 * For every double that is exactly a single the host conversion gives the same bits, so the fast
 * path is one conversion plus a well-predicted "round trip equal" check (false for NaNs). */
#if defined(__SWITCH__) && !defined(PPC_EXACT_F32)
/* (this fork, upstream sync bfd7dd6) The Switch keeps the host conversions (main's, before upstream's bit-exact ones
 * below): those cost every lfs a NaN check and every stfs a round trip and a compare, in all of the game's code, and
 * the hot code grew from 4.4 to 6.1 MB; the main thread lost 3-5 ms a frame (docs/upstream-sync-plan.md). They
 * differ only for signalling NaNs (quieted) and doubles that are not singles (rounded, not truncated).
 * -DPPC_EXACT_F32 gives the exact ones. */
static inline uint32_t ppc_stfs_bits(double d) { return f32_as_u32((float)d); }
static inline double ppc_lfs_value(uint32_t w) { return (double)u32_as_f32(w); }
#else
static __attribute__((noinline, cold)) uint32_t ppc_stfs_bits_slow(uint64_t b) {
    uint32_t e = (uint32_t)(b >> 52) & 0x7FF;
    if (e > 896 || (b & 0x7FFFFFFFFFFFFFFFull) == 0)
        return (uint32_t)((b >> 32) & 0xC0000000u) | (uint32_t)((b >> 29) & 0x3FFFFFFFu);
    uint32_t sign = (uint32_t)(b >> 32) & 0x80000000u;
    if (e < 874) return sign;
    uint64_t frac = 0x0010000000000000ull | (b & 0x000FFFFFFFFFFFFFull); /* 1.FRS12:63, 53 bits */
    return sign | (uint32_t)(frac >> (897 - e + 29));                   /* shift 897-e: exp -> -126 */
}
/* stfs conversion: double in an FPR -> single-format word */
static inline uint32_t ppc_stfs_bits(double d) {
    float f = (float)d;
    if (__builtin_expect((double)f == d, 1)) return f32_as_u32(f);
    return ppc_stfs_bits_slow(f64_as_u64(d));
}
/* lfs conversion: single-format word -> double in an FPR */
static inline double ppc_lfs_value(uint32_t w) {
    if (__builtin_expect((w & 0x7FFFFFFFu) > 0x7F800000u, 0)) /* NaN: FRT0:1 = WORD0:1, FRT2:4 = 111 */
        return u64_as_f64(((uint64_t)(w & 0xC0000000u) << 32) | 0x3800000000000000ull |
                          ((uint64_t)(w & 0x3FFFFFFFu) << 29));
    return (double)u32_as_f32(w);
}
#endif

static inline double ldf32(uint32_t ea) { return ppc_lfs_value(snan_chk32(ld32(ea), ea, 0)); }
static inline double ldf64(uint32_t ea) { return u64_as_f64(ld64(ea)); }
static inline void stf32(uint32_t ea, double d) { st32(ea, ppc_stfs_bits(snan_chk64(d, ea, 1))); }
static inline void stf64(uint32_t ea, double d) { st64(ea, f64_as_u64(d)); }

/* ---- integer helpers ---- */
static inline uint32_t rotl32(uint32_t v, uint32_t sh) { sh &= 31; return sh ? (v << sh) | (v >> (32 - sh)) : v; }

static inline void cr_set_s(Cpu* c, int f, int32_t a, int32_t b) {
    c->cr[4 * f + 0] = a < b; c->cr[4 * f + 1] = a > b; c->cr[4 * f + 2] = a == b; c->cr[4 * f + 3] = c->xer_so;
}
static inline void cr_set_u(Cpu* c, int f, uint32_t a, uint32_t b) {
    c->cr[4 * f + 0] = a < b; c->cr[4 * f + 1] = a > b; c->cr[4 * f + 2] = a == b; c->cr[4 * f + 3] = c->xer_so;
}
static inline void cr0_rc(Cpu* c, uint32_t v) { cr_set_s(c, 0, (int32_t)v, 0); }
/* The recompiler's condition-register liveness pass (tools/recomp/crlive.py) stores only the bits
 * that are read later: m has bit 0 = lt, 1 = gt, 2 = eq, 3 = so of the field. With PPC_CR_CHECK, the
 * dropped bits get a poison value that ppc_cr_read() refuses (a check build of the recompiler). */
#ifdef PPC_CR_CHECK
#define PPC_CR_DEAD(c, i) ((c)->cr[i] = 0x55)
void ppc_cr_poisoned(Cpu* c, int bit, uint32_t addr);
static inline uint8_t ppc_cr_read(Cpu* c, int bit, uint32_t addr) {
    if (__builtin_expect(c->cr[bit] == 0x55, 0)) ppc_cr_poisoned(c, bit, addr);
    return c->cr[bit];
}
#else
#define PPC_CR_DEAD(c, i) ((void)0)
#endif
/* (2026-12-09) the compare -> branch fusion's validator (crlive.fuse_branches, a build with
 * WWHD_RECOMP_CR_FUSE=1 and WWHD_RECOMP_CR_VERIFY=1): the fused branch condition must equal the CR bit the
 * branch used to read. The store is kept in those builds, so a disagreement is a fusion bug, not a game bug. */
void ppc_cr_fusion_mismatch(Cpu* c, uint32_t addr, int fused, int stored);
static inline __attribute__((always_inline)) int ppc_cr_agree(int fused, uint8_t stored, Cpu* c, uint32_t addr) {
    if (__builtin_expect(fused != stored, 0)) ppc_cr_fusion_mismatch(c, addr, fused, stored);
    return fused;
}
static inline __attribute__((always_inline)) void cr_set_s_m(Cpu* c, int f, int32_t a, int32_t b, int m) {
    if (m & 1) c->cr[4 * f + 0] = a < b; else PPC_CR_DEAD(c, 4 * f + 0);
    if (m & 2) c->cr[4 * f + 1] = a > b; else PPC_CR_DEAD(c, 4 * f + 1);
    if (m & 4) c->cr[4 * f + 2] = a == b; else PPC_CR_DEAD(c, 4 * f + 2);
    if (m & 8) c->cr[4 * f + 3] = c->xer_so; else PPC_CR_DEAD(c, 4 * f + 3);
}
static inline __attribute__((always_inline)) void cr_set_u_m(Cpu* c, int f, uint32_t a, uint32_t b, int m) {
    if (m & 1) c->cr[4 * f + 0] = a < b; else PPC_CR_DEAD(c, 4 * f + 0);
    if (m & 2) c->cr[4 * f + 1] = a > b; else PPC_CR_DEAD(c, 4 * f + 1);
    if (m & 4) c->cr[4 * f + 2] = a == b; else PPC_CR_DEAD(c, 4 * f + 2);
    if (m & 8) c->cr[4 * f + 3] = c->xer_so; else PPC_CR_DEAD(c, 4 * f + 3);
}
static inline __attribute__((always_inline)) void cr0_rc_m(Cpu* c, uint32_t v, int m) { cr_set_s_m(c, 0, (int32_t)v, 0, m); }

static inline uint32_t ppc_divw(uint32_t a, uint32_t b) {
    if (b == 0 || (a == 0x80000000u && b == 0xFFFFFFFFu)) return ((int32_t)a < 0) ? 0xFFFFFFFFu : 0;
    return (uint32_t)((int32_t)a / (int32_t)b);
}
static inline uint32_t ppc_divwu(uint32_t a, uint32_t b) { return b ? a / b : 0; }

/* eight CR bytes (0/1, little-endian host) to eight bits, the first byte in the top bit */
static inline uint32_t ppc_cr_pack8(const uint8_t* p) {
    uint64_t x;
    memcpy(&x, p, 8);
    return (uint32_t)(((x & 0x0101010101010101ull) * 0x8040201008040201ull) >> 56);
}
static inline __attribute__((always_inline)) uint32_t ppc_mfcr(const Cpu* c) {
    return ppc_cr_pack8(c->cr) << 24 | ppc_cr_pack8(c->cr + 8) << 16 | ppc_cr_pack8(c->cr + 16) << 8 | ppc_cr_pack8(c->cr + 24);
}
static inline void ppc_mtcrf(Cpu* c, uint32_t crm, uint32_t v) {
    for (int f = 0; f < 8; f++)
        if (crm & (0x80u >> f))
            for (int b = 0; b < 4; b++) c->cr[4 * f + b] = (v >> (31 - (4 * f + b))) & 1;
}
static inline uint32_t ppc_mfxer(const Cpu* c) {
    return ((uint32_t)c->xer_so << 31) | ((uint32_t)c->xer_ov << 30) | ((uint32_t)c->xer_ca << 29) | c->xer_bc;
}
static inline void ppc_mtxer(Cpu* c, uint32_t v) {
    c->xer_so = (v >> 31) & 1; c->xer_ov = (v >> 30) & 1; c->xer_ca = (v >> 29) & 1; c->xer_bc = v & 0x7F;
}

/* lwarx / stwcx. */
static inline uint32_t ppc_lwarx(Cpu* c, uint32_t ea) {
    uint32_t raw = __atomic_load_n((uint32_t*)ppc_ptr(ea), __ATOMIC_SEQ_CST);
    c->res_addr = ea; c->res_val = raw;
    return __builtin_bswap32(raw);
}
static inline void ppc_stwcx(Cpu* c, uint32_t ea, uint32_t v) {
    int ok = 0;
    if (c->res_addr == ea) {
        uint32_t expected = c->res_val;
        ok = __atomic_compare_exchange_n((uint32_t*)ppc_ptr(ea), &expected, __builtin_bswap32(v), 0,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#ifdef WWHD_WRITE_WATCH
        if (ok && WWHD_WW_HIT(ea, 4)) wwhd_ww_note(ea, 4);
#endif
    }
    c->res_addr = 0xFFFFFFFFu;
    c->cr[0] = 0; c->cr[1] = 0; c->cr[2] = (uint8_t)ok; c->cr[3] = c->xer_so;
}

#ifdef WWHD_WRITE_WATCH
static inline __attribute__((always_inline)) void ppc_dcbz(uint32_t ea) {
    ea &= ~31u;
    if (WWHD_WW_HIT(ea, 32)) { static const uint8_t z[32] = {0}; wwhd_ww_store(ea, z, 32); }
    else memset(ppc_ptr(ea), 0, 32);
}
#else
static inline void ppc_dcbz(uint32_t ea) { memset(ppc_ptr(ea & ~31u), 0, 32); }
#endif

/* ---- floating point ---- */
static inline double round25(double d) {
    uint64_t v = f64_as_u64(d);
    v = (v & 0xFFFFFFFFF8000000ull) + (v & 0x8000000ull);
    return u64_as_f64(v);
}
static inline double to_single(double d) { return (double)(float)d; }
/* check builds (WWHD_RECOMP_SINGLE_CHECK=1): a multiplier operand the recompiler found to be single
 * precision, so round25 was left out (tools/recomp/ppc2c.py M), must come back unchanged from it */
void ppc_single_failed(uint32_t at, double v);
static inline double ppc_single_check(double v, uint32_t at) {
    if (f64_as_u64(round25(v)) != f64_as_u64(v)) ppc_single_failed(at, v);
    return v;
}

/* fcmpu / fcmpo. IEEE comparisons with a NaN are false, so lt/gt/eq need no NaN test; un is the
 * fourth outcome. FPSCR's FPCC field (which fcmp also sets) is not kept: only mffs and mcrfs read
 * it, and this game has neither (ppc2c warns when it translates one). */
static inline void cr_set_f(Cpu* c, int f, double a, double b) {
    c->cr[4 * f + 0] = a < b; c->cr[4 * f + 1] = a > b;
    c->cr[4 * f + 2] = a == b; c->cr[4 * f + 3] = (uint8_t)__builtin_isunordered(a, b);
}
/* cr_set_f storing only the bits in m (see cr_set_s_m) */
static inline __attribute__((always_inline)) void cr_set_f_m(Cpu* c, int f, double a, double b, int m) {
    if (m & 1) c->cr[4 * f + 0] = a < b; else PPC_CR_DEAD(c, 4 * f + 0);
    if (m & 2) c->cr[4 * f + 1] = a > b; else PPC_CR_DEAD(c, 4 * f + 1);
    if (m & 4) c->cr[4 * f + 2] = a == b; else PPC_CR_DEAD(c, 4 * f + 2);
    if (m & 8) c->cr[4 * f + 3] = (uint8_t)__builtin_isunordered(a, b); else PPC_CR_DEAD(c, 4 * f + 3);
}

/* The same compares for leaf functions that keep CR bits in C locals (tools/recomp/leaflocal.py):
 * lt, gt, eq, so point at the field's four locals. */
#ifdef PPC_CR_CHECK
#define PPC_CRL_DEAD(p) (*(p) = 0x55)
static inline uint8_t ppc_crl_read(Cpu* c, uint8_t v, int bit, uint32_t addr) {
    if (__builtin_expect(v == 0x55, 0)) ppc_cr_poisoned(c, bit, addr);
    return v;
}
#else
#define PPC_CRL_DEAD(p) ((void)0)
#endif
static inline __attribute__((always_inline)) void crl_set_s_m(uint8_t* lt, uint8_t* gt, uint8_t* eq, uint8_t* so,
                                                              const Cpu* c, int32_t a, int32_t b, int m) {
    if (m & 1) *lt = a < b; else PPC_CRL_DEAD(lt);
    if (m & 2) *gt = a > b; else PPC_CRL_DEAD(gt);
    if (m & 4) *eq = a == b; else PPC_CRL_DEAD(eq);
    if (m & 8) *so = c->xer_so; else PPC_CRL_DEAD(so);
}
static inline __attribute__((always_inline)) void crl_set_u_m(uint8_t* lt, uint8_t* gt, uint8_t* eq, uint8_t* so,
                                                              const Cpu* c, uint32_t a, uint32_t b, int m) {
    if (m & 1) *lt = a < b; else PPC_CRL_DEAD(lt);
    if (m & 2) *gt = a > b; else PPC_CRL_DEAD(gt);
    if (m & 4) *eq = a == b; else PPC_CRL_DEAD(eq);
    if (m & 8) *so = c->xer_so; else PPC_CRL_DEAD(so);
}
static inline __attribute__((always_inline)) void crl_set_f_m(uint8_t* lt, uint8_t* gt, uint8_t* eq, uint8_t* so,
                                                              const Cpu* c, double a, double b, int m) {
    (void)c;
    if (m & 1) *lt = a < b; else PPC_CRL_DEAD(lt);
    if (m & 2) *gt = a > b; else PPC_CRL_DEAD(gt);
    if (m & 4) *eq = a == b; else PPC_CRL_DEAD(eq);
    if (m & 8) *so = (uint8_t)__builtin_isunordered(a, b); else PPC_CRL_DEAD(so);
}
static inline __attribute__((always_inline)) void crl0_rc_m(uint8_t* lt, uint8_t* gt, uint8_t* eq, uint8_t* so,
                                                            const Cpu* c, uint32_t v, int m) {
    crl_set_s_m(lt, gt, eq, so, c, (int32_t)v, 0, m);
}
#define crl_set_s(lt, gt, eq, so, c, a, b) crl_set_s_m(lt, gt, eq, so, c, a, b, 15)
#define crl_set_u(lt, gt, eq, so, c, a, b) crl_set_u_m(lt, gt, eq, so, c, a, b, 15)
#define crl_set_f(lt, gt, eq, so, c, a, b) crl_set_f_m(lt, gt, eq, so, c, a, b, 15)
#define crl0_rc(lt, gt, eq, so, c, v) crl0_rc_m(lt, gt, eq, so, c, v, 15)

static inline uint64_t ppc_fctiwz(double d) {
    // (2026-12-09) no branch chain: the clamp and cast are the whole job. In range the cast is the identity;
    // +inf and overflow clamp to INT_MAX, -inf and underflow to INT_MIN, as PowerPC's fctiwz; a NaN becomes
    // -2^31 (fmax returns the non-NaN argument per C99) and so the same 0x80000000 the chain returned.
    const double c = __builtin_fmin(__builtin_fmax(d, -2147483648.0), 2147483647.0);
    const int32_t r = (int32_t)c;
    return 0xFFF8000000000000ull | (uint32_t)r;
}
static inline uint64_t ppc_fctiw(Cpu* c, double d) {
    switch (c->fpscr & 3) {
    case 0: d = nearbyint(d); break; /* default host mode is round-to-nearest-even */
    case 1: d = trunc(d); break;
    case 2: d = ceil(d); break;
    case 3: d = floor(d); break;
    }
    return ppc_fctiwz(d);
}
static inline double ppc_fsel(double a, double b, double cc) { return a >= 0.0 ? cc : b; }

/* Bit-exact Espresso fres / frsqrte estimates (worklog P4: moved from espresso_fp.c so the ~100 call
 * sites in game code inline them; tables/algorithm from Cemu's PPCInterpreterFPU.cpp, MPL 2.0). The
 * guest-mods host table takes their addresses (guest_mods.cpp): an address taken of a static inline
 * emits a per-TU copy, which is all that table needs. Guest-mod TUs macro-rename ppc_fres/ppc_frsqrte
 * to their own host-table wrappers before including this header, so the inline block is skipped there. */
#ifndef ppc_fres
static const struct { uint32_t offset, step; } ppc_frsqrte_table[32] = {
    {0x1a7e800, 0x568}, {0x17cb800, 0x4f3}, {0x1552800, 0x48d}, {0x130c000, 0x435},
    {0x10f2000, 0x3e7}, {0xeff000, 0x3a2},  {0xd2e000, 0x365},  {0xb7c000, 0x32e},
    {0x9e5000, 0x2fc},  {0x867000, 0x2d0},  {0x6ff000, 0x2a8},  {0x5ab800, 0x283},
    {0x46a000, 0x261},  {0x339800, 0x243},  {0x218800, 0x226},  {0x105800, 0x20b},
    {0x3ffa000, 0x7a4}, {0x3c29000, 0x700}, {0x38aa000, 0x670}, {0x3572000, 0x5f2},
    {0x3279000, 0x584}, {0x2fb7000, 0x524}, {0x2d26000, 0x4cc}, {0x2ac0000, 0x47e},
    {0x2881000, 0x43a}, {0x2665000, 0x3fa}, {0x2468000, 0x3c2}, {0x2287000, 0x38e},
    {0x20c1000, 0x35e}, {0x1f12000, 0x332}, {0x1d79000, 0x30a}, {0x1bf4000, 0x2e6},
};
static const struct { uint32_t offset, step; } ppc_fres_table[32] = {
    {0x7ff800, 0x3e1}, {0x783800, 0x3a7}, {0x70ea00, 0x371}, {0x6a0800, 0x340},
    {0x638800, 0x313}, {0x5d6200, 0x2ea}, {0x579000, 0x2c4}, {0x520800, 0x2a0},
    {0x4cc800, 0x27f}, {0x47ca00, 0x261}, {0x430800, 0x245}, {0x3e8000, 0x22a},
    {0x3a2c00, 0x212}, {0x360800, 0x1fb}, {0x321400, 0x1e5}, {0x2e4a00, 0x1d1},
    {0x2aa800, 0x1be}, {0x272c00, 0x1ac}, {0x23d600, 0x19b}, {0x209e00, 0x18b},
    {0x1d8800, 0x17c}, {0x1a9000, 0x16e}, {0x17ae00, 0x15b}, {0x14f800, 0x15b},
    {0x124400, 0x143}, {0xfbe00, 0x143},  {0xd3800, 0x12d}, {0xade00, 0x12d},
    {0x88400, 0x11a},  {0x65000, 0x11a},  {0x41c00, 0x108},  {0x20c00, 0x106},
};
static inline double ppc_frsqrte(double input) {
    uint64_t x = f64_as_u64(input);
    if ((x << 1) == 0) return u64_as_f64((x & 0x8000000000000000ull) | 0x7FF0000000000000ull);
    uint32_t e = (uint32_t)(x >> 52) & 0x7FF;
    if (e == 0x7FF) {
        if ((x & 0xFFFFFFFFFFFFFull) == 0) return (int64_t)x < 0 ? u64_as_f64(0x7FF8000000000000ull) : 0.0;
        return input;
    }
    if ((int64_t)x < 0) return u64_as_f64(0x7FF8000000000000ull);
    uint32_t idx = (uint32_t)(x >> 48) & 0x1F;
    uint32_t step_mul = (uint32_t)(x >> 37) & 0x7FF;
    int32_t sum = (int32_t)(ppc_frsqrte_table[idx].offset - ppc_frsqrte_table[idx].step * step_mul);
    e = 1023 - ((e - 1021) >> 1);
    x &= ~(0x7FFull << 52);
    x |= (uint64_t)e << 52;
    x &= ~0xFFFFFFFFFFFFFull;
    x += (uint64_t)(uint32_t)sum << 26;
    return u64_as_f64(x);
}
static inline double ppc_fres(double input) {
    uint64_t x = f64_as_u64(input);
    uint32_t idx = (uint32_t)(x >> 47) & 0x1F;
    uint32_t step_mul = (uint32_t)(x >> 37) & 0x3FF;
    uint32_t sum = ppc_fres_table[idx].offset - (ppc_fres_table[idx].step * step_mul + 1) / 2;
    uint32_t e = (uint32_t)(x >> 52) & 0x7FF;
    if (e == 0) return u64_as_f64(x | 0x7FF0000000000000ull);
    if (e == 0x7FF) {
        if ((x & 0xFFFFFFFFFFFFFull) == 0) return (int64_t)x < 0 ? u64_as_f64(0x8000000000000000ull) : 0.0;
        return input;
    }
    e = 2045 - e;
    x &= ~(0x7FFull << 52);
    x |= (uint64_t)e << 52;
    x &= ~0xFFFFFFFFFFFFFull;
    x += (uint64_t)sum << 29;
    return u64_as_f64(x);
}
#endif /* !ppc_fres macro (guest-mod TU) */

/* ---- paired single quantization ---- */
/* 2^e for the 6-bit signed GQR scale, built from float bits (no libm call) */
static inline float psq_pow2(int e) { return u32_as_f32((uint32_t)(127 + e) << 23); }
/* float GQR types (0, and the reserved 1-3) move the word like lfs / stfs (750CL p. 108: "passed
 * directly to the register without any conversion"); see ppc_lfs_value / ppc_stfs_bits. */
static inline double psq_dequant(uint32_t data, uint32_t type, uint32_t scale) {
    if (type < 4) return ppc_lfs_value(data);  /* float: no scaling */
    float s = psq_pow2(-(int)((int32_t)(scale << 26) >> 26));
    switch (type) {
    case 4: return (float)(uint8_t)data * s;
    case 5: return (float)(uint16_t)data * s;
    case 6: return (float)(int8_t)data * s;
    case 7: return (float)(int16_t)data * s;
    default: return ppc_lfs_value(data);
    }
}
/* Integer GQR types: 750CL "Paired-Single Load and Store Instructions" p. 108: +Inf and a NaN with
 * the sign bit 0 give the positive overflow value, -Inf and a NaN with the sign bit 1 the negative
 * one (a NaN used to reach an undefined host float->int cast). */
static inline uint32_t psq_quant(double d, uint32_t type, uint32_t scale) {
    if (type < 4) return ppc_stfs_bits(d);
    float v = (float)d;
    if (__builtin_expect(v != v, 0)) v = (f64_as_u64(d) >> 63) ? -INFINITY : INFINITY;
    float s = psq_pow2((int)((int32_t)(scale << 26) >> 26));
    switch (type) {
    case 4: v *= s; v = v < 0 ? 0 : v > 255 ? 255 : v; return (uint8_t)(uint32_t)v;
    case 5: v *= s; v = v < 0 ? 0 : v > 65535 ? 65535 : v; return (uint16_t)(uint32_t)v;
    case 6: v *= s; v = v < -128 ? -128 : v > 127 ? 127 : v; return (uint8_t)(int32_t)v;
    case 7: v *= s; v = v < -32768 ? -32768 : v > 32767 ? 32767 : v; return (uint16_t)(int32_t)v;
    default: return ppc_stfs_bits(d);
    }
}
/* quantized formats (GQR type 4-7): out of line, so the float case below stays small and inline.
 * The _l forms take the two halves of the FPR separately (for code that keeps registers in C locals). */
static __attribute__((noinline)) void psq_load_slow_l(Cpu* c, double* p0, double* p1, uint32_t ea, int w, int i) {
    uint32_t g = c->gqr[i], type = (g >> 16) & 7, scale = (g >> 24) & 0x3F;
    int sz = (type == 4 || type == 6) ? 1 : (type == 5 || type == 7) ? 2 : 4;
    uint32_t d0 = sz == 1 ? ld8(ea) : sz == 2 ? ld16(ea) : snan_chk32(ld32(ea), ea, 2);
    *p0 = psq_dequant(d0, type, scale);
    if (w) *p1 = 1.0;
    else {
        uint32_t d1 = sz == 1 ? ld8(ea + 1) : sz == 2 ? ld16(ea + 2) : snan_chk32(ld32(ea + 4), ea + 4, 2);
        *p1 = psq_dequant(d1, type, scale);
    }
}
static __attribute__((noinline)) void psq_store_slow_l(Cpu* c, double v0, double v1, uint32_t ea, int w, int i) {
    uint32_t g = c->gqr[i], type = g & 7, scale = (g >> 8) & 0x3F;
    int sz = (type == 4 || type == 6) ? 1 : (type == 5 || type == 7) ? 2 : 4;
    uint32_t d0 = psq_quant(sz == 4 ? snan_chk64(v0, ea, 3) : v0, type, scale);
    if (sz == 1) st8(ea, d0); else if (sz == 2) st16(ea, d0); else st32(ea, d0);
    if (!w) {
        uint32_t d1 = psq_quant(sz == 4 ? snan_chk64(v1, ea + 4, 3) : v1, type, scale);
        if (sz == 1) st8(ea + 1, d1); else if (sz == 2) st16(ea + 2, d1); else st32(ea + 4, d1);
    }
}
/* paired-single loads and stores: plain floats (GQR type 0-3) are nearly all of them. The generated
 * code (funcs.h) sets bit n of PPC_GQR_STATIC_FLOAT when the game never writes GQRn, which then stays
 * 0 (plain floats): with the constant GQR index of every call the check disappears (2,082 of the
 * game's 2,106 paired loads and stores use GQR0 or GQR1). */
#ifndef PPC_GQR_STATIC_FLOAT
#define PPC_GQR_STATIC_FLOAT 0
#endif
static inline __attribute__((always_inline)) void psq_load_l(Cpu* c, double* p0, double* p1, uint32_t ea, int w, int i) {
    if (((PPC_GQR_STATIC_FLOAT >> i) & 1) || __builtin_expect(((c->gqr[i] >> 16) & 7) < 4, 1)) {
        *p0 = ppc_lfs_value(snan_chk32(ld32(ea), ea, 2));
        *p1 = w ? 1.0 : ppc_lfs_value(snan_chk32(ld32(ea + 4), ea + 4, 2));
        return;
    }
    psq_load_slow_l(c, p0, p1, ea, w, i);
}
static inline __attribute__((always_inline)) void psq_store_l(Cpu* c, double v0, double v1, uint32_t ea, int w, int i) {
    if (((PPC_GQR_STATIC_FLOAT >> i) & 1) || __builtin_expect((c->gqr[i] & 7) < 4, 1)) {
        st32(ea, ppc_stfs_bits(snan_chk64(v0, ea, 3)));
        if (!w) st32(ea + 4, ppc_stfs_bits(snan_chk64(v1, ea + 4, 3)));
        return;
    }
    psq_store_slow_l(c, v0, v1, ea, w, i);
}
static inline __attribute__((always_inline)) void psq_load(Cpu* c, int fd, uint32_t ea, int w, int i) {
    psq_load_l(c, &c->f[fd].ps0, &c->f[fd].ps1, ea, w, i);
}
static inline __attribute__((always_inline)) void psq_store(Cpu* c, int fs, uint32_t ea, int w, int i) {
    psq_store_l(c, c->f[fs].ps0, c->f[fs].ps1, ea, w, i);
}

#ifdef __cplusplus
}
#endif
