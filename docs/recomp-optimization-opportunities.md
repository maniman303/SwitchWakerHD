# Recomp optimization opportunities to build and test

Follow-up to the 2026-12-14 offline investigation (`docs/30fps-demanding-scene.md`,
`docs/worklog-30fps-without-pgo.md`, `docs/recomp-30fps-without-pgo-plan.md`,
`docs/findings-30fps.md`, plus the current profiles, counters, `build/gen` output,
ELF disassembly, `decomp/` and upstream commits).

## Status

- **Implemented and kept (2026-12-16/17):** points 1 (hot `thread_local` removal) and 6
  (runtime `-O3`) in `f962d254`; point 2 (non-leaf / tail inline copies) in `4af9aadf`;
  point 4 (extended CR compare→branch fusion) in `cf210f8b`; point 8 (full call-count
  hot-list and per-function inline-cap refresh) in `hotref.nro`; point 9 lighting hooks
  (`setLightTevColorType` + `kankyo_color_ratio_set`) in `ac2f7a4c`; the emulated-core-2
  guest threads back on host core 2 (`WWHD_CORE2_HOST=0` restores core 0) and the aspect
  hook fast path in `best2`/`best3.nro`, plus the placement-wiring fix in `best5.nro`. See the
  status updates below for the measured `scene_bench` pairs. Current console build:
  `build/wl/c3radix.nro` (no-PGO; `best5` plus the inline comparator and radix sort in
  `submitted_uniforms.h`; core-0 placement default).
- **Implemented, measured and reverted:** point 3 (LTO: ~neutral, ~40 min extra link),
  point 5 (CR locals in non-leaves: neutral/slightly worse), a native
  `GroundCrossGrpRp` collision hook (slower than the original; see update below) and
  point 7 (generalized flush deferral/coalescing: cut `svcStoreProcessDataCache` self
  time but slightly slower fps; see update below).
- **Still proposals:** point 10 (render-side, lower priority while the main thread is the
  limiter). Scheduling A/Bs, profile-tooling fixes and the aspect fast path are now done
  (see the 2026-12-17 update below); re-profile `best2` before the next attempt.
  Candidate sections 1-9 are kept below for their evidence; each heading has its status.
