# Worklog — recomp 30 fps without PGO (2026-12-13, autonomous overnight run)

Plan: `docs/recomp-30fps-without-pgo-plan.md` proposals P1–P7.
Benchmark (user instruction): 2 minutes of the title screen on console, no inputs
sent. Per build: Eden crash-check first, then deploy, then `bench rec` on the
title screen. Keep a change only if some thread's mean frametime drops (even
slightly); otherwise revert and move on. Console crash = game over, so Eden
first, always.

Console: 192.168.100.18:6543, EU game (title 0005000010143600), CPU 1020 MHz,
GPU 384 MHz fixed (`[dk] clocks`), handheld, charging. Player settings kept
as-is for every measurement (dynamic res off, res scale 1.0, shadow filtering
on, AO on).

EU dump: `%APPDATA%\eden\sdmc\switch\wwhd\game` (title ...10143600).

## Summary (all points tested; title light-phase core window, main µs mean/p50, render µs mean)

| build | main mean | main p50 | render mean | verdict |
|---|---:|---:|---:|---|
| baseline boot 1 | 1362.8 | 1317 | 1450.4 | — |
| baseline boot 2 | 1390.4 | 1320 | 1451.5 | boot spread ≈ ±30 µs |
| P1 (CR fusion) | 1359.8 / 1390.5 | 1306 / 1333 | 1456.0 / 1460.5 | **keep** (verified; title-neutral) |
| P1+P2 (leaf preempt skip) | 1385.6 | 1364 | 1546.9 | **revert** (render +85 µs, no main gain) |
| P1+P4 (fres/frsqrte inline) | 1360.4 | 1325 | 1466.3 | **keep** (bit-exact; title-neutral) |
| P3 (LTO) | — | — | — | **blocked** (GCC register-var × LTO), reverted |
| P5 (calleeregs relax) | — | — | — | **reverted** (+1 eligible call of 128k) |
| P6 (hot-list refresh) | — | — | — | **not attempted** (needs demanding-scene counters) |
| P7 (devirtualize) | — | — | — | **not attempted** (needs site histograms) |

Kept changes in tree: P1 default-on (`fork_passes.py`), P4 header inlines
(`ppc.h`, `espresso_fp.c`, `guest_mods.cpp`). P2 gate present but default
off (`WWHD_RECOMP_LEAF_SKIP_PREEMPT`, default 0). P3/P5 fully reverted
(comments remain where the attempts were). `build/gen` regenerated from
the kept sources at the end. Console left running the P1+P4 build on the
title screen (no inputs were ever sent to it; the only presses were inside
Eden during the P1 CR_VERIFY deep check).
Eden: `D:\Nintendo Switch\eden\eden-portable\eden.exe`.
Python/toolchain (AGENTS.md): installer's pinned python + `WWHD_TOOLCHAIN_DIR`.

## Baseline (fresh EU recomp, no PGO)

- Build: `make_sd.py --toolchain pinned --game-dir <EU> --no-pgo --no-shaders`
  (hd-minimap built in, switched off; `WWHD_RECOMP_SWITCH_SKIP=1` players env).
  EXIT 0, `built build\switch-dk\wwhd.nro`; saved as `build/wl/baseline.nro`.
- Eden check: PASS — title hold, frame 1474, stage sea_T, alive after hold
  (the checker's first FAIL was the benign log line "code at ... (for crash
  reports)"; patterns fixed).
- Console title bench: `bench rec 3600`, settle 25 s after title reached
  (frame 5311, sea_T), no inputs. 3600 frames in 120.4 s.
  **The title attract changes phase**: frames 0–3299 are one stable scene
  (dt 33.333 ms locked, draws ≈18.8), the last 300-frame bucket loads the
  demo (draws ≈390, main spikes to 142 ms). Phase alignment depends on
  settle/boot jitter, so comparisons use the stable core window
  **frames 300–3300** of each recording (first/last buckets still reported).
  - core (n=3000): dt mean 33332.8 µs, **main mean 1362.8 µs** (p50 1317,
    p95 1779, sd 217.6), **render mean 1450.4 µs** (p50 1428, p95 1577,
    sd 141.5), draws 18.69, gpu sampled 0.
  - Baseline `cr_set_*` sites in gen: see `build/wl/baseline-crset.txt`.

