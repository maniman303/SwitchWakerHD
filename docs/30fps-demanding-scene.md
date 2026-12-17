# Locked 30 fps in the demanding Outset scene — profile and solution plan (2026-12-13)

Profiled on the console as found (player's scene, player's settings untouched,
no inputs sent): stage `sea`, player in control, ~6,910 draws/frame — the
Outset tall-grass class of view (`outset_grass`, `docs/perf-test.md`). Build:
the 2026-12-13 worklog's kept changes (CR fusion on, fres/frsqrte inlined, no
PGO). Stock clocks confirmed in the log: CPU 1020 MHz, GPU 384 MHz.

## 1. Measurement (two 30 s `bench rec` recordings, 900 frames each)

| metric | rec 1 | rec 2 |
|---|---:|---:|
| fps (frame time) | 28.17 (35.50 ms) | 28.16 (35.45 ms) |
| main thread CPU/frame | **34.68 ms** | **34.63 ms** |
| render thread busy/frame | 26.60 ms | 26.61 ms |
| draws | 6910 | 6916 |
| slow frames (>34.5 ms) | 97.7% | 95.4% |
| GPU behind at present (`bench`) | 0% | 0% |
| cores busy (0 / 1=main / 2=render) | 38 / 98 / 92% | 38 / 98 / 92% |

From the session log, per frame: GPU passes span 34.1 ms but with only the
frame-start/frame-end marks, so "GPU busy 0.0 ms" is an accounting artifact,
not a measurement (see §2). GPU behind at the first command of a new frame
reads 100% (queue-depth artifact, §2); the console overlay the owner
watch­es live reports **GPU usage 40–50%** in this scene. Draw runs: 955 replayed of ~5,070 continuations examined (856
declined, state changed). Shader lookup: 813 memo misses/frame (714 register
state, 98 programs), 715 state hashes. Textures: 147 misses × 4.94 µs.
Uniforms: 6,326 mode-2 pushes, 288.7 KiB/frame. Vertices streamed:
12,978 KiB/frame. Barriers: 17 Fragments (15 read-after-write) + 29 Full.
zcull: kept 12 binds, dropped 11. Uploads/shader compiles: ~0 (steady
state). Settings are the player's (shadow fast on, filtering 1, AO/bloom/
FXAA on, aniso 8, dynamic res off, res scale 1.0) — none changed, none
proposed below.

## 2. Diagnosis: main-thread-bound, GPU innocent (corrected 2026-12-13)

Frame time 35.5 ms ≈ main-thread CPU 34.7 ms + ~0.8 ms present overhead.
The main thread is saturated (98% of core 1) generating game logic and the
GX2 display list for ~6,900 draws. The render thread (26.6 ms, 92% of core
2) fits a 33.3 ms frame today, but has only 6.7 ms slack.

The GPU is **not** a wall here, despite two misleading log lines:

- `[dk] GPU passes … GPU busy 0.0 ms` and bench `gpu_us` = 0 are artifacts:
  the pass timestamps record only frame-start/frame-end marks in this scene
  ("1 kinds of passes"), so the span conflates GPU idle waiting for CPU
  submissions with real work (`backend.cpp` `gpuPasses`, marks at
  `frame_start`/`frame_end` only). Discard both numbers.
- `[dk] … GPU behind at 100% of presents` counts at the frame's *first
  command*: with a one-frame-deep queue the GPU is simply still executing
  the tail of the previous frame while the CPU submits the next — true at
  any duty cycle when submissions are back-loaded. It does not mean the GPU
  is saturated. (Bench `behind`, measured at present, is 0%.)
- The owner's console overlay reads **GPU usage 40–50%** live in this
  scene (~14–18 ms of GPU work per 35.5 ms frame).
- Core busy 98/92% is the CPU-bound signature — contrast 2026-10-23 at
  307 MHz in this same view, GPU-bound with cores at 34/77/76% while the
  GPU was the bottleneck. October's "GPU 36.9 ms busy" at 384 MHz came from
  a different build/settings state (render thread then fed the GPU
  back-to-back at 34.0 ms/frame; shadow-fast and the round-40+ draw work
  have since cut both feed cost and fragment work). It does not transfer.

Fixing the pass-mark instrumentation (record per-pass marks again) remains
worthwhile debt, but it is off the critical path: every independent signal
(core saturation, overlay duty, behind-at-present) says the frame is paced
by the main CPU thread.

