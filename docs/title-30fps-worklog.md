# Title-screen 30 fps mission — instructions and worklog

## Standing instructions (do not lose these in compaction)

- **Goal:** title screen (sea_T) on the real console runs at a **constant, stable 30 fps**
  (dt p95 ≤ 33.4 ms, ~0 slow frames) in the **EU hybrid fast decomp build**, at **stock clocks**
  (CPU 1020 MHz, GPU 384 MHz — never change clocks; speed must come from code).
- **Work autonomously.** Do not stop to ask for direction at roadblocks; choose yourself.
  If several ideas exist, pick by relevance/simplicity — simple wins if it works.
  Use subagents for parallel research when useful. Do not commit without being asked.
- **Risky changes go to Eden first** (launch it myself): a build that has not passed the Eden
  crashcheck (below) must NOT be deployed to the console. The 2026-12-11 A3 narrowing crash
  (deployed untested, crashed on console) is the reason for this rule.
- **Eden:** never send controller input to Eden (clicks = touches, breaks runs) and never use
  the debug `shot` in Eden (kills it). Eden check = launch, watch debug-server `info` reach
  title hold (frame ≥700, stage sea_T) with no crash lines in the session log, kill Eden.
  Checker: `build/eden_crashcheck.py` — verdict on last line (`VERDICT: PASS|CRASH|FAIL`),
  hard exits (server gone >8 s after seen = CRASH; never-up 25 s = FAIL; 75 s deadline).
- **Console profiling budget:** keep each bench recording short (≤150 frames ≈ 5–7 s) and
  don't idle-record for minutes. Load/boot/shader time is excluded. No controller input
  needed or wanted for title profiling (title sequence runs on its own).
- **Builds (Windows):** pinned toolchain via `build/hybrid_eu_fast_build.ps1` (EU fast) —
  never Docker/WSL. These builds take ~15 min when many units recompile (gabi.h/gen.py
  header changes invalidate everything); batch changes per build where possible.
- **Never edit submodules** (`decomp/`, `mods/ZeldaWWHDMods/`). Port-side changes only:
  `runtime/`, `tools/decomp_build/` (incl. gabifix header patches in gen.py — the Switch
  copy of gabi.h), `cmake/`.
- **Console restore path if a build crashes:** FTP is `switch`/`switch` on :5000.
  Known-good NROs on disk: `build/switch-dk/wwhd.nro` (pure recomp, 60,865,200 B),
  `build/switch-decomp-eu/wwhd.nro` (EU plain hybrid). Session logs: SD
  `/switch/wwhd/logs/` (pick newest **by LIST date**, not by filename sort and not
  `lastlog` blindly), crash reports `/atmosphere/crash_reports/` (newest by date).
- Keep this doc updated with every try and its measured result.

## Measurement protocol (title)

- Deploy: `tools/switch/wwhd_debug.py deploy build\switch-decomp-eu-fast\wwhd.nro`
  (forwarder reload works; game restarts).
- Poll `info` until frame ≥716, stage sea_T (logo hold; flyby phase by guest frame).
- `raw bench rec 150` → parse: fps, dt p50/p95, main mean, render mean, draws median, slow count.
- Reference (same phase, recomp `build/switch-dk`): **29.99 fps, main 18.7 ms, render 13.2 ms,
  draws 2399, slow 7/150** (build/bench-recomp-title.txt).
- Clocks check before trusting numbers: session log `[dk] clocks:` must read
  CPU 1020 MHz, GPU 384 MHz (it did, all sessions so far).
- Profile: `raw profile 3` → `get logs/prof_<n>.samples` → symbolize with the **matched ELF**
  (copy `wwhd.elf` aside BEFORE any rebuild overwrites it; mismatched ELF = nonsense symbols,
  proven 2026-12-11). Kill Eden/console profiling promptly after.

## Results so far (chronological)