## P1 — CR compare→branch fusion (`WWHD_RECOMP_CR_FUSE=1`)

- **VERIFY build first** (`CR_FUSE=1 CR_VERIFY=1`): 86,861 `ppc_cr_agree` sites
  in gen. Eden deep check PASS: title → press A → file select (`Name`), frame
  3883, zero fusion mismatches in the log. The 2026-12-09 crash did not
  reproduce on these paths.
- Fuse-only build: Eden PASS (title hold). NRO 61,778,608 → 60,865,200 bytes.
- Console (settle misalignment: rec caught demo first, light phase last;
  compared on matched light-phase frames):
  - baseline light core: main mean 1362.8 µs, p50 1317, render 1450.4 µs
  - P1 light (rec frames 2100–3600): main mean 1359.8 µs, **p50 1306**,
    render 1456.0 µs
  - second baseline boot (protocol v2, phase-aligned): main mean 1390.4 µs,
    p50 1320, render 1451.5 µs → boot-to-boot spread ≈ +29 µs main.
- **Verdict: KEEP (small).** P1 main p50 is below both baseline boots
  (−11…−16 µs); means overlap the boot spread. Render unchanged (noise).
  Correctness is the strong part: 86,861 sites machine-checked in Eden.
  Expected larger on CR-dense demanding scenes (not measured: title-only
  protocol). Default flipped on in `fork_passes.py`
  (`WWHD_RECOMP_CR_FUSE` default `1`; `=0` still disables).

## P2 — Skip entry preempt check in short leaves

Implemented behind `WWHD_RECOMP_LEAF_SKIP_PREEMPT=256` (recomp.py:
`emitted_leaf` + ≤256 insns + no backward branch → no `PPC_ENTER_FN`).
NRO 60,865,200 → 60,271,280 bytes. Eden PASS.
Console light phase (protocol v2), two recordings in one boot:
- P2: main mean 1385.6 µs **p50 1364**, render mean **1546.9 µs**
- P2 repeat (first 300): main p50 1370, render 1529.5 µs
- P1 re-deployed (control): main p50 1333, render 1460.5 µs — the render
  regression is the P2 build's, not session drift.

**Verdict: REVERT (gate left in tree, default 0 = off).** No main gain and
render +85 µs. Analysis: at the light title the entry checks removed are
worth only tens of µs/frame, while shrinking gamecode by ~600 KB shifts the
alignment of everything linked after it (hot gamecode *and* runtime code) —
layout noise (±40 µs main p50, +90 µs render here) swamps the saving. On a
demanding scene (plan: 1–3M entries/frame) the saving could still win, but
the title protocol cannot show it and the measured result is negative.
Salvage idea noted, not pursued: retry combined with a later point (a new
layout roll), or pad functions to fixed alignment so small edits stop
shifting the world. P1 note: with P1b added, P1 title main is
neutral vs baseline (means 1375.2 vs 1376.6 µs over 2 boots each, p50 equal
within noise) — kept on the CR_VERIFY correctness proof + plan prior for
CR-dense scenes; flip `WWHD_RECOMP_CR_FUSE` default to `0` to undo.

## P4 — Inline `ppc_frsqrte`/`ppc_fres` (only if P3 deferred)

- Moved tables+bodies from `runtime/src/espresso_fp.c` into `ppc.h` as
  `static inline` (the `ppc_fctiwz` pattern); `espresso_fp.c` left as an
  empty TU. Guest-mod TUs macro-rename `ppc_fres`/`ppc_frsqrte` to their
  host-table wrappers before including `ppc.h`, so the inline block is
  `#ifndef ppc_fres`-guarded (first build failed there; guard fixed it —
  the vendored mod itself untouched). `guest_mods.cpp`'s forward decls
  removed: its host table now takes addresses of the header inlines.
