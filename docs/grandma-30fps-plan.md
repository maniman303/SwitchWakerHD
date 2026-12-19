# Outside grandma house: plan to stable 30 fps (non-PGO EU)

Date: 2026-12-19. Target: the save spot outside grandma house on the
non-PGO EU build at stock clocks (CPU 1020 MHz / GPU 384 MHz / memory 1331 MHz),
Default shadows / filtering 0.

Evidence: `build/wl/new_scene_bench2.log`, `build/wl/new_profile_save.json`,
`build/wl/new_profile_run.log`, `build/prof/new_save.samples`,
`build/prof/new_save_{game,render,worker2,update_ubo}.txt`,
`build/wl/new_save_callers.txt`. Rule: keep the picture identical, touch no
player setting, no clock, no PGO, never edit `decomp/`.

## 1. Baseline and budget

| metric | measured |
|---|---:|
| `scene_bench2.py` (50 s) | **29.50-29.75 fps**, 7252 draws |
| `bench rec 300` | 29.75 fps, median frame 33.61 ms, p95 **34.70 ms** |
| main thread | **32.73 ms** median (72.5% game code / 27.5% runtime) |
| render thread | 24.58 ms (26.5% parked; ~8 ms slack) |
| GPU active | 23.0 ms/frame (**68-69%**) |
| GPU passes | main 7.8, 640x360 color26 3.5, FXAA 3.2, shadow 1.3 ms |

30 fps requires frames <= 33.33 ms. Median main is 32.73 ms but the frame is
33.61 ms and p95 is 34.7 ms, so the realistic target is main median
**<= 31.5 ms** (about -1.2 to -1.5 ms) with tail reduction. GPU and render have
8+ ms slack; work there cannot fix this spot until main drops below 33 ms.

## 2. What is already tested and must not be repeated

This is a guard against re-proposing experiments already recorded as neutral or
negative in `docs/recomp-optimization-opportunities.md`,
`docs/30fps-demanding-scene.md`, `docs/core1-wait-plan.md` and
`docs/submission-pipeline-design.md`.