Baseline = unknown build found running on console at session start (Dec 11 ~15:20):
18.8 fps, main 52.5 ms, draws 927 (rec 180). Then EU-fast deployments:

| # | Change | Title rec (150f unless noted) | Notes |
|---|--------|--------------------------------|-------|
| 0 | EU fast as found (SD settings had `WWHD_DECOMP_DIRECT=0`) | 17.0 fps, main 57.9 ms, draws 1187 (rec 300) | DIRECT=0 disables direct/native-entry tables |
| 1 | Removed `WWHD_DECOMP_DIRECT=0` from console SD settings (backup: build/console-logs/settings-console-before-direct-fix.ini) | 20.0 fps, main 49.3 ms, draws 1091 | Settings change only, reload |
| 2 | `gabi_ts_pass` cache in glue.cpp (thread_local) | 21.1 fps, main 46.5 ms, draws 1780 | Per-thread pointer cache vs tp-table search per call |
| 3 | Decomp units `-O2` → `-O3` (cmake/Decomp.cmake fast opts; recomp gamecode already -O3) | 20.6 fps, main 47.9 ms, draws 2197 | Headline flat, per-draw down (phase variance) |
| 4 | Runtime machinery `-O3` (decomp.cpp, hostrt_fast.cpp, interp.cpp; fast builds only) | 20.8 fps, main 47.3 ms, draws 2345 | Marginal |
| 5 | A3 narrowing v1 (a3_precise by stub name + `\`/`/` path fix in a3_header_calls) | **CRASH on console + Eden** (branch to 0 in CascadeShadow init, Prepare Thread) | Unsound: missed residue forwarding through indirect calls (prepareResources → hdLayerBase::initialize → initializeLayerShadow(heap by residue)). Restored recomp via FTP |
| 6 | A3 narrowing v2 (+ indirect-call detector in a3_precise) | Eden PASS, console 23.5 fps, main 41.7 ms, draws 2181 | caller=guest 12361 → 2489 functions |
| 7 | ea() single-compare + ppc_nan2/3 identity (gabifix) | 24.1 fps, main 40.8 ms, draws 2169 — then **crashes at ~10 min idle** (21:25 + 22:02, wild pointer in U_GetAtanTable) | ea() bound arithmetic bug: new bound 0x210100000 rejects d∈[0x110100000,0x200100000) that old accepted; atan-table +4GB-wrapped pointers (d=0x11018CA40) truncated → wild. NaN identity not implicated |
| 8 | ea() bound corrected to 0x300100000 (proven equivalent to old two-compare form) + ts_fast slot-table→seqlock | Eden PASS; console 17.5 fps, main 56.4 ms (regression!) | Slot hash `(tp>>4)&63` collides for all threads (TLS blocks page-aligned) → every call took tls_fast slow path |
| 9 | ts_fast slot-table hash → multiplicative `(tp*0x9E3779B97F4A7C15>>58)&63` | 17.5 fps, main 57.1 ms, draws 2452 (rec 150) — **regression stands** | Acquire loads per ts_fast call + remaining collisions cost more than the thread_local read_tp call they replaced. Slot-table ts_fast abandoned |
| 10 | ts_fast reverted to thread_local cache + AutoFrame-skip (gen.py: drop unused AutoFrame decls in bodies with no Local/indirect/guest call; 2397 removed) | Eden PASS; console 25.0 fps, main 39.2 ms, draws 2535 (rec 150) | Best so far. Console currently on this build |
| 11 | Per-unit GCC LTO experiment (`-flto -ffat-lto-objects` at the `ld -r` unit link, separate build dir build/switch-decomp-eu-fastlto, WHOLE_LTO=OFF) | **ABANDONED** | `lto1` ICE (segfault in IPA inline) deterministic on a growing set of units (JAIZel*, UI_*, JPA_calcvis_a, JST_adaptors, c_bg_w, c_cc_d, then d_a_* one after another). All link-flag variants ICE on d_a_bk_fight: growth=0/10, max-inline-insns-auto=200, -fno-inline, -flto-partition=none, link -O1/-O0. Whack-a-mole exclusion list reached 40+ units. LTO hunks reverted from Decomp.cmake (kept -O3 hunks); build dir build/switch-decomp-eu-fastlto left on disk, unused |
| 12 | Light scope (NativeInfo bit 25): register-exact bodies with no Local/AutoFrame/NativeFrame/Cpu/va/jmp/guest-call features skip the `current`/`frame_ctx`/`decomp_running`/`native_depth` saves in NativeScope (gabifix, TP_CACHE variant) + native_rules criteria + test | v1: Eden 3 PASS / 1 CRASH (branch to 0, lr 0273B9E0 in allocateArrayFromHeap, frame ~121). Root cause (by inspection): a light body inherited the caller's `frame_ctx`/`decomp_running`, but its plain same-unit C++ callees run with no NativeScope — their guest calls then took the wrong frame (do_call_g frame_ctx, call_lr answers). **v2**: leaf-style fixpoint demotion — a candidate calling by name a decompiled/ext function of its own source that is not itself light loses light (cross-source calls reach their native entry and set state there); plus `<indirect>` sentinel (deref/member-pointer calls) excluded at base. v2 result (18,961 light fns): Eden 4/4 PASS, console **24.83 fps, main 39.45 ms, draws 2630** — perf-neutral vs #10 (saves were already registers). Offline profile (build/analysis/symbolize_profile.py, matched ELF wwhd-light2.elf, hold phase): leaf time FLAT (top 1.8%), machinery ≈4–5% (call_to/do_call_g/call_hostrt_d/decomp_lcall), no read_tp hotspot; gap is diffuse body bloat/icache. Keep-or-revert light undecided (neutral but risky); currently in tree | Revert at cleanup if later tries supersede |
| 13 | Unit shrink bundle: units `-Os -fno-exceptions -fno-rtti` (was `-O3`, exceptions on; no throw/try/catch in game sources, EH tables ≈11% of unit size) — tests icache/text-size theory | **REVERTED** (build done, NRO 257→197 MB) | Console rec (2680 draws): **14.02 fps, main 70.5 ms, render 13.8** — severe regression (-Os loses unrolling/inlining the hot loops need; text size was not the binding constraint). Reverted to `-O3` same day; rebuild + re-verify pending. Note: Eden also slowed (hold at 84 s vs ~62 s), another sign the code genuinely got slower, not just icache | — |
| 14 | `be<T>` field-access fast path (gabifix): `get()`/`set()` do a direct byteswapped load/store for true window pointers. Was: ea() wrap recovery + base-indexed load per field access (~7 instrs; decomp PSMTXMultVec 218 instrs with 18 csel/19 cmp) | **v1+v2 CRASHED Eden 3/3** at frame ~140 (sead `isnan(p.x)` OSPanic). Root cause found by inspection: my `set()` 8-byte branch did `(u64)(T)v` — a numeric conversion, so `be<f64>` stores wrote integer-truncated garbage bits (be<f64> is widespread: DisplayDoubleConstant, timing, FPR saves). Fixed to a bit-copy via memcpy. v2 also tests `this − PPC_MEM_BASE < 4 GiB` (unsigned; identity vs old path for token/zone-2/host pointers) replacing v1's `this ≥ 4 GiB`. Write-watch bypass checked: diagnostic-only (`WWHD_WRITE_WATCH`, off by default), plain stores otherwise identical. **Final (v2+f64fix): Eden 3/3 PASS; console 25.15 fps, main 38.96 ms, render 14.18, draws 2420** vs 39.4–39.7 ms baseline — small gain (~0.5 ms, near phase noise), kept in tree (matched ELF saved as build/console-logs/wwhd-be2.elf) | — |

**Session ended 2026-12-12 per owner instruction:** console redeployed with the recomp NRO (`build/switch-dk/wwhd.nro`, non-PGO, 60,865,200 B) after testing try #14; verified running at title (sea_T, frame advancing), debug server up, clocks CPU 1020 / GPU 384 / mem 1331 MHz. Next session: resume from try #14 state (be fast path in tree, light scope v2 in tree, -O3 restored); untested cheap knob noted: `WWHD_PRESENT_DUE_TICKS=1` A/B.

Recomp reference (same phase): 29.99 fps, main 18.7 ms.

## Verified research (subagent, DeepSeek V4.1 Flash 1017, reviewed 2026-12-11)

Full text was returned in-session; verified claims (all exact unless noted):
- Symbol/size counts: fast 550,826 syms / 219.1 MB, recomp 65,362 / 44.5 MB;
  gabi::* 288,852 funcs 65.4 MB; veneers 31,324 vs 0. ✔ (nm verified)
- Body sizes: fl_data_ratio_set recomp 92 B vs decomp 896 B; PSMTXConcat 1632 B vs
  364 B entry + 3384 B body; kankyo_getEnvlight 248 B (recomp, via f_ symbol) vs 776 B;
  setLightTevColorType 10,348 B (recomp) vs 33,764 B; clipSphere decomp 4824 B. ✔ (nm verified)
- Disassembly: PSMTXConcat decomp body re-derives PPC_MEM_BASE per element with ea()
  wrap test; wwhd_ne_ thunk does at()×3 then tail-branches; fl_data_ratio_set prologue
  ~40-50 instrs before first FP op, one __aarch64_read_tp call. ✔ (objdump verified)
- .text pattern counts: bl __aarch64_read_tp 609,406 (fast) vs 945 (recomp);
  mov #0x100000000 463,210 vs 1294. ✔ (objdump grep verified)
- Citations: Decomp.cmake:41-46 ThinLTO refusal; ppc2c.py NAN_PROPAGATION=False;
  core1-wait-plan PGO fixture (30.00 fps @7234 draws vs 28.85); gmem_stack_fresh = memset
  (decomp.cpp:88). ✔
- Corrections to the subagent text:
  - No `WWHD_DECOMP_FAST_NAN` toggle exists (0 hits in repo); NaN-off needs a gabifix patch
    (done in try #7 above, kept — not implicated in crashes).
  - Its "no rebuild" toggle list mixes compile-time defines with runtime envs: LEAF/LOCAL/
    STR/PTR_FRONT/A3_FN/CALL do have runtime `WWHD_DECOMP_FAST_*` getenv switches in
    runtime/src (verified by grep), so reload-only A/B is possible for those; LOCAL=0 is
    known to crash (fastmid) — don't use it as a perf toggle.
  - Its H1–H8 magnitudes are estimates from the pre-fix 49.3 ms profile, not measurements
    of the current build. Re-profile current build with matched ELF before spending on them.
  - Its a3fix-profile caveat is correct and important: prof-title-a3fix.samples (18:29)
    cannot be symbolized with the 19:19 ELF (only 14% of lr-4 are bl, vs 100% recomp).

- **PGO is excluded by owner instruction (2026-12-12):** the decomp build must be a clean
  non-PGO build properly optimized for the hardware. Do not use PGO for this goal.

## Upstream research (subagent, 2026-12-12, ZeldaWWHDRecomp HEAD 0ba6a4bc)

- All upstream hybrid perf work (Nov 7–19, 2026 fast-mode series: PASS_TS, NX_LEAN/AF_INLINE/THUNK_INL,
  COLD_FALLBACK, NOCHECK, MUTEX, PTR_FRONT/CALL_FRONT, HOSTRT_DIRECT, LIBM, NATIVE_MATH, A3_FN/STUB,
  LEAF/LEAF_BARE/BARE_ENTRY, STACKARG, ACCESSOR, HCALL, PTR_IC, SLIM_SCOPE, LEAN_ENTRY…) is **already in
  this tree with upstream defaults** — and we run it (WWHD_DECOMP_FAST=ON). Phone aggregate: ~17.4 → ~9.5–11.9 ms logic/pass.
- **No upstream be<>/ea() fix exists to cherry-pick:** upstream `PPC_MEM_BASE` is a compile-time constant
  (0x1000000000 arm64 Linux/Android), so `load<T>(ea(this))` folds to a direct load; Switch's variable base
  is ours alone. Our gabifix be fast path (try #14) is the right-shaped fix; upstream has no equivalent.
- **No GCC LTO path upstream:** ThinLTO is clang/lld-only (`-flto=thin`, unit_ir.py whole-image −1.69 ms phone).
  Switch GCC refusals/ICEs have no upstream counterpart. (Speculative future lever: zig-clang for units —
  high effort/risk, not tried.)
- Android-only items irrelevant to NRO: `-Bsymbolic-functions` (PLT), Vulkan native-draw gating.
- One cheap untried knob upstream documents: `WWHD_PRESENT_DUE_TICKS=1` (aarch64, env opt-in, OFF both trees):
  CNTVCT_EL0 due-check instead of steady_clock per op, ~0.6 ms/frame on phone. Present-check cost, not logic —
  worth one console A/B (settings/env) after try #14.
- Upstream documented: plain decomp ≈1.3× recomp CPU (M3 Max); per-unit ThinLTO plain = noise; SITE_LR ≈ +3 ms (off); EDGE_LCALL no gain (off/refused).

## Next ideas queue (simple first)

1. (running) Per-unit GCC LTO build (try #11) — Eden check, then deploy + rec.
2. Profile the LTO build (3 s, matched ELF saved aside first) and compare machinery split.
2. Skip-AutoFrame class: bodies with AutoFrame but no Local/FrameLocal/Stack and no
   guest/indirect calls — remove the AutoFrame decl via gen.py text patch (3678 bodies by
   crude census). Must also exclude ptmf/indirect forms and `frame.` uses. Eden-first.
3. PSMTX* header-inline via gabifix (mtx.h inline definitions copied from bodies):
   ~0.5-1.5 ms expected (Concat+MultVec+Copy+Trans hot at title). Eden-first.
4. EntryScope slimming via gabifix (skip saved_current/ok/fc saves where semantics allow):
   ~1 ms hoped, higher correctness risk — only with a clear proof per field.
5. Per-unit GCC LTO experiment in a separate build dir (-flto at ld -r step; whole-image
   ThinLTO is refused by the GCC toolchain, Decomp.cmake:41-46). Historical phone gain
   −1.69 ms/pass. Only if 2–4 insufficient.
6. PGO for the decomp build (docs/pgo.md machinery exists; recomp fixture gained ~1.2 ms
   on a dh=7234-draws scene). Last resort: profile must be retrained per code change.

## Crash postmortems (summary)

- **A3 v1 (try #5):** prepareResources→initializeLayerShadow heap forwarded by residue
  through virtual slot; narrowing missed indirect forwarding. Eden repro: branch to 0,
  lr guest 02798E40 (CascadeShadow::gatherAlternateInputBounds). Fix: indirect-call
  detector in a3_precise (try #6). Also fixed Windows-only path bug in a3_header_calls
  (`/wwhd_src/` search missed backslash paths → always whole-source/unit on Windows;
  result_stub narrowing was likewise disabled on Windows until then).
- **ea() bound (try #7):** see table. Registers at crash: x2=0x21018ca40, x3=0x11018ca40
  (guest atan-table ea 0x1018ca40 ± 4GB wraps), fault 0xfba4f2a40 in U_GetAtanTable via
  TreePacketState::calc sway. Fix: bound 0x300100000 (try #8, verified equivalent by
  exhaustive boundary checks).
- **ts_fast slot race (try #8, found by inspection before deploy):** two writers colliding
  on a slot could publish a mismatched {tp,p} pair. Fixed with seqlock (CAS publish,
  double-checked read) in the same rebuild as try #9.