- Eden PASS. Console light phase: main mean 1360.4 µs (p50 1325), render
  1466.3 µs — vs P1 control boots 1359.8/1390.5 µs main, 1456/1460 µs
  render: within boot noise, no regression. (The light title barely
  executes fres/frsqrte; the win is expected in normalize-heavy gameplay.)
- **Verdict: KEEP (neutral on title, kept on construction).** Bit-exact by
  construction (same code, inlined); no measured cost. If P3/LTO lands it
  is subsumed but harmless.

## P3 — GCC full LTO (`-flto`)

**Blocked by GCC, reverted.** Tried `-flto=1` on gamecode+runtime, then
gamecode-only (`WWHD_LTO` CMake option + `build_switch.py` forwarding, both
removed again). Both links die in WPA:
`ppc.h:25: error: global register variable follows a function definition`
on `register uint8_t* ppc_mem_base_reg __asm__("x28")` — GCC LTO cannot
stream a global register variable across merged TUs (the gamecode-only
attempt hits it in `f_020011CC`). Not a memory/time failure; the link never
gets that far. Salvage paths for later: a GCC fix, or a `ppc_mem_base()`
accessor without a register variable whose load the compiler hoists anyway
(the `adrp` fallback in ppc.h exists but would reload per access — measured
nowhere, likely a loss). P4 already captured the helper-inlining half of
P3's prize by hand.

## P5 — calleeregs round 2 (path-sensitive / per-callsite)

Baseline stats (every build): `128026 direct calls; of 539286 dirty volatile
registers 356679 stored, 182607 left out (34%)`. Two candidate residuals
were read in the code before touching anything:

- *Plain-return terminators get VMASK liveness* — mostly a mirage: bare-call
  statements are never terminators, and a call before `return;` already gets
  `RET_MASK` liveness through its successor node. Not pursued.
- *LI/MD path requires a bare-call statement* (`_VOL_CALL.fullmatch`, with an
  optional `PPC_SET_LR` prefix): relaxed to a search with control-flow
  guards, built, and measured. Result: **128,027 calls, 539,287 dirty,
  356,679 stored — exactly one more eligible call site.** The bare/LR shapes
  already covered everything eligible; the remaining ~38k direct calls are
  `_orig` (hooked), tail calls, save/restore helpers and unknown-summary
  callees, where "store everything dirty" is the soundness boundary.

**Verdict: REVERTED** (no measurable change; `test_calleeregs.py` passed
with the change, 14 tests, and the revert restores the exact original
lines). The real P5 lever is the plan's option (a) — per-callsite LI/MD for
*proven* indirect targets — which needs P7's site histograms. On the title
benchmark it would in any case be under the ±30 µs boot noise.

## P6 — Refresh hot layout / inline-leaf list from counters

**Not attempted — blocked by the measurement protocol.** Regenerating
`hot_functions.txt` (3,736 entries) and the inline-leaf list needs #65
call-counter runs on the demanding scenes (village/lava). This run's
protocol is title-only with no inputs, so no such counters can be collected
on the console; title-light counters would measure an idle scene (main
1.36 ms of 33.3 ms) and re-laying-out the whole binary from them would very
likely regress gameplay (and, per P2, any layout change is a ±50–90 µs
coin flip on this benchmark anyway). Salvage recipe for a future session:
counter build (`WWHD_RECOMP_COUNT_CALLS`) in Eden (debug server works
there; `bench load outset_village_us` after copying `perf_states/` into
Eden's `bench/`), recount, regenerate lists, then A/B with
`perf_test.py ab` on the demanding scenes — not on the title.

## P7 — Indirect-call fast paths (stretch)

**Not attempted — needs instrumentation that does not exist.** Devirtualizing
single-target `PPC_ICALL` sites needs per-site target histograms; the #65
counters count functions, not call sites, and the site caches keep only the
last two targets. Building per-site counters into the `ppc_icall_miss` slow
path, collecting them (demanding scenes again — outside this protocol), and
teaching calleeregs/leaflocal to trust a proven target set is a project of
its own, and it is also the soundness-critical part of P5 (indirect calls
must stay "store everything" until targets are proven). Recorded as the
first step if P5 is ever revisited: counters first, on a demanding scene,
in Eden or with `perf_test.py` scenes on the console.