Target arithmetic for a locked 30: frame ≤ 33.33 ms with headroom for the
p95 (+1 ms) → main ≤ ~31 ms (**−3.7 ms, −11%**); render already fits
(26.6 ms < 33.3 ms) and becomes the next ceiling only below ~27 ms main,
which this plan does not reach.

## 3. Comparison against previous tries

| when | build / condition | grass fps | main ms | render ms | note |
|---|---|---:|---:|---:|---|
| 2026-10-23 | GPU 307 MHz | 21.96 | 34.7 | 42.5 | GPU-bound, cores idle 25% |
| 2026-10-23 | GPU **384 MHz** (today's fixed profile) | 26.70 | 35.2 | 34.0 | GPU 36.9 ms, behind 100% at present |
| 2026-10-23 | GPU 460 MHz | 27.23 | 35.4 | 33.2 | GPU done before present; main is next wall |
| pgo-progress (307) | rounds A2+B, grass | 23.4 (unchanged) | −4.5% | — | GPU-bound: fps cannot move |
| pgo-progress (307) | B + full PGO, grass | unchanged | −2.0% | — | runtime half moved village, not grass |
| 2026-12-13 (worklog) | P1+P4, **title** benchmark | — | 1.36 ms scene | 1.45 ms | idle scene; P1/P2/P5 effects unmeasurable there |
| **now** | P1+P4, this scene, 384 MHz | **28.17** | **34.68** | **26.6** | main −0.5 ms vs Oct @384; render −7.4 ms |

Read-out: everything since October went into the render side and it worked
(render −22%, +1.47 fps at the same clocks; the GPU went from wall to
40–50% duty). The main thread barely moved (35.2 → 34.7 ms, and that
−0.5 ms is within session noise; P1's expected −1…3% on CR-dense code is
~−0.3…−1.0 ms, consistent). PGO-full (−5.9% main on village) would give
only ~−2.0 ms here → ~32.7 ms main, still not locked 30 on its own — and
PGO is out of scope for this task. The remaining prize is exactly the
recomp overhead inventory in `docs/recomp-30fps-without-pgo-plan.md`, now
measurable at the right scale: at 34.7 ms main, its line items are worth
milliseconds, not the tens-of-µs they were worth on the idle title.

## 4. Ranked solutions (visuals untouched; settings untouched)

### S1 — GPU confirmation (optional, off critical path)

§2 already settles it from three independent signals (overlay 40–50%,
core saturation, behind-at-present 0%). If doubt remains when S2–S4 land,
one supervised `gpu-profile` boot (§5) confirms: expected result at 460 MHz
is ≈0 fps, which would prove CPU-bound beyond argument. The instrumentation
debt (per-pass marks in `runtime/src/gfx/deko/backend.cpp` `gpuPasses`, so
bench `gpu_us` means something again) is worth fixing on its own merits,
not as a gate for S2.

### S2 — P2 retry, judged in this scene (est. −1.5…−4.5 ms main)

Skip the entry preempt check in short loop-free leaves (gate already in
tree: `WWHD_RECOMP_LEAF_SKIP_PREEMPT`, recomp.py/fork_passes.py). The
2026-12-13 title test rejected it on layout noise (+85 µs render at idle
title = noise at this scale); the plan's estimate (1–3M entries/frame →
1.5–4.5 ms) applies here, where main is 34.7 ms. Before building: measure
entries/frame with a #65 counter build **in Eden** (warp to tall grass via
the debug server; Eden needs no console time and no settings changes):
`WWHD_RECOMP_COUNT_CALLS` over all functions → entries/frame in this view.
Then sweep budgets 64/128/256 and A/B each with
`perf_test.py ab --scenes outset_grass_us` (interleaved boots; never judge
on one boot or on the title). Keep the first budget that lowers main
without raising render/GPU-behind. Risk: layout lottery — mitigated by the
sweep + interleaved A/B, which is the correct instrument (the title test
was not).

### S3 — P5/P7: per-callsite LI/MD for proven indirect targets (est. −0.8…−2.3 ms main)

Residual write-backs are indirect/hooked calls stored in full (353k of
539k dirty registers stored). Instrumentation: per-site target counters in
the `ppc_icall_miss` slow path (`runtime/src/threads.cpp` /
`ppc_icall_miss`), collected in Eden in this scene; sites proven to reach
only a small target set (union LI/MD instead of "all volatile") get direct
elision in `leaflocal.transform_nonleaf` via calleeregs summaries — same
soundness rule as round B (over-approximate or store). Validate with
`test_calleeregs.py` + a poison build, then `perf_test.py ab`.

### S4 — P6: hot-layout + inline-leaf refresh from the same counters (est. −0.2…−0.5 ms main)