- **Point 5 (shared upstream PR #1005 pieces) is implemented and tested**:
  cached misses in `submitted_uniforms.h`; batched `set_regs` in `gx2_state.cpp` /
  `gx2_resources.cpp`; 7-word uniform-block fast path in `gx2_core.cpp`; single-block
  `RegisterBlocks::touch`; 2-way `programHashCache`. Eden title + gameplay passed.
  No-PGO scene fixture: `final1` 28.60 fps / 4.831 us/draw vs point5 28.60 fps /
  4.836 us/draw (main-thread-bound fixture; render-side change is within noise).
- Estimates in the candidate sections are from the earlier offline profiles/counters/
  disassembly; the measured results are in the updates at the end.

## Candidates, ranked by expected value / risk

### 1. Hot `thread_local` removal (`__aarch64_read_tp`)

**Status (2026-12-16): implemented with point 6, kept (`f962d254`, `build/wl/tls-o3.nro`).**

**Evidence.** The Switch toolchain uses soft TLS: every `thread_local` access calls
`__aarch64_read_tp` (`mrs tpidrro_el0; ldr x0,[x0,#504]; ret`). The current title
profile (`build/prof-recomp-full.txt`) puts `__aarch64_read_tp` at **0.49%** of the
game thread. Disassembly shows:

- `gx2::emit` calls it at entry for `t_stage` / `t_my_rec`
  (`runtime/src/gx2/gx2_core.cpp:650`, `:1039`, `:1301`) — one call per emitted GX2
  command (~44k recorded commands/frame in the sea/lava cases).
- `draw_batch` state flags (`runtime/src/gfx/draw_batch.h:36-70`, defined at
  `gx2_core.cpp:55-65`) are `thread_local`; `apply_regs_now` has several call sites and
  `gfxdk::draw_impl` has **13** `__aarch64_read_tp` call sites.
- Same pattern: `switch_cache::g_deferred` (`runtime/src/platform/switch_cache.cpp:106`),
  `threads.cpp:176-177` (`t_self`, `t_cpu`), `surfaces.cpp:881`.

**Change.** On deko3d the `draw_batch` state is render-thread-only: make it plain
globals (guard `WWHD_HAS_DEKO3D` / `__SWITCH__`). For `emit`, use a per-thread slot
found through the already-cheap `thread_identity()` (`armGetTls()` inline `mrs`), or a
plain core-1 staging buffer flushed by the existing `publish_staged` on core release.

**Expected:** ~0.2–0.5 ms main + ~0.3–0.8 ms render at village. Low risk, no generated
code change; verify with `[dk]` counters/profile and Eden/lockstep.

### 2. Small non-leaf / tail-call inline copies

**Status (2026-12-16): implemented (`4af9aadf`); Eden passed, baseline `build/wl/point2-nopgo.nro`
for the point 1+6 A/B.**

**Evidence.** `tools/recomp/fork_passes.py:657-659` only grants an inline copy to
`self.emitted_leaf`, ending in `blr`, with no `MUSTTAIL`. Dynamic counts from
`build/wl/counts-outset_village.txt` / `counts-outset_grass.txt` show many hot wrappers
left out:

| function | calls/frame | guest insns | reason excluded |
|---|---:|---:|---|
| `02555D0C kankyo_getEnvlight` | 12,191 | 22 | non-leaf (one cold init call) |
| `025200D4 dComIfG_getGameInfo` | 6,741 | 22 | non-leaf (one cold init call) |
| `027BE53C bindTextureSampler` | 7,263 | 95 | non-leaf |
| `0201AA08 cTgIt_JudgeFilter` | 5,758 | 5 | ends in indirect tail jump |
| `027601F0` / `027601BC` `CriticalSection::unlock/lock` | 1,855 / 1,852 | 2 | `MUSTTAIL return imp_...` |
| `0274D458 sead::scaleColor` | 1,786 | 26 | non-leaf |
| `0275FEFC Thread::sendMessage` | 1,588 | 14 | tail call |
| `02760338 MessageQueue::push` | 1,588 | 15 | non-leaf |

The two lazy getters are confirmed in newest decomp (`d_kankyo.cpp:631`,
`d_com_inf_game.cpp:376`): hot path is a guard load + constant address. The top 60
uninlined small candidates total ~75k calls/frame.

**Change.** Relax inline-copy eligibility for hot non-leaf functions with ≤~32–40 guest
instructions and ≤1 call (the generated body already handles call write-backs/reloads);
allow tiny `MUSTTAIL return target(c);` wrappers by emitting a normal call + return in
the inline copy. Keep only hot callers using copies (already `hot_src`).

**Expected:** ~0.3–0.6 ms main at village. Regenerates `build/gen` and invalidates the
PGO game-code fingerprint; validate with lockstep + Eden first, then A/B.

### 3. Unlock GCC LTO (`-flto`) via a local x28 register variable

**Status (2026-12-16): implemented, measured at ~neutral, reverted (extra link cost; see update below).**

**Evidence.** Previous LTO attempts died in WPA on the global register variable
`register uint8_t* ppc_mem_base_reg __asm__("x28")` (`runtime/include/ppc.h:25`;
`docs/worklog-30fps-without-pgo.md`, `docs/recomp-30fps-without-pgo-plan.md` P3).
I tested a temp overlay replacing it with:

```c
static inline __attribute__((always_inline)) uint8_t* ppc_mem_base(void) {
    register uint8_t* p __asm__("x28");
    return p;
}
```

With real `-flto -O3 -ffixed-x28` flags, two real generated hot TUs
(`code_hot_000.c`, `code_hot_001.c`) compiled and linked through `gcc -flto -r`
successfully; the non-LTO assembly still indexes `[x28, ...]` directly.

**Change.** `ppc.h` accessor change + a `WWHD_LTO` build option (gamecode+runtime;
optionally leave third-party libraries non-LTO). Full executable link, memory/time, and
PGO+LTO compatibility are still untested. PGO profile checksums would need a retrain.

**Expected:** plan estimate **1–3% main**, plus cross-TU inlining of many small wrappers
and runtime helpers. Highest ceiling, medium/high build risk.

### 4. Extend CR compare→branch fusion beyond the immediate next instruction

**Status (2026-12-16): implemented, kept (`cf210f8b`, `build/wl/crfuse.nro`, ~+1.5%).**

**Evidence.** `crlive.fuse_branches` (`tools/recomp/crlive.py`) only matches when the
`bc` is the immediately next statement. Current `build/gen` still has **37,250**
`cr_set_*` writers; **32,157** have a branch within the next two lines, and **31,404**
are masked forms. Example (`code_hot_000.c:7394-7396`, `kankyo_getEnvlight`):

```c
cr_set_s_m(c, 0, (int32_t)r0, 0, 4);
r31 = 0u + 0x10470000u;
if (!c->cr[2]) { goto ...; }
```

The compiler already uses the compare flags for the branch but still emits `cset` +
`strb` because the CR bit is stored in the struct.

**Change.** Peephole across straight-line instructions between compare and branch when
they do not write the compare operands or CR, and when the branch is not an alternate
entry target (labels must be checked; existing adjacent fusion should also verify branch
targets for soundness). Remove the store and branch on the direct comparison.

**Expected:** ~0.2–0.5 ms main. Gate with `WWHD_RECOMP_CR_VERIFY=1`, then lockstep.
Requires recompiling `build/gen` (PGO profile retrain).

### 5. CR (and XER.CA) locals in non-leaf functions

**Status (2026-12-16): implemented, measured neutral/slightly worse, reverted (see update below).**

**Evidence.** `leaflocal.transform_nonleaf` localizes only GPR/FPR; CR localization
(`localize_cr`) exists only for leaves. Hot non-leaves still read/write `c->cr[...]`
(e.g. `cM3d_Cross_MinMaxBoxLine` 1,341/f, `ShapePacket::submitShape` 947/f). Existing
plan (`docs/recomp-30fps-without-pgo-plan.md` step 6 / `findings-30fps.md` A.4)
estimated **0.5–1.5% main** (tried 2026-12-16: no gain, reverted; see update below).

**Change.** Extend `leaflocal.transform_nonleaf` with CR locals (and optionally XER.CA)
using the existing call/return liveness rules; keep the whole-CR fallback for
`mfcr`/`mtcrf`/`stwcx.` etc.

**Expected:** ~0.2–0.5 ms main. Medium effort/risk; validate with `CR_CHECK` poison
build, `test_calleeregs.py`, lockstep.

### Review findings (2026-12-16): point 5

- **Where the pass runs.** `fork_translated` runs `crlive` (`analyze`, `rewrite`, `fuse_branches`) before
  `leaflocal.transform_nonleaf`. So CR locals must accept the already-masked writers (`cr_set_*_m`,
  `cr0_rc_m`), `ppc_cr_read`, branch reads of `c->cr[...]`, and the fused-branch conditions. `localize_cr`
  already covers those forms (and `mcrf` through its temp-copy rewrite); a function that touches CR as a
  whole (`mfcr`, `mtcrf`, `stwcx.`, address-taken `&c->cr[...]`) must stay on the struct form.
- **Current gap.** `leaflocal.transform` calls `localize_cr`, but `transform_nonleaf` never does; its
  dirty-register analysis tracks only GPR/FPR ids, has no CR reload/write-back, and returns `None` when
  `not gprs and not fprs` (so CR-only non-leaves would still be skipped). Counts over current
  `build/gen`: 22,928 non-leaf functions; 11,014 touch `c->cr` (38,571 direct accesses) and 6,432 touch
  `c->xer_ca` (18,481 accesses). In the 2,092 hot non-leaves, 1,146 touch `c->cr` (5,349 accesses) and
  570 touch `c->xer_ca` (1,821 accesses). Top hot non-leaves by CR access count include `f_021861D4`
  (119), `f_025028B8` (114), `f_02593B10` (82), `f_0210DD3C` (76).
- **CR implementation sketch.** Add a CR-locals branch to `transform_nonleaf`: after GPR/FPR replacement,
  call `localize_cr(out)` and track a separate dirty bitmask for the used `crN` bits (regexes for direct
  `crN =`/`&crN` from `crl_set_*`/`crl0_rc`/`mcrf`, plus reads through `ppc_crl_read`). Reuse the existing
  call-site/loop-head machinery: write dirty CR bits before every call/import/hook/indirect call, reload
  the caller's used CR bits after it (or preserve cr2-cr4 under the EABI if verified), and write back only
  `RET_CR` (bits 8-19) at returns/tails; keep the whole-CR fallback unchanged. Treat `PPC_ICALL`,
  save/restore helpers and mod hooks as full CR reload boundaries.
- **Do not put XER.CA in the first patch.** `ppc2c` emits direct `c->xer_ca` reads/writes for addic/subfic/
  addc/adde/subfc/subfe/addme/addze/subfme/subfze/sraw/srawi, while whole-XER helpers live in `ppc.h`
  (`ppc_mfxer`, `ppc_mtxer`, `mcrxr`). Localizing CA needs a separate helper/rewrite pass and explicit
  call write-back/reload (XER is not EABI-preserved); keep CA in the struct until CR locals are measured.
- **Payoff / risk.** The density is high, but most hot CR reads are already masked writers, and point 4
  removed many isolated compare-to-branch stores; the remaining gain may be smaller than the original
  0.5-1.5% estimate (expect a modest main-thread delta, to be measured on `scene_bench` against `crfuse`).
  Risks are call-boundary state, loop-head/goto sync, and tail/fall-through write-back; validate with
  `WWHD_RECOMP_CR_CHECK=1` poison/check builds (and the existing `leaflocal` unit tests), Eden gameplay,
  lockstep grass hash, then an interleaved `scene_bench` A/B.

## Review findings (2026-12-16): post-point-4 profile and remaining TLS sites

- Fresh 12 s console profile of the current `crfuse` build (`build/wl/crfuse_profile.samples`, analyzed
  with `build/switch-dk/wwhd.elf`): game-thread top self time is 5.09% `f_02562F5C
  setLightTevColorType`, 1.80% `svcWaitProcessWideKeyAtomic`, 1.42% `f_028766CC_orig
  LayoutPane::updateMatrix`, 0.82% `wave_move`, 0.82% `drawVrkumo`; render-thread top self time is 64.82%
  `svcWaitProcessWideKeyAtomic` (parked), 3.67% `gfxdk::index_list`, 3.59% `LayoutPane::updateMatrix`,
  3.29% `setLightTevColorType`, 2.17% `gx2::execute`.
- `__aarch64_read_tp` is absent from the top-25 self-time lists for both threads after point 1. A static
  count of the current ELF still finds 980 call sites in 387 functions, but the largest are mod/story/
  hook/diagnostic and asset-parser paths (e.g. `hook_028F7C7C` 36, `stbi__parse_png_file` 24,
  `story_native_event_depth::Tracker` 14, `exception_report` 12), not per-command GX2 or per-draw paths.
  The known leftovers (`switch_cache::g_deferred`, `threads.cpp` `t_self`/`t_cpu`) are low-frequency; defer
  a second TLS pass unless a new profile shows them.
- Profile caveat: the game-thread summary reports 70.9% outside the executable and some symbol/stack-walk
  noise, so use the relative top self-time list and the absence of `__aarch64_read_tp` as directional
  evidence, not as absolute frame-budget percentages.
- Follow-up profile with only `hook_02562F5C` active (`build/wl/profile-lighting-hook-game.txt`):
  `setLightTevColorType` left the self-time list, `kankyo_color_ratio_set` remained at 4.79% (now
  hooked in `lighting2.nro`), then `LayoutPane::updateMatrix` 1.42%, `wave_move` 1.05%,
  `cM3d_Cross_CylLin` 0.90%, `drawVrkumo` 0.82%. The real fresh `hotref` profile
  (`build/wl/profile-hotref-real.txt`, from `build/wl/hotref-real.samples`) shows game code
  71.4% / runtime 28.6% with `svcStoreProcessDataCache` 3.36% on top, then
  `GroundCrossGrpRp` 2.50%, `gx2::emit` 1.92%, `LayoutPane::updateMatrix` 1.26%,
  `hook_02562F5C` 1.20%, `ShapePacket::submitShape` 1.05% (not 5%) and many ~0.8-1.1%
  functions. **Symbol-table caveat (found 2026-12-17):** `main_profile.py` reads `nm`
  `t/T/w/W` symbols, so weak/TLS data symbols (e.g. `host::thread_label` at TLS offset
  0x2CA8 inside `f_02759564`'s text range) steal samples. Filtering to ELF `STT_FUNC`
  symbols shows `drainWorkerQueues` (02759564) at **2.22% self** instead of
  `host::thread_label` 2.22%; use the corrected list below. Earlier `bench_*_prof.samples`
  files were stale copies (scene_bench picked the wrong newest `prof_` file); use the
  fetched `prof_<n>.samples` and read its log line.

  Corrected `hotref` game-thread self top (STT_FUNC symbols, 4,676 samples):
  `svcStoreProcessDataCache` 3.36%, `GroundCrossGrpRp` 2.50%, `drainWorkerQueues` 2.22%,
  `memmove` 2.12%, `gx2::emit` 1.92%, `svcWaitProcessWideKeyAtomic` 1.90%,
  `LayoutPane::updateMatrix` 1.26%, `hook_02562F5C` 1.20%, `ModelBinding_build` 1.20%,
  `mDoExt_McaMorf_calcJoints` 1.13%, `uploadMatrixValues` 1.09%,
  `ShapePacket::submitShape` 1.05%, `hook_02555E5C` 1.03%, `wave_move` 1.03%,
  `daSea_packet_c::execute` 0.98%, `drawVrkumo` 0.92%, `WorldSkeleton_l::updateWorldCompensated`
  0.90%, `WallCorrectGrpRp` 0.90%, `JPADrawExecStripeCross::exec` 0.88%,
  `GroundCrossRp` 0.79%. The `svcWaitProcessWideKeyAtomic` samples are all
  `GX2DrawDone -> render_sync` waits (88 of 89; 1 mutex wait). Render thread: 28.64%
  parked in `svcWaitProcessWideKeyAtomic`, 10.91% `pack_uniforms_cached`, 7.18% `draw_impl`,
  6.65% `apply_regs_now`.

### 6. Runtime compile flags: `-O3` for hot runtime TUs

**Status (2026-12-16): implemented, kept with point 1 (`f962d254`, `build/wl/tls-o3.nro`).**

**Evidence.** `gamecode` is built `-O3` (`CMakeLists.txt:157`), while the `wwhd`
runtime gets `-O2` from `CMAKE_C_FLAGS_RELEASE`. The runtime is ~21% of main-thread
samples (`docs/30fps-demanding-scene.md`) and much of the render thread; hot TUs are
`gx2_core.cpp`, `draw.cpp`, `shaders_dk.cpp`, `surfaces.cpp`, `threads.cpp`.
Decomp tried `-O3` on three decomp runtime files and called it marginal, but the
recomp runtime's hot set is much larger and never swept on hardware.

**Change.** Add `-O3` for the runtime target (or selected hot TUs) and measure; check
code size and Eden/lockstep. Expected unknown, likely small; low implementation risk.

### 7. Generalize flush deferral/coalescing to all flush HLEs

**Status (2026-12-16): implemented, measured slightly slower/no gain, reverted (see update below).**

**Evidence.** `runtime/src/platform/switch_cache.cpp` defers only
`DCFlushRangeNoSync`/`DCStoreRangeNoSync`; `DCFlushRange`/`DCStoreRange` still call
`clean_guest` immediately (`runtime/src/hle/coreinit_mem.cpp:285-289`). The Dec 13
profile had `svcStoreProcessDataCache` at **2.84%** of main; the Dec 14 NoSync change
was village-neutral/grass −0.4 ms (A/B), so remeasure the residual first.

**Change.** Batch all flush marks on core 1 and issue merged cleans in `publish_staged`
(`docs/core1-wait-plan.md` P2), keeping render thread untouched. Expected 0.2–0.5 ms
if residual flushes are still on the critical path; medium risk, verify ordering proof
and lockstep/perf.

### 8. P6 hot-layout / inline-cap refresh with a full function list

**Status (2026-12-16): implemented and kept (`build/wl/hotref.nro`, ~+1.2% over `lighting2`).**

**Evidence.** `build/wl/counts-outset_village.txt` has 3,737 rows, all already in
`hot_functions.txt` (3,736 entries): the previous counter run only counted incumbents
(`docs/30fps-demanding-scene.md:290-292`). The hot-list reorder was neutral and
reverted, but warm functions outside the list and targeted inline caps for hot leaves
above 64 insns (`TransformTrack::copyDefaults` 1,244/f at 95 insns,
`AnimationCurve::wrapFrame` 1,139/f at 80) remain untested.

**Change.** Run `WWHD_RECOMP_COUNT_CALLS` with all ~39.7k function addresses (Eden or
console), regenerate layout and per-function inline caps, then A/B with `perf_test.py
ab` on demanding scenes. Expected 0.2–0.5 ms; low risk, needs measurement time.

### 9. Game-side hot-function hooks / native rewrites (decomp-guided)

**Status (2026-12-16): lighting part done (`ac2f7a4c`, `build/wl/lighting2.nro`, ~+1.2%);
`GroundCrossGrpRp` hook attempted and reverted (slower than the original); other functions
still open.**

**Evidence.** At village the main thread is 79% guest code, flat; top self time is 3.1%
`drainWorkerQueues` (waiting for worker jobs, not fixable by speeding the spin).
`decomp` shows remaining candidates from `findings-30fps.md` B/old profiles:
`kankyo_color_ratio_set` (1,396/f, 3 helper calls + 3 `ftoi`) and `setLightTevColorType`
(8–11 `kankyo_getEnvlight` calls per material) are now native hooks in
`runtime/src/hooks_lighting.cpp`. Remaining candidates: `GroundCrossGrpRp` (5,797/f, per-group
virtual dispatch), `JPADrawExecStripeCross::exec` (two 15 KB clears before hidden test),
`drainWorkerQueues` worker bodies. The old collision-descent mod (0.4–0.8 ms) is still
unimplemented; hook caller-spill issue was partly addressed by `runtime_abi_hooks()`.

**Change.** Only after profiling the current build; prefer inline copies/native hooks for the
lazy getters and hot math first. Per-function hooks need a declared ABI and lockstep checks;
medium to high effort.

### 10. Deko render-side leftovers (lower priority until render is the limit)

**Status: proposal only.**

**Evidence.** `docs/30fps-demanding-scene.md` S6/S7: shader lookup memo misses
813/frame (~2 ms), texture misses 147 × 4.94 µs (~0.7 ms), barrier/zcull hygiene, and
draw-run replay declines (856 state-changed/frame). Point 5 already took the cheap
uniform/register/miss-cache pieces; remaining ideas are **replay eligibility** for
provably inert state differences, **texture-cache/lookup sizing**, and **zcull
retention/barrier diet**. These are render-thread items; do not expect main-thread fps
moves until main < ~33 ms.

## Already ruled out / checked (do not re-propose without new evidence)

- `memmove` 2.22% main: `memcpy`/`memmove` alias at `0x2a299c0` and already use 16-byte
  `ldp/stp` unrolled copy; `Snapshot::build` byte copies cannot be deferred (D2
  disproved) or memoized safely without pinning (D3). Not a libc replacement win.
- `imp_` register summaries (`WWHD_RECOMP_IMP_SUMM`): unsound on console/Eden, abandoned.
- P2 leaf preempt skip default 256, CR fusion default on, fres/frsqrte inline, hot-list
  reorder, NoSync flush deferral, scheduling/MSGQ changes: already landed/measured/reverted.
- Newest decomp pin (`d858683`): true60/map/specfile changes only, no recomp speedup.
- Upstream `8ce72c2c` / `49fd4b97` are Vulkan/cheapib replay-specific; upstream
  per-file declarations (#1028) affect build caching, not runtime FPS.

## Status update (2026-12-17) — profile tools, worker scheduling A/Bs, aspect fast path

- **Profile tooling fixed.** `tools/switch/main_profile.py:read_symbols` now parses ELF
  `STT_FUNC` symbols (size-0 syscall stubs included) instead of `nm`'s `t/T/w/W`, so weak
  TLS/data objects such as `host::thread_label` no longer steal samples from
  `f_02759564`; verified on `build/wl/hotref-real.samples` (`drainWorkerQueues` 2.22%).
  `tools/switch/scene_bench.py --profile` now waits for the new `[profile] logs/prof_<n>.samples`
  log line and fetches that exact file (the old "newest listing" pick returned stale files);
  `--cmd` forwards debug-server commands before the recipe.
- **Scheduling switches added** in runtime (`threads::worker_boost/tick_us`, mutable
  `host::set_core2_prefers_core0`), exposed in the Dev tab (not saved) and as debug-server
  commands `workerboost`, `tick_us`, `core2host`. No rebuild needed per A/B.
- **Results** on `build/wl/schedboot.nro`, stock clocks (CPU 1020 / GPU 384 / memory 1331 MHz):
  - baseline: 29.40 / 29.60 / 29.15 fps (avg 29.38)
  - `workerboost 1` (WorkerMgr threads 0x3B → 0x2B): 29.80 / 29.50 (avg 29.65, noise)
  - `tick_us 100` (from 200): 29.60 / 29.70 (avg 29.65, noise)
  - `core2host 2` (emulated-core-2 guest threads on host core 2): 29.95 / 29.70 / 29.25 /
    29.90 (avg 29.70) — **but this test was invalid**: see the placement bug below.
  - combos `workerboost+core2` (29.50) and `core2+tick100` (29.20) no better; worker boost
    and fast tick remain Dev-tab test switches, off by default.
- **Aspect hook fast path** in `aspect.cpp`/`button_glyphs.cpp`: `calculate_aspect_pane`
  computes `factors`/`hud_factors` only for root or anchored panes (the non-anchored child
  fast path skips them); `button_glyphs::calculate_pane` calls `marking_refresh()` once
  instead of through `marking()` + `positions_now()`. `build/wl/best2.nro` passed Eden
  gameplay (grass hash diff 2/302); combined A/B vs `hotref` was within scene noise
  (29.20/29.40/29.60 vs ~29.4-29.7), kept as a low-risk reduction.
- **Follow-up profile and worker-job check (best2/best3, 2026-12-17):**
  - Fresh `best2` profile (`build/bench_best2_fresh.samples`, corrected tooling): game
    thread self `svcStoreProcessDataCache` 3.96%, `memmove` 2.33%,
    `svcWaitProcessWideKeyAtomic` 2.25%, `GroundCrossGrpRp` 2.22%,
    `drainWorkerQueues` 2.03%, `gx2::emit` 1.50%, `ShapePacket::submitShape` 1.45%,
    `ModelPipeline_l::updateLighting` 1.28%, `dCcMassS_MngNative::Chk` 1.22%,
    `ModelBinding_build` 1.20%, `LayoutPane::updateMatrix_orig` 1.05%,
    `drawVrkumo` 1.03%. The core-2 placement did not reproduce the earlier 1.37% drain
    figure (2.03% vs 2.22% baseline, combined A/B flat), so it remains provisional.
  - Added always-on registration of the four `WorkerMgr` threads with the thread sampler
    (`worker1..worker4`; `threads.cpp`; only active when a profile runs) and fixed the
    registration condition (`!boosted_thread(name) && worker`). Build `best3.nro` passed
    Eden gameplay (grass hash diff 2/302).
  - `best3` profile (`build/bench_best3b_prof.samples`): `worker1`/`worker3`/`worker4`
    are >99% parked in `OSReceiveMessage`/`svcWaitProcessWideKeyAtomic`; `worker2` is
    ~76% parked and active ~24%, where its top self is `gx2::emit` 3.58%,
    `ShapePacket::submitShape` 2.53%, `submitted::range_less` 1.97%,
    `GrassHD::dGrass_packet_c::draw` 1.61%, `flush_deferred` 1.15%, `introsort` 1.02%,
    `updateMatrixValues` 0.76%, `bindTextureSampler` 0.79%. These are the same flat
    game/runtime functions as the main thread, split into a ~24%-duty thread: no new
    worker-specific hotspot. `update_ubo` remains ~87% parked.
  - **Placement bug found and fixed (best4/best5, 2026-12-17):** `host::place_guest_thread`
    implemented `core2_prefers_core0`, but `threads.cpp:312` called
    `cores::place_guest_thread(core)` on every emulated-core acquire, which set the preferred
    core to `core % 3` and mask 0x5/0xD, overwriting that placement — so every `core2host`
    A/B above actually ran with emulated-core-2 threads on host core 2, and the `[thread]`
    log line printed the intended (unused) core. This explained why core 2 stayed ~87-90%
    busy while core 0 sat ~40% (render thread ~70% + the core-2 guest threads, including the
    ~24%-duty `worker2`). `cores::place_guest_thread` now honours
    `host::core2_prefers_core0()`; measured with the fix (`best4`):
    - default core-2 placement: core 0 40%, core 1 98%, core 2 88%; 29.55 fps.
    - `core2host 0` (actual core-0 placement): core 0 50%, core 1 98%, core 2 79%; 29.65 fps.
    The placements are fps-equivalent within noise, so the default is restored to the
    earlier core-0 balance (`WWHD_CORE2_HOST=2` / Dev-tab switch selects core 2).
    `build/wl/best5.nro` passed Eden gameplay and leaves core 0 ~51% / core 1 98% / core 2 79%.

## Status update (point 7) — generalized flush deferral tested, reverted

(2026-12-16) Added `HLE_NODRAIN` for the four `DCFlushRange`/`DCStoreRange` HLEs (and
NoSync variants) so they queue through `switchcache::defer_guest` instead of draining the
previous range first; ordinary imports, preempt, `publish_staged` and `DCInvalidateRange`
still drain. `flush_deferred` now sorts/merges in place with a 4 KiB merge distance and
retains its vector capacity. No-PGO `build/wl/flushall.nro`: Eden gameplay PASS (grass hash
diff 2/302). Console `scene_bench` at stock clocks: `flushall` 29.45/29.30/29.40 fps
(avg 29.383) vs `hotref` 29.25/30.00/29.90 (avg 29.717) = **-0.33 fps / -1.1%** (one extra
no-reload run at 3,652 draws was invalid and excluded). Profile showed
`svcStoreProcessDataCache` self share down from 3.36% to 2.20%, but runtime share 28.9%
vs 28.6% and fps did not improve — the flush work is not on the critical path (same verdict
as 2026-12-10 P2). On the corrected symbol mapping the flushall profile puts
`drainWorkerQueues` at **4.88%** vs 2.22% in `hotref` (and `svcWaitProcessWideKeyAtomic`
2.18% vs 1.90%): the saved syscall time came back as longer worker-drain waits, exactly
the D2'/D4 absorption pattern. Reverted the runtime changes; console left on
`build/wl/hotref.nro`.

## Status update (point 8) — full call-count hot list and per-function inline caps

(2026-12-16) Ran a counting build (`build/wl/counting-all.nro`) with `WWHD_RECOMP_COUNT_CALLS`
over all 39,713 function addresses (`build/wl/count_all.txt`) in Eden at `outset_village`
(847 frames, 364.3M calls/30 s, 3,977 nonzero) and `outset_grass` (898 frames, 240.7M calls/
30 s, 3,291 nonzero). Regenerated `tools/recomp/hot_functions.txt` (4,716 entries): all 4,126
nonzero functions ordered by summed calls, including 980 functions outside the old 3,736 list,
followed by the 590 old zero-count entries in old order for menus/other scenes. Added
`tools/recomp/inline_caps.txt` and per-function leaf caps in `fork_passes.py` (env override
`WWHD_RECOMP_INLINE_CAPS`; `test_inline_caps.py` passes): 6 hot leaves above 64 insns
(65-128 insns, ~475-4,543 calls/frame) are now inlined, taking inline copies from 1,682 to
**2,385**. No-PGO `build/wl/hotref.nro` (65.19 MB vs 64.94 MB): Eden gameplay PASS (grass hash
diff 6/302 lines, same draw counts). Console `scene_bench` at stock clocks (CPU 1020, GPU 384,
memory 1331 MHz): interleaved `hotref` 29.20/29.45 fps (avg 29.325) vs `lighting2` baseline
29.10/28.85 fps (avg 28.975) = **+0.35 fps / ~1.2%**, both pairs positive. Console left on
`build/wl/hotref.nro`. Real fresh profile of `hotref` (`build/wl/hotref-real.samples`,
14028 samples, 4676 game samples; corrected STT_FUNC symbol mapping,
`build/wl/profile-hotref-real.txt`): game code 71.4% / runtime 28.6%; top self
`svcStoreProcessDataCache` 3.36%, `GroundCrossGrpRp` 2.50%, `drainWorkerQueues` 2.22%,
`memmove` 2.12%, `gx2::emit` 1.92%, `svcWaitProcessWideKeyAtomic` 1.90% (GX2DrawDone
`render_sync` wait), `LayoutPane::updateMatrix` 1.26%, `hook_02562F5C` 1.20%,
`ModelBinding_build` 1.20%, `mDoExt_McaMorf_calcJoints` 1.13%, `uploadMatrixValues` 1.09%,
`ShapePacket::submitShape` 1.05%, `wave_move` 1.03%, `hook_02555E5C` 1.03%, then
`drawVrkumo` 0.92% etc. Note: the earlier "5.09% ShapePacket" reading came from a stale
`bench_*_prof.samples` file (the scene_bench `--profile` fetch picked the wrong `prof_`
entry); the real share is 1.05%. Note: `main_profile.py`'s `nm`-based symbol table had
attributed 2.22% of samples to the weak TLS data symbol `host::thread_label` (its TLS
value 0x2CA8 numerically overlaps `f_02759564`'s text range); filtering to ELF
`STT_FUNC` symbols shows that time is `drainWorkerQueues` (02759564) 2.22%.
Render thread: 28.64% `svcWaitProcessWideKeyAtomic` (parked), 10.91% `pack_uniforms_cached`,
7.18% `draw_impl`, 6.65% `apply_regs_now`.

## Status update (point 9) — GroundCrossGrpRp hook tested, reverted

(2026-12-16) Real fresh `hotref` profile put `cBgWMesh::GroundCrossGrpRp` (0200B380) at 2.50%
self of the game thread, so a native hook was implemented in `runtime/src/hooks_collision.cpp`
(listed in `hooks_perf.txt`): inline AABB tests, native recursion, inlined
`dBgW::ChkGrpThrough` and base-vtable skip, direct `f_0200AF30` call. Two variants were built
and Eden gameplay passed each; console `scene_bench` at stock clocks (interleaved vs `hotref`):
first (`hotcoll2`) 29.05/28.90 fps vs `hotref` 29.65/29.60 (avg -0.65 fps); lazy-load variant
(`hotcoll3`) 29.00/29.20 vs `hotref` 29.35/29.20 (avg -0.18 fps, within noise but not a gain).
Profile of `hotcoll2` showed the native `ground_cross_grp` at 3.21% self vs the original
`f_0200B380` 2.50%, i.e. the C++ rewrite is slower than the already-optimized guest code plus
hook wrapper spill. Reverted the hook, test and `hooks_perf.txt` entry; `build/gen` regenerated
and `build/wl/hotref_final.nro` matches `hotref.nro` (same SHA-256). Console left on `hotref.nro`.

## Status update (point 9) — lighting hooks tested

(2026-12-16) Added `runtime/src/hooks_lighting.cpp` (listed in `tools/recomp/hooks_perf.txt`):
`hook_02562F5C` replaces `setLightTevColorType` with a native port that hoists the environment/play
lookups and light transform and delegates the per-material virtual Tev/colour calls (and
`hook_02555E5C` replaces `kankyo_color_ratio_set` with its exact PPC-single arithmetic). Regenerated
`build/gen`; no-PGO build `build/wl/lighting2.nro` passed Eden gameplay; console `scene_bench` at
stock clocks: `lighting2` 29.60/29.00 fps vs `crfuse` baseline 29.10/28.80 fps (+~0.35 fps / ~1.2%,
positive in both interleaved pairs).

## Status update (point 5) — tested, no gain, reverted

(2026-12-16) `leaflocal.transform_nonleaf` briefly localized CR bits as `crN` locals (whole-CR
users kept the struct form; dirty CR bits written before calls/loops/tails and reloaded after
calls, `RET_CR`-only on returns). No-PGO build `build/wl/crlocals.nro` passed Eden gameplay;
console `scene_bench` at stock clocks: `crlocals` 28.85/28.90 fps vs `crfuse` baseline
29.15/28.80 fps (average -0.1 fps, within noise/slightly worse). Reverted `leaflocal.py` and
regenerated `build/gen`; the conservative reload after every call offsets the savings.

## Status update (point 4) — tested

(2026-12-16) `crlive.fuse_branches` now fuses a compare into the first following conditional branch
across straight-line instructions (no CR effects, control flow, calls/hooks/sites, branch labels, or
writes/mentions of the compare operands); branch-address labels are checked for adjacent fusion too.
Added `tools/recomp/test_crlive_fuse.py`; regenerated `build/gen` and built no-PGO
`build/wl/crfuse.nro` on top of point 1 + `-O3`. Eden gameplay passed; console `scene_bench` at stock
clocks: `crfuse` 29.00/29.35 fps vs `tls-o3` baseline 28.60/28.90 fps (+~0.4 fps / ~1.5%, consistent
in both interleaved pairs).

## Status update (points 1 and 6) — tested

(2026-12-16) Hot `thread_local` removal: `draw_batch` flags and `wanted_scale` cache are
plain statics on deko3d (render-thread-only); `gx2_core` recording and staging slots use
direct-mapped hints keyed by `thread_identity()` (one `mrs`) with cleanup at guest thread
exit. Runtime target now compiles at `-O3` (`SwitchPort.cmake`). No-PGO build
`build/wl/tls-o3.nro` passed Eden title/gameplay; console `scene_bench` at stock clocks:
`tls-o3` 28.70/28.45 fps vs `point2` baseline 28.35/28.00 fps (+0.4 fps / ~1.4%, consistent
in both interleaved pairs).

## Status update (point 3) — tested, reverted

Point 3 was implemented (local x28 accessor in `ppc.h` + `WWHD_LTO=ON` compiling
`gamecode` + `wwhd` with `-flto`, linked with `-ffixed-x28`; without the link-line
`-ffixed-x28` the LTO backend allocates x28 and the game crashes at boot). No-PGO LTO
passed Eden title + gameplay and console `scene_bench` at stock clocks: `lto` 28.90/28.70 fps
vs `final1` 28.60/28.40 fps (~+0.2–0.3 fps, around scene-bench noise). It was reverted
because the LTO link adds ~40 minutes (serial 128 LTRANS jobs) for that small difference.

## Status update (point 2)

Point 2 is implemented in `tools/recomp/fork_passes.py` (non-leaf ≤32 insns / ≤3 calls,
tail wrappers ≤24 insns, env overrides `WWHD_RECOMP_INLINE_NONLEAF_MAX`/`_CALLS`/`_TAIL_MAX`)
and `build/gen` was regenerated (1682 inline copies). No-PGO build `build/wl/point2-nopgo.nro`
passed Eden gameplay (title → Quest Log → grass hash → village hold/screenshot); grass hash
matches prior builds within the usual 2/302 timing variation. Hardware A/B not run yet.

## Status update (2026-12-17) — 20 s `best5` profile and improvement candidates

Fresh 20 s profile of the running sea scene (`build/wl/best5_prof20.samples`, 4,956
samples per thread, corrected tools; clocks CPU 1020 / GPU 384 / memory 1331 MHz):

- Game thread 73.8% game code / 26.2% runtime; core busy core 0 49%, core 1 98%,
  core 2 78%. Render thread 29.6% parked.
- Game self top: `svcStoreProcessDataCache` 3.77%, `drainWorkerQueues` 2.95%,
  `memmove` 2.26%, `GroundCrossGrpRp` 2.20%, `svcWaitProcessWideKeyAtomic` 2.02%
  (all GX2DrawDone x100), `gx2::emit` 1.74%, `WallCorrectGrpRp` 1.37%,
  `ShapePacket::submitShape` 1.35%, `hook_02562F5C` 1.29%, `wave_move` 1.17%,
  `hook_02555E5C` 1.07%, `flush_deferred` 1.07%, `updateLighting` 1.03%,
  `ModelBinding_build` 1.03%, `LayoutPane::updateMatrix_orig` 0.99%; collision cluster
  (`GroundCross*` + `WallCorrect*` + `ChkGrpThrough`) ~6% self.
- Render self top: `pack_uniforms_cached` 10.23%, `apply_regs_now` 10.0%,
  `draw_impl` 7.06%, `execute` 3.53%, `memmove` 3.05%, `alu_continue` 2.70%,
  `prepare_stage` 2.44%, `submitted_uniform_block_held` 2.28%.
- Workers: `worker2` is ~25% active doing `submitShape` 3.61%, `gx2::emit` 3.13%,
  `range_less` 2.04%, `flush_deferred` 1.45%, `GrassHD::draw` 1.21%, `introsort` 0.95%,
  `bindMatrix` 0.95%; the other three workers >99% parked. `update_ubo` ~12% active
  (`svcStoreProcessDataCache` 3.63%, `uploadFrameValues` 1.51%).
- `__aarch64_read_tp` 0.52% main, 22 of 26 samples from `flush_deferred`'s
  `thread_local` deferred vector: a global `pending` atomic checked before the TLS
  access would remove that lookup from every HLE import.

Candidate places for non-PGO improvement, ranked by expected value/risk:
1. **Offload flush write-backs to a core-0 helper thread** (core 0 ~50% idle; main spends
   ~3.77% `svcStore` + 1.07% `flush_deferred` + 0.52% TLS, update_ubo another 3.63%
   active; previous same-thread batching was absorbed by worker waits, but a core-0
   thread with a publish handshake is untested). Medium risk, potential ~0.5–1 ms main.
2. **Remove TLS lookup from `switch_cache::flush_deferred`** via an atomic pending flag
   (quick, low risk, ~0.4–0.5% main self).
3. **Submission/ranges hot paths**: `gx2::emit` (~2.5% combined main + worker2),
   `ShapePacket::submitShape` (~2.3%), and `range_less`/`introsort`/`dedupe` (~2.5%
   combined) — optimize runtime staging/snapshot range work; helps main and the worker
   job latency (`drainWorkerQueues` 2.95%).
4. **Lighting hook micro-optimisation**: our native `hook_02562F5C` 1.29% +
   `hook_02555E5C` 1.07% still consume 2.36% self; hoist invariant reads and optimize
   `fctiwz`/`round25` arithmetic while preserving PPC exactness.
5. **Collision cluster (~6% main)**: `GroundCross*`/`WallCorrect*`; per-group hook was
   slower, so a higher-level native entry (fewer wrapper/spill costs) or codegen pass
   would be needed; higher risk.
Do not retry flush batching on the same thread, new `GroundCrossGrpRp`-style per-group
hooks, LTO, CR locals, or DrawDone deferral (all previously neutral/reverted). Render-side
point 10 is lower priority while the render thread is parked 30%.

(2026-12-17 follow-up) The quick `switch_cache` TLS fix (global atomic pending count before
`flush_deferred`'s `thread_local` vector) was implemented in `build/wl/tlsfix.nro`, passed
Eden gameplay, and measured on the console at stock clocks: `tlsfix` 29.60/29.50 fps vs
`best5` 29.85/29.65 (avg -0.2 fps, both interleaved pairs lower), so it was reverted; the
console is left on `best5.nro`. Candidate 1 (core-0 flush offload) and candidates 3–5
remain open.

(2026-12-17 candidate 3, first piece) `submitted_uniforms.h`: replaced the function-pointer
comparator passed to `std::sort`/`std::inplace_merge` in `dedupe`/`DisplayListIndex::publish`
with inline lambdas (the function pointer made every comparison an indirect call:
`range_less` 2.04% + `introsort` 0.95% of worker2's samples). Built no-PGO
`build/wl/c3ranges.nro`; one Eden run at first launch showed corrupt display lists and a
timed-out title (not reproducible: a revert rebuild and two re-applied builds all passed
Eden gameplay). Console `scene_bench` at stock clocks: `c3ranges` 29.50/29.75 fps vs
`best5` 29.35/29.60 fps (avg +0.15 fps / +0.5%, both interleaved pairs slightly higher,
within noise; kept as a zero-risk codegen improvement). A fresh 20 s profile
(`build/wl/c3_prof20.samples`) shows worker2's `range_less` gone and the comparison folded
into `introsort` 2.01% + `dedupe` 0.82% (from ~3.0% total), so the remaining cost is the
sort itself, not the comparator. Console left on `c3ranges.nro` (`c3_keep` 29.60 fps at
CPU 1020 / GPU 384 / memory 1331 MHz; core 0 51% / core 1 98% / core 2 78%).

(2026-12-17 candidate 3, radix sort) Replaced `dedupe`'s `std::sort` with a dedicated
4 x 8-bit LSD radix sort on the 32-bit address for vectors of 64+ ranges (stack scratch
for up to 512, heap beyond; inline-lambda `std::sort` for tiny vectors), and made the
in-order check address-only with a single pass that keeps the largest size per address.
`inplace_merge` compares address only (runs have unique addresses; final `dedupe` keeps
the largest size across runs). Host self-check `tools/switch/test_range_sorter.cpp`
(old-vs-new reference on random duplicate-heavy vectors) passed. No-PGO
`build/wl/c3radix.nro` passed Eden gameplay. Console `scene_bench` at stock clocks:
`c3radix` 30.00/30.00 fps vs `c3ranges` 29.70/29.90 fps (avg +0.20 fps / +0.7%, both
interleaved pairs higher). 20 s profile (`build/wl/radix_prof20.samples`): worker2's
`introsort` 2.01% + `dedupe` 0.82% became `radix_sort_by_addr` 1.26% (~45% less sort self
time), main `drainWorkerQueues` 2.43% -> 1.23%, core 0 48% / core 1 95% / core 2 76%.
Console deployed on `c3radix.nro` (`radix_keep` 30.00 fps, settled 10 reports all 30.0).

## Recommendation

**Next implementation (concrete): micro-optimize the two native lighting hooks
(`runtime/src/hooks_lighting.cpp`) — `hook_02562F5C` 1.09% + `hook_02555E5C` 1.09% of
the main thread's self time in the c3radix profile (~0.7 ms/frame).**

Plan:
1. In `set_light_tev_color_type`, hoist the loop-invariant `ld32(model + 0xAC)` (`md`),
   `ld8(tev + 0xBB)` (`lightMode`), and `ld32(play + GI(0x5FA4))` (`pg`) reads out of the
   material loop; reduce repeated `ld32(mat + 0x18)` (`tb`) / `ld32(mat + 0x10)` (`cb`) /
   `ld32(mat + 0x20)` (`fb`) reloads per iteration by keeping the values in locals where
   the original makes no intervening calls that can change them (check the recompiled
   `f_02562F5C_orig` body first to confirm which reloads are observable).
2. Inspect `hook_02555E5C`'s `round25`/`ppc_fctiwz` sequence; add a fast path where the
   operand is already integral if it is bit-exact with the PPC conversion.
3. Verify exact output against the recompiled functions (the fixed-seed/lockstep hashes
   in Eden or a host comparison of hook vs `_orig` on captured inputs) before keeping.
   No-PGO build, Eden gameplay, interleaved `scene_bench` vs `c3radix.nro` at stock
   clocks; keep only if both pairs improve.

After that, the concrete fallback is the core-0 flush offload (~3.80% `svcStore` main
self + update_ubo's direct flushes), which needs the ordering proof described below
(helper never cleans a watched line the game thread can still store before a sync point,
handshakes at GPU submit and `flush_deferred_wakes`). The remaining `gx2::emit`
(~2.1% main + 3.2% worker2) and `submitShape` (~1.1% main + 3.5% worker2) are the next
shared hot-path targets; PGO remains out of scope by owner rule.