| idea | prior test / result | status here |
|---|---|---|
| Same-thread flush batching / generalized `NoSync` deferral (`flushall`, P2, D2') | `svcStore` fell 3.36% -> 2.20% but `drainWorkerQueues` grew 2.22% -> 4.88%; fps neutral or **-0.33 fps**; reverted | **Rejected.** Do not retry same-thread batch/4 KiB merge. |
| `flush_deferred` in-place sort/merge + capacity retention | bundled in `flushall.nro`, reverted with it; never A/B-tested alone | Not counted as a known win. At most an isolated micro-benchmark later, not a primary phase. |
| `switch_cache` TLS pending flag (`tlsfix`) | -0.2 fps, both pairs lower; reverted | **Rejected.** |
| Per-group native `GroundCrossGrpRp` hook | 3.21% native vs 2.50% original; slower; reverted | **Rejected.** Census/higher-level work only. |
| Worker scheduling (`workerboost`, `tick_us`, `core2host`, worker wakes) | neutral within noise, some regressed; kept defaults unchanged | **Do not retry** without new evidence. |
| Display-list snapshot copy on render thread (D2) / unsafe address memo (D3) | disproved: guest rewrites uniforms inside a frame; D1 snapshot copy is required | **Rejected.** Do not repeat. |
| PGO, full LTO, CR locals, DrawDone deferral, clock/GPU-profile changes, quality/settings reductions | measured neutral/reverted or forbidden | **Rejected.** |
| Render-thread micro-optimizations (`pack_uniforms_cached`, `draw_impl`, etc.) | render will be the next wall only once main <33 ms | **Out of scope for this spot now.** |
| Native lighting hooks `02562F5C` / `02555E5C` | implemented, kept (~+1.2% over prior build) | Already in tree; **micro-optimizing them is open** and is the best-evidenced next step (docs explicitly recommend it). |
| Aspect hook fast path | implemented, kept as low-risk reduction; combined A/B within noise | Further residual cleanup is untested but small; do not count large gain. |
| Submission/ranges hot paths (`gx2::emit`, `ShapePacket::submitShape`) | radix sort in `submitted_uniforms.h` kept (+0.7%, drain 2.43->1.23%); emit/submitShape remain open candidates in docs | **Open, untested.** |
| Core-0 flush helper with ticket handshake | listed in `core1-wait-plan.md` P3 / opportunities "Candidate 1" as **untested**; all same-thread flush variants failed | **Open but high absorption risk.** Only after lower-risk work, with strict stop rule. |
| Collision descent higher-level/census approach | old "collision-descent mod" listed as unimplemented; per-group hook failed | **Open**, must start with census/data. |

## 3. Where the 32.73 ms goes

Overlapping views (a cost can appear in two rows, e.g. cloud draws and their
flush share). Main-thread self time of the 20 s profile.

| bucket | evidence | approx ms/frame |
|---|---|---:|
| Cache write-back / flush | `svcStoreProcessDataCache` 4.03%, `flush_deferred` 0.83%, TLS `__aarch64_read_tp` 0.63% (part), `_malloc_r` 0.30% | **1.8-2.0** |
| Collision + mass checks | `GroundCrossGrpRp` 1.84%, `WallCorrect` 0.97%, `WallCorrectGrpRp` 0.93%, `WallCorrectRp` 0.73%, `cM3d_CalcPlaHD` 0.75%, other descent helpers, `dCcMassS_MngNative::Chk` 0.69% + divide 0.61% | **3.0-3.3** |
| Sea / clouds / waves | `drawVrkumo` 1.11%, `drawWave` 0.43%, `wave_move` 0.73%, `vrkumo_move` 0.30%, `daSea_packet_c::execute` 0.71%, cloud-shadow `MTXConcat` 0.73%, plus cloud/wave flush share ~2.4% | **2.5-2.9** |
| J3D / skin / animation / model | `ModelBinding_build` 1.15%, `WorldSkeleton_l` 1.21%, `calcJoints` 0.85%, `ShapePacket::submitShape` 1.21%, `updateLighting` 0.73%, `uploadMatrixValues` 0.73%, animation curve helpers ~1.8%, `J3DUClipper::clip` 0.73% | **2.8-3.2** |
| Lighting hooks | `hook_02562F5C` 0.91%, `hook_02555E5C` 0.97%, `setLight_bg` 0.95% | **0.9-1.1** |
| Display-list snapshot copy | `memmove` 2.29%; 2.12% from `call_display_list` -> `submitDisplayLists` | **0.69** |
| GX2 staging | `gx2::emit` 1.94% | **0.63** |
| Worker drain wait | `drainWorkerQueues` 1.88%; worker2 ~24% active (`submitShape` 3.38%, `gx2::emit` 3.12%, range sort ~1.3% of its thread) | **0.62** |
| DrawDone / render sync wait | `svcWaitProcessWideKeyAtomic` 1.98% | **0.65** |
| HUD / layout | `LayoutPane::updateMatrix_orig` 1.13% + aspect hook 0.45% | **0.52** |

Important code findings:

- `runtime/src/runtime.h:217` drains deferred flushes before every HLE call.
  `drawVrkumo` calls `flushBuffer` / `DCFlushRangeNoSync` **600 times/frame**
  (`d/d_kankyo_rain_drawVrkumo.cpp:403-419`), so each next HLE drains the
  previous single pending range; `switch_cache.cpp:116-128` also swaps and
  destroys its vector on every drain. This explains the flush profile, but
  every prior attempt to batch/offload this family was absorbed or slower;
  treat it as an optimization **experiment**, not a guaranteed win.
- `memmove` is almost entirely the required snapshot copy in
  `call_display_list`; D2/D3 are unsound and not proposed again.
- `GroundCrossGrpRp` has many callers (`AcchRead::CrrPos`, `dKyr_wind_move`,
  `cBgS::GroundCross`, camera probes); the per-group native hook was slower.

## 4. Optimization plan (ordered by evidence and risk, not wishful ms)

### Phase 1 - native lighting hook micro-optimization (untested, docs-recommended)

**P1.1 `runtime/src/hooks_lighting.cpp`** (`hook_02562F5C` 0.91% +
`hook_02555E5C` 0.97% = 0.62 ms self; docs explicitly list this as the next
concrete implementation):

- `set_light_tev_color_type`: hoist loop-invariant reads (`model->mpModelData`
  at `+0xAC`, `tev->mLightMode` at `+0xBB`, view/fog pointer
  `play + GI(0x5FA4)`, fog range/color/type, ambient env values) only where the
  recompiled original has no intervening call that can change them; cache
  `mat + 0x18/0x10/0x20` block pointers after checking the virtual setters;
  reuse the first `getFogInfo` result for the second call if its contract
  permits; avoid repeated `ld32(model+0xAC)`/`ld8(tev+0xBB)` per material.
- `kankyo_color_ratio_set`: keep PPC-exact `round25`/`to_single`/`ppc_fctiwz`
  math; inline the three ratio steps and remove redundant `to_single`.
- Verify bit-exact against `_orig` on captured inputs and lockstep.
- Expected: **0.2-0.35 ms** main. This is evidence-backed but unmeasured;
  validate with interleaved A/B.

**P1.2 Aspect residual fast path (optional, small)** — `runtime/src/aspect.cpp`:
avoid mutex+`unordered_map` erase in `set_offset(0,0)` when the offsets map is
already empty and skip repeated factors/rule/name work for plain 16:9 panes,
keeping fade/glyph/marker behavior. Expected **0.05-0.15 ms** at best; prior
aspect fast path was kept as low-risk but combined A/B was inside noise. Do it
only after P1.1 and keep it small.

**Gate 1:** keep P1.1 only if main median/p95 improves and `drainWorkerQueues`
/ `renderSync` waits do not grow. Re-run `scene_bench2.py`.

### Phase 2 - submission / emit / worker-drain hot paths (open candidates)

Docs list these as remaining shared hot-path targets; the radix sort piece
already landed (+0.7%):

**P2.1 `gx2::emit` (main 0.63 ms + worker2 ~1.05 ms)** — optimize the top
emit callers found in `new_save_callers.txt`: `bindTextureSampler` 0.24%,
`RenderUniformBindEntries::bindMatrix` 0.20%, `set_texture` 0.16%,
`GX2SetBlendControl` 0.12%, `GX2SetFetchShader` 0.08%. Look at command staging
payload count/layout and repeated state writes; reduce both main `emit` and
worker2 job time. Target **0.2-0.4 ms** main plus shorter drain wait.

**P2.2 `ShapePacket::submitShape` / worker2 + `drainWorkerQueues`** — worker2
spends 3.38% on `submitShape` and 3.12% on `emit`; main spends 0.40 ms self on
`submitShape` and 0.62 ms waiting in `drainWorkerQueues`. Do an instrumentation
pass on the worker job (calls/bytes/draws) and optimize the per-shape binding
path or reduce worker2 contention; target shortening `drainWorkerQueues`.
Expected **0.2-0.4 ms** main, but only keep if the wait itself drops (past
worker-scheduling changes were absorbed/neutral).

**P2.3 Range sort / dedupe leftovers** — radix sort already handles large
vectors; inspect small-vector `std::sort` and `dedupe` in
`submitted_uniforms.h` only if profile shows them again (`range_less` gone,
`radix_sort_by_addr` ~1.3% worker2). Low expected gain.

**Gate 2:** measure `gx2::emit`, `ShapePacket::submitShape`, worker2 active
time, and `drainWorkerQueues` after each build. If main savings appear as
worker drain, stop that line.

### Phase 3 - collision cluster (census first; highest upside after above)

Do **not** retry a per-group native `GroundCrossGrpRp` hook.

1. Add opt-in census counters around the descent (`c_bg_w.cpp:884`,
   `d_bg_w.cpp:304`, `d_cc_mass_s.cpp:263`): calls/frame, groups visited,
   depths, query positions/mesh/room/callback IDs, repeat rate within and
   across frames.
2. If identical static queries repeat substantially, add an exact-input result
   cache keyed by mesh/room/flags/query bits, invalidated on room/stage/frame
   changes; cache only bit-identical inputs, verify lockstep.
3. If repeats are low, target `dCcMassS_MngNative::Chk` +
   `CalcDivideInfoOverArea` (~0.43 ms together) with a native fast path or
   precomputed area grid; or a higher-level `WallCorrect*` entry that avoids
   the per-group hook ABI cost.
4. BVH/group-bounds cache for static meshes only if census proves traversal is
   the cost and simpler cache fails.

Expected if census supports: **0.4-1.0 ms** main; do not implement blind.

### Phase 4 - experimental flush/cloud work (only if gap remains; strict stop rules)

These are **not** primary because same-thread flush work repeatedly failed:

- **P4.1 Isolated `flush_deferred` single-entry fast path** (`switch_cache.cpp`):
  retain vector capacity and handle one pending range without sort/allocation.
  This removes overhead without batching or changing drain points. Expected at
  most **0.15-0.3 ms**; if A/B is neutral, drop it. Do not mix with merge-distance
  changes.
- **P4.2 Core-0 clean helper with per-range tickets**: untested candidate from
  `core1-wait-plan.md` P3. Needs wait only before GPU/DSP reads actual pending
  ranges, preserve ordering at `ppc_preempt`/publish, inline fallback on timeout.
  Instrument ranges/calls first. Expected gross **0.5-1.0 ms**, but prior flush
  family was absorbed by `drainWorkerQueues`/`render_sync`; stop immediately if
  those waits grow by the saved amount.
- **P4.3 Cloud/wave slot flush reduction**: `drawVrkumo` flushes 600 slots
  unconditionally; measure written vs used slots/contiguity first. Only if
  unused-slot majority is proven, hook/wrap `flushBuffer` (`027B5E94`) or the
  existing `cloud_proto.cpp` hook to skip or coalesce safely. High verification
  cost (geometry visibility); expected **0.4-0.8 ms** if viable.

### Phase 5 - flat J3D/model/animation and snapshot copy (last)

- **J3D/animation cluster (~3 ms combined)**: `WorldSkeleton_l` update,
  `ModelBinding_build`, `ModelPipeline_l::updateLighting`, animation curves.
  Native fast paths only after Phase 1-4; lockstep required.
- **`call_display_list` snapshot copy 0.69 ms**: D2/D3 are rejected; only
  instrument copied ranges and pursue a proven range-stability invariant if
  possible. Do not propose an unsafe memo.
- Render-thread work remains out of scope until main is below 33 ms.

## 5. Validation and success criteria

- Non-PGO EU builds only; stock clocks; settings untouched; never edit `decomp/`.
- Primary gate: `bench rec 900` at the save spot, at least two boots /
  interleaved ABBA for build comparisons. Target main median **<= 31.5 ms**,
  frame p95 **<= 33.33 ms**, and all 10 settled `scene_bench2.py` samples
  **30.0 fps**.
- Per phase check the target counters (`hook_*` self for P1; `gx2::emit`,
  `ShapePacket`, worker2 and `drainWorkerQueues` for P2; collision census for
  P3; `svcStore`/`flush_deferred` for P4) plus `svcWaitProcessWideKeyAtomic`.
- Runtime changes: Eden gameplay smoke test and console lockstep/known hash
  where deterministic; visual changes need screenshot/lockstep checks.
- Revert anything that moves saved time into waits.

## 6. Review and Phase 1 result

Independent review (fresh context, against the profiles/source and prior test
notes) confirmed the baseline numbers and the rejected-ledger facts, and
required: separate the `scene_bench2` and profile baseline runs; treat the
lighting micro-opt first estimate as modest (the hook self time is only
~0.6 ms; much of the vcall cost is in callees); keep the absorption gate on
every phase; add `uploadMatrixValues`'s direct `DCFlushRange` flush and
`JPADrawExecStripeCross::exec` as explicit candidates; lower the cloud/wave
and core-0 helper expectations; and correct the `publish_staged` ordering
description (there is no flush in `publish_staged` today; a helper needs a
new range-to-consumer ticket handshake, verified across cores). Those points
are accepted as constraints for the later phases.

**Phase 1 colour regression fixed and re-applied (2026-12-19):** the lighting
hook refactor accidentally dropped one dereference in the material count:
`ld16(ld32(ld32(model + 0xAC)) + 0x24)` became `ld16(md + 0x24)` (missing
`ld32(md)`). That made the per-material lighting loop use the wrong count and
corrupted the lighting state, making everything darker. The fix restores
`ld16(ld32(md) + 0x24)`; all Phase 1 hoists and the aspect offset fast path are
kept, rebuilt and deployed. The different draw count seen in the later run was
from manual controller input, not this bug. `AGENTS.md` now prohibits
screenshots outright. Phase 1 perf should be re-measured with the console
untouched before relying on the earlier ~1 ms figure.

Orbit smoothness findings, the profiler flush parameter and `scene_bench3.py` are
in [grandma-orbit-smoothness.md](grandma-orbit-smoothness.md).