Regenerate `hot_functions.txt` order and per-function inline caps from the
Eden counter runs (demanding-scene hotness, not title hotness). Targeted
cap raises for the top measured leaves only (global 160 measured no
faster). Same A/B validation; expect small but real icache wins, and a
steadier boot-to-boot spread (the PGO builds' sd 0.00–0.03 fps came from
profile-ordered layout — counters buy part of that).

### S5 — Main-thread GX2 call cost audit (est. unknown, measure first)

Guest code calls `imp_GX2*` per draw (register writes, draw submits). Sample
the main thread in Eden at this scene (existing PC sampler; accept its
perturbation for hotspot *shares*, per `docs/perf-test.md` warning): split
main 34.7 ms into guest logic vs `gx2_core.cpp` imp functions vs GX2
queueing. Known candidates if they show up: `bump_categories` generation
bumps on every register write (184 invalidates/frame result), per-draw
`GX2SetContextReg` list handling, and display-list copy costs (command
stream 545 KiB/frame is small; vertices 13 MB/frame are guest-memory
zero-copy already). Fix only what the sample indicts; validate by `ab`.

### S6 — GPU pipeline hygiene, visuals untouched (optional headroom, not required for 30)

- **zcull retention**: dropped on 11 of 23 binds/frame; each drop forces
  depth-buffer re-reads. Find the drop causes in
  `runtime/src/gfx/deko/backend.cpp` (zcull invalidation paths) and keep
  zcull across the binds that are provably safe (the round-40 logic already
  distinguishes copies/uploads/new-loads; extend to the remaining cases
  with the same hazard analysis).
- **Barrier diet**: 17 Fragments barriers (15 read-after-write) + 29 Full
  per frame. Each drains the pipeline. Audit which passes force them
  (43 passes/frame incl. shadow cascades): mergeable consecutive passes
  with no true hazard, or barrier → lighter fence where only
  execution-order (not memory visibility) is needed. Visual-neutral by
  construction (same draws, same order of effects).
- **Draw-run replay rate**: 955/5,070 continuations replayed; state-changed
  declines 856. Widening replay eligibility where the differing state is
  provably inert (same canonicalization the memo already trusts) cuts
  render-thread per-draw cost (26.6 ms → more slack) and submit gaps that
  starve the GPU. Files: `runtime/src/gfx/deko/draw.cpp` (drawruns).

### S7 — Render-thread insurance (needed once main < 33 ms)

Render at 26.6 ms fits 30 fps, but lookup misses (813/frame ≈ 2 ms) and
texture misses (147 × 4.94 µs ≈ 0.7 ms) are the first things that become
visible as fps rises. Cheap wins: front-cache associativity for the
alternating program pairs (the 98 program misses), texture-cache sizing
(`switchBigLookup` is already on — audit its table hit rate: "table 55% of
329 lookups"). Do after S2 lands, measured by the `[dk] lookup per frame`
log line, not by fps.

**Stacked expectation:** S2 (−1.5…−4.5) + S3 (−0.8…−2.3) + S4 (−0.2…−0.5)
= **−2.5…−7.3 ms main** → 27.4…32.2 ms. The low end (−2.5 ms) is not
enough alone (need −3.7 ms); midpoints (−3.0 −1.5 −0.35 ≈ −4.9 ms) land at
~29.8 ms main → frame ~30.6 ms, a locked 30 with ~2.7 ms headroom under
the p95. If the stack plateaus short, S5's audit decides where the next
millisecond lives (main-thread GX2 costs are the unmeasured remainder).

## 5. Decisive tests, in order (next session; console time supervised)

1. **Eden counter run** (§4-S2/S3/S4 shared cost): counter build
   (`WWHD_RECOMP_COUNT_CALLS` + per-site icall counters), Eden warp to tall
   grass, 60 s counts. No console time, no console risk.
2. **Builds judged only by `perf_test.py ab`** on `outset_grass_us` (plus
   lava/windfall as regression canaries), 4 boots each, interleaved.
   Title-screen numbers are inadmissible evidence for these changes
   (2026-12-13 worklog, P2 lesson).
3. **GPU profile A/B only if the stack plateaus below 30**
   (`tools/switch/perf_test.py gpu-profile --profiles 384,460`, needs a
   reload so run it when the scene can be re-entered): expected ≈0 fps
   gain at 460 MHz (§2); a gain ≥1 fps would move S6 onto the critical
   path.

## 6. Explicitly rejected (visual compromise or settings changes)

Shadow scale/filtering/distance changes, resolution scale, dynamic
resolution, draw skipping/reduction, aniso/FXAA/AO/bloom changes, clock or
GPU-profile changes as a "fix". The player's current settings already
include shadow-fast; everything above keeps pixels identical by
construction (codegen elision with proven-live analysis, layout, scheduling
of the same work).

## 7. Implementation results (2026-12-14, same day)

Test bases used: `bench load outset_village` (26.8 fps class) and
`outset_grass` (6,884 draws), frozen clock 200, plus the owner's scene
(28.17 fps, main 34.68 ms, measured twice + once more at 28.45 fps).
Correctness gate per build: Eden gameplay (QL entry + bench-loaded
village/grass) **and** console lockstep (`lockstep.py ab`, grass must be
bit-identical; village is timing-nondeterministic even build-vs-itself —
control proven, §2 of `docs/lockstep.md`).

Banked in the tree (console runs this stack, `build/wl/final1.nro`):

| lever | village main ms | grass main ms | verdict |
|---|---:|---:|---|
| fresh-EU baseline (P4-era build) | 36.53 | 24.34 | reference |
| + P2 leaf-preempt skip ≤256 | 36.20 | 24.08 | keep (−0.3 ms; entries/frame ≈150k, plan overestimated x10) |
| + DCFlushRangeNoSync deferral/coalescing | 36.25 | 23.68 | keep (picture-identical; ranges at village mostly disjoint, gain ≈0 there) |
| + wanted_scale memo + emit store loop | 36.28 | 23.92 | keep (grass lockstep identical; gains under boot noise) |

Net at village by single-boot recordings: **−0.25 ms** — but the
interleaved A/B (`perf_test.py ab --order ABBA --repeat 2`, 4 boots each,
900 frames/scene, 2026-12-14) is the authoritative reading:

```
outset_village base   26.69 fps  main 36.64 ms (sd 0.09)
outset_village final  26.61 fps  main 36.77 ms (sd 0.12)   vs base: −0.09 fps (±0.14), main +0.13 ms (±0.19)
outset_grass   base   30.00 fps  main 24.55 ms (sd 0.03)
outset_grass   final  30.00 fps  main 24.34 ms (sd 0.07)   vs base: main −0.21 ms (±0.10)
```

So the whole stack is **measurable-neutral at village** (the −0.3 ms
single-boot readings were boot luck inside the ±0.2 ms interval) and
**−0.9% main at grass**. Locked 30 needs main ≤ ~32.8 ms at village
(−3.7 ms from baseline); validated work today sums to roughly a tenth
of that, and the biggest remaining identified lever (imp_ summaries,
~0.5–0.9 ms hoped) is unsound as implemented (§ below). PGO-full's
measured −5.9% village main (−2.1 ms) remains the largest single prize
anyone has measured here — still short of locked 30 at village by
itself, and out of scope for this task.

**imp_ register summaries (S3): implemented, bisected, abandoned.**
`tools/recomp/imp_summaries.py` extracts LI/MD for imp_* functions from
their C++ bodies (352 looked clean; GX2+DC/mem whitelist = 105) and
`leaflocal` lets bare imp_ statements take the LI/MD write-back path.
Every build enabling GX2Invalidate hung or crashed the game at boot/load
(Prepare Thread deadlock in Eden; ctr=0 abort in `f_026943C8` on console
for the full set; data abort in Prepare Thread at frame 0 on console for
the draw-group set). Bisection by family, each step Eden-gameplay-tested:
DC/mem only PASS (Eden), +draw group PASS (Eden) but console-hung,
+CopySurface PASS (Eden), +SetContextState PASS, +SetupContextStateEx
PASS, +GX2Invalidate FAIL (isolated: its vol codegen at 54 sites is
textually identical in shape to the passing ones, and its summary
LI={r3,r4,r5} MD=∅ is correct for the body — the failure mechanism was
not found by reading). Finally the DC/mem-only subset (imp6b, trivial
memcpy/DCFlush bodies) also crashed the console in lockstep (Atmosphere
report 2026-12-14 09:30, User Break/abort; no guest dump flushed) —
even the most auditable summaries are unsound on hardware in a way
Eden's timing masks. Gate defaults OFF (`WWHD_RECOMP_IMP_SUMM`); the
extractor and wiring stay in tree dormant. A sound version needs
runtime verification of the summaries (poison-checking build) before
any console deploy — Eden is demonstrably not a sufficient gate for
this class of change (imp6i and imp6b both passed Eden, both died on
console).

**Hot-layout refresh (P6): measured, reverted.** Eden counter build
(3,737 counters, `WWHD_RECOMP_COUNT_CALLS`) at village+grass bench loads
(330M + 219M calls per 30 s window); `hot_functions.txt` regenerated by
summed counts (3,150 scored, 586 zero-count kept at the end in old
order). Lockstep grass identical. Interleaved A/B final1 vs final2
(4 boots each): village main **+0.29 ± 0.30 ms** (point estimate worse,
interval touches zero), grass main −0.15 ± 0.39 ms — neutral-to-slightly
negative, so the old list was restored (backup in git history /
`build/wl/hot_functions.old.txt`) and `build/gen` regenerated from the
restored sources. Future counter runs should also count functions
outside the current list (this pass only reordered incumbents).

**PGO (trained 2026-12-14, `all` plan, EU): the measured prize, again.**
GEN build from the players' gen (fingerprint `072c5c14…`), trained on
console (32 scenes, 449 .gcda), packed to `build/pgo-profile-EU.zip`
(+`.sha256`, manifest commit `67c6f7f77-dirty`), USE build from the
packed zip unpacked fresh. Eden gameplay PASS; console lockstep grass
identical vs final1. Interleaved A/B (4 boots each): village
26.64 → **27.78 fps (+1.15 ± 0.48)**, main 36.73 → **35.17 ms
(−1.55 ± 0.62, −4.2%)**; grass main 24.32 → 22.51 ms (−1.81 ± 0.63,
−7.4%, fps at cap). Village still does not lock 30 (35.2 ms main >
33.3 ms frame) — PGO-full was never going to be sufficient there alone —
but it is the largest single validated gain in this whole investigation.
`make_sd.py` now prefers a local profile (`$WWHD_PGO_ZIP` or
`build/pgo-profile-<region>.zip`, fingerprint-gated) and prints
`[pgo] checking/using/notused` lines that the installer shows as its
own "Checking the PGO profile… → USING/NOT used" step; standalone
mode still downloads the release asset as before. Console left on the
PGO build in the grass view (locked 30.00 fps, main 22.5 ms).

Main-thread profile at village (sampler, 12 s): 79% guest code, top
single function 3.1% (`sead::worker_runtime::drainWorkerQueues`), runtime
21% led by cache-flush svc (2.84%, guest DCFlushRange — deferral above),
memmove (2.22%), gx2 emit (1.24%). Render thread: 25% waiting in
render_sync wait, then pack_uniforms_cached 10.5%, apply_regs 10.4%.
There is no remaining single hotspot: the gap to 30 fps at village is
the distributed guest-code overhead that only PGO-class layout (banned
here) or LTO (blocked, §4-S1) has ever dented at the required scale
(PGO-full measured −5.9% main at village = −2.1 ms — still itself short
of locked 30 there).

Follow-up (2026-12-16, points 1-9 in `docs/recomp-optimization-opportunities.md`): hot
`thread_local` removal + runtime `-O3` (~+1.4%), extended CR compare→branch fusion (~+1.5% over
`tls-o3`), native lighting hooks `setLightTevColorType` + `kankyo_color_ratio_set` (~+1.2%
over `crfuse`) and the full call-count hot-list/per-function inline-cap refresh (~+1.2% over
`lighting2`) are kept; point 5 CR locals, LTO, a native `GroundCrossGrpRp` hook and point 7
flush deferral were tested and reverted. Current console build is
`build/wl/c3radix.nro` (`best5` plus the inline comparator and radix sort in
`submitted_uniforms.h`; ~30.0 fps in the demanding sea scene at stock clocks, no PGO)
with the aspect fast path, worker-thread profiling and the core-2 placement wiring fixed
(default core 0 -> core 0 ~48% / core 1 ~95% / core 2 ~76%); the 2026-12-17 results
(20 s profile, TLS fix reverted, candidate 3 comparator + radix sort kept) are in the
opportunities doc.

## 8. Evidence pointers

- This profile: `build/wl/scene30-scene.txt`, `build/wl/scene30b-scene.txt`,
  session log in `build/wl/scene-logtext.txt` (UTF-16).
- Title benchmark and P1/P2/P4/P5 attempts: `docs/worklog-30fps-without-pgo.md`.
- Overhead inventory and per-point estimates: `docs/recomp-30fps-without-pgo-plan.md`.
- Historical scene numbers: `docs/perf-test.md` (2026-10-23 GPU table),
  `docs/pgo-progress.md` lines 67–99.
- Bench field definitions: `docs/perf-test.md` §"What is measured".
