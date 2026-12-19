# Xboss0 (Dragon Roost Cavern boss): profile and optimization plan

Date: 2026-12-19. Build: non-PGO EU, current tree (`7f9955dc`, includes the
Phase 1 lighting hooks, aspect fast path, deferred-flush fast path, radix-sort
and snapshot-dedupe changes). Console: handheld, stock clocks confirmed in the
log (`[dk] clocks: CPU 1020 MHz, GPU 384 MHz, memory 1331 MHz`), Default
shadows, filtering 0, picture/FXAA/radial-blur settings untouched.

## 1. Re-run of `scene_bench2.py` and choice of the next spot

`tools/switch/scene_bench2.py` (full reload + entry recipe, 15 s settle, 50 s
samples per spot) now reports:

| spot | warp | settled median fps | settled reports | draws | render busy ms/s | GPU active |
|---|---:|---:|---|---:|---:|---:|
| Outside grandma house (save) | save | 30.00 | 30.0 x9, 29.6 | 7220 | 716 (CPU 702) | 69% (22.9 ms) |
| WarpD | 111 | 30.00 | 30.0 x10 | 1901 | 432 (CPU 421) | 60% (19.9 ms) |
| **Xboss0** | **112** | **30.00** | **30.0, 30.0, 29.8, 30.0, 30.0, 29.8, 30.1, 30.0, 30.0, 28.5** | **4472** | **654 (CPU 636)** | **78% (26.1 ms)** |
| Dragon Roost Island | 3 | 30.00 | 30.0 x9 | 2425 | 603 (CPU 591) | 60% (19.8 ms) |

Raw log: `build/wl/rebench_scene2.log`.

WarpD was the next-lowest spot in the 2026-12-18 profile (28.60 fps), but on
the current build it now holds 30.00 in all ten settled reports with only 432
ms/s render busy and 60% GPU active. Xboss0 is the only spot that still shows
dips (29.8 and 28.5), has the highest GPU duty (78%), the highest render busy
time (654 ms/s) and the most draws outside the save view. It is therefore the
next spot to profile and plan for. WarpD's old-profile findings (especially
`daFm_c::areaCheck` / line checks) are kept in section 7 as shared carry-over.

## 2. Fresh Xboss0 measurement (current build)

Instrumentation run: reload -> entry recipe -> warp 112 -> wait control ->
settle -> 30 s end-flushed profile (`raw profile 30 30`) -> `bench rec 900`.
Files: `build/wl/current_xboss0_rec900.txt`,
`build/prof/current_xboss0.samples`, `build/session_xboss0.log`,
`build/wl/xboss0_profile.log`.

### 2.1 `bench rec 900` (30 s, stationary at Xboss0, boss fight active)

| metric | median | mean | p95 | p99 | max |
|---|---:|---:|---:|---:|---:|
| frame interval `dt` ms | 33.35 | 33.33 | 34.80 | 35.36 | 36.32 |
| main thread CPU ms/frame | **29.42** | 29.75 | **31.75** | 33.33 | 34.27 |
| render thread busy ms/frame | 22.11 | 22.36 | 23.91 | - | 27.61 |
| GPU active ms/frame (sampled) | **26.12** | 26.13 | 27.27 | - | 27.47 |

900 frames = 30.00 fps; 4420 draws median (4411-4763); all 900 frames had
control; `behind` at present is 0% for all 900 frames; 83 frames were over
34.5 ms. The main thread is the closest wall (median 29.4 ms, p95 31.8 ms,
max 34.3 ms) and the GPU is close behind at 26.1 ms (78% of the frame). There
was no sustained streaming or shader work in the steady state.

### 2.2 Thread sampler (30 s, 196,763 samples, 0 failed)

Sampler: `[profile] logs/prof_608067.samples: 196763 samples, 0 failed, paused
8.5 us a sample (worst 189 us)`. All 74 `[hitch]` lines in the session belong
to the initial slow loading frames (last is frame 1966, before arrival at
Xboss0); none occurred during the 30 s profile.

The game thread is 66.8% game code / 33.2% runtime, with 4.21% `svcSleepThread`
+ 2.00% `svcWaitProcessWideKeyAtomic` (frame/vsync wait) and 3.66% in
`sead::worker_runtime::drainWorkerQueues` (worker drain wait). Notable self
time (all percentages are shares of the game thread's samples; ~1% is ~0.33 ms
of wall time per frame):

| function | self % | comment |
|---|---:|---|
| `svcStoreProcessDataCache` | **4.93** | cache write-back; largest single runtime cost |
| `memmove` | **4.76** | 4.43% `call_display_list` display-list snapshot copy |
| `svcSleepThread` | 4.21 | idle/frame wait |
| `drainWorkerQueues` | 3.66 | worker drain |
| `gx2::emit` | 2.92 | GX2 staging |
| `agl::VertexInputSet::bind` | 2.49 | per-draw vertex input bind |
| `JPADrawExecBillBoard::exec` | **2.44** | JPA per-particle billboard draw |
| `JPABaseParticle::drawGpu` | **2.31** | JPA per-particle GPU draw issue |
| `svcWaitProcessWideKeyAtomic` | 2.00 | frame wait |
| `JPADraw_l::drawHDParticle` | 1.65 | JPA particle draw loop |
| `bindTextureSampler` | 1.62 | per-material texture sampler bind |
| `JPABaseEmitter::calcParticle` | 1.51 | JPA per-particle simulation |
| `MagmaBall::draw` | 1.41 | boss lava-ball material/draw |
| `switchcache::flush_deferred` | 1.26 | deferred cache clean |
| `RenderMaterialUniforms::uploadMaterialValues` | 1.22 | material uniform upload |
| `RenderTextureBindings::bindOwned` | 1.17 | J3D texture slots |
| `ModelBinding_build` | 1.13 | per-model frame environment bind |
| `LayoutPane::updateMatrix_orig` | 1.11 | HUD pane matrix |
| `JPABaseParticle::setPrmColor` | 1.04 | JPA color bind per particle |
| `RenderFrameUniforms::uploadFrameValues` | 1.02 | frame uniform upload |
| `JPABaseParticle::calcVelocity` | 0.92 | JPA physics |
| `GX2SetFetchShader` | 0.89 | runtime HLE |
| `JPADraw_l::drawAlternateParticle` | 0.86 | alternate JPA draw loop |
| `ModelPacket_update` | 0.83 | J3D packet update |
| `JPADrawExecCallBack_draw_adjusted` | 0.81 | JPA callback visitor |
| `finishGpuBuffers` | 0.74 | JPA pool buffer flush/swap |
| `GX2SetPixelSampler` | 0.58 | runtime HLE |
| `JPADrawCalcScaleX::calc` | 0.58 | JPA draw calc |
| `JPADrawCalcAlpha::calc` | 0.57 | JPA draw calc |
| `JPADrawCalcColorAnmFrameMerge::calc` | 0.47 | JPA draw calc |
| `JPADraw::calcParticle` | 0.47 | JPA draw calc |
| `hook_02562F5C` / `hook_02555E5C` | 0.48 / 0.40 | native lighting hooks |

Render thread (22.1 ms busy): 28.56% `svcWaitProcessWideKeyAtomic` (idle/wait),
9.40% `draw_impl`, 9.36% `pack_uniforms_cached`, 7.52% + 2.74% `apply_regs_now`,
3.45% `memmove`, 3.31% `bind_vertex_streams`, 3.24% `execute`, 2.51%
`submitted_uniform_block_held`, 2.05% `prepare_stage`, 1.97% `svcSendSyncRequest`,
1.89% `alu_continue`, 1.87% `program_hash_entry`, 1.50% `program_hash_at`.

Worker2 is 82.4% parked; its active time is 2.79% `gx2::emit`, 1.71%
`ShapePacket::submitShape`, 1.12% `MagmaBall::draw` (plus Magma work).
`update_ubo` is 77.7% parked; active work is 5.97% `svcStoreProcessDataCache`,
3.90% `uploadDirtyMaterialValues`, 2.58% `uploadMaterialValues`, 2.11%
`uploadFrameValues`, 1.41% `FrameWorkerSet::executePending`, 1.14%
`uploadPrevious`. Both helper threads have ample headroom, but main's uniform
uploads and flush calls are on the critical thread.

### 2.3 Call-path breakdown (mutually exclusive, by guest stack chain)

Each sample is assigned once by its guest call chain; buckets therefore include
shared runtime work (emit, flush, binds) reached from that call path. Ratios are
of the game thread's 33.3 ms wall sample; active main CPU is 29.4 ms.

| bucket | share | approx wall ms/frame | what it contains |
|---|---:|---:|---|
| **JPA particles** | **31.48%** | **10.5** | visitor draws, `drawGpu`, particle calc, JPA vertex flushes, JPA emit/bind |
| **Magma boss** | **15.34%** | **5.1** | MagmaBall/MagmaFloor draw, material/frame uploads, flush, bind |
| idle / worker wait | 9.87% | 3.3 | frame sleep, vsync/key wait, `drainWorkerQueues` |
| other J3D draw/binding | 5.18% | 1.7 | generic J3D draw/ShapePacket/bind work |
| display-list snapshot copy | 4.57% | 1.5 | `call_display_list`/`submitDisplayLists` `memmove` |
| HUD / layout | 4.03% | 1.3 | `LayoutPane::updateMatrix`, menu/HUD parts |
| collision / physics | 3.63% | 1.2 | `GroundCross*`, `WallCorrect*`, `MinMaxBoxLine`, mass checks |
| other GX2/runtime | 1.28% | 0.4 | submitted-uniform sort/dedupe, misc HLS |
| other game/runtime | 24.19% | 8.1 | lighting, models, animation, audio, misc game logic |

The JPA bucket includes 2.98% of the game thread's `svcStoreProcessDataCache`
(`finishGpuBuffers`/`drawAlternateParticle` vertex uploads), 0.95% `gx2::emit`,
0.70% `GX2SetFetchShader`, 0.84% `bindTextureSampler` and 0.44%
`flush_deferred`, so it is larger than the named JPA self-time list (15.7%).
The Magma bucket includes 1.44% `gx2::emit`, 1.22% `uploadMaterialValues`,
1.01% `uploadFrameValues`, 0.71% `ModelBinding_build`, 0.66%
`prepareRendering`, 0.65% `bindTextureSampler`, 0.57% `svcStore` and 0.53%
`flush_deferred`.

### 2.4 Memory flush attribution

`svcStoreProcessDataCache` (4.93%) + `flush_deferred` (1.26%) + inline `sync`
(0.31%) = 6.50% of game-thread samples (~2.17 ms/frame of wall). Attribution by
the HLE call draining the previous deferred range / direct clean:

- ~2.98% JPA (`finishGpuBuffers` 1.50 + `drawAlternateParticle` 1.34 + other)
- ~1.32% generic J3D draw head (`J3DDrawBuffer::drawHead` drain)
- ~1.0% Magma (`MagmaBall::draw` deferred flush 0.39, `PipelineFrameQueue`
  from `MagmaBall::prepareRendering`/boss update 0.57, other)
- ~0.30% frame/material uniform uploads
- remainder: small drains at other HLE entries (`OSGetCoreId`,
  `DCFlushRangeNoSync`, etc.)

As documented in `docs/grandma-30fps-plan.md` and
`docs/recomp-optimization-opportunities.md`, broad same-thread flush batching
and offload attempts were absorbed by worker/render waits and reverted. The
specific JPA vertex-buffer flush is the largest remaining contributor and is
worth a targeted, gated experiment (Phase 1.4), not another general batching
rewrite.

### 2.5 GPU passes (`[dk] GPU passes`, steady Xboss0)

`GPU active` 26.0-26.2 ms/frame (78-79% of frame), 24-25 ms active pass time,
GPU idle at frame start 2.0-4.3 ms; `GPU sync` 23 Fragments / 28 Full barriers
per frame; zcull dropped 8-9 binds, kept 15-17; color target compression on,
depth compression off, tiled cache off; 0 draw-run pieces replayed in Xboss0.

| pass | ms/frame | draws |
|---|---:|---:|
| main scene 1280x720 RGB10A2 + D32F (`draw 1280x720 color 25 depth 2062`) | 6.6-7.5 | 2466-3451 |
| **640x360 RGBA8 4-draw post target (`draw 640x360 color 26`)** | **4.1** | 4 |
| **FXAA** (`present` shader FXAA mode, 1280x720) | **2.8-3.0** | 0 |
| **radial blur** (music/boss frame blur mod, 2 passes) | **2.3-2.4** | 0 |
| shadow 1024x1024 D16 (Default shadows) | 1.4-2.4 | 203-205 |
| present | 1.4 | 0 |
| draw 1280x720 color 25 (HUD/other) | 0.8-1.0 | 94-100 |
| draw 320x180 color 2070 | 0.7-0.8 | 1 |
| draw 640x360 color 25 | 0.6-0.7 | 2 |
| shadow clear 1024x1024 | 0.4-0.5 | 0 |
| draw 640x360 color 2054 depth 2062 | 0.3-0.4 | 1 |
| clear 1280x720 depth | 0.3-0.4 | 0 |
| 1920x1080 color 25 (sample-dependent) | 0.9-1.2 | 5 |

Notes: `behind` in `scene_bench2` is 100% because that status is read at the
first command of the frame (the one-frame-deep queue marker); `bench rec` reads
0% behind at present and shows 2-4 ms of real GPU idle at frame start. The GPU
is not yet the sole wall, but at 78% it is the second limit and will become the
first if only main CPU is reduced. The 4.1 ms 640x360 RGBA8 four-draw pass and
the 2.9 ms FXAA are shared with every spot; the 2.3 ms radial blur is specific
to Xboss0's boss-attack frames (tree cuts/Swift Sail elsewhere).

### 2.6 What is not the cause

- No streaming in the steady state: 0 texture uploads/frame, 0 shader
  translations/compiles, surfaces/image heap stable (326-327 surfaces,
  134-135 MiB, 70 MiB render targets), 0 evicted-texture restores.
- No GPU backpressure at present (`behind 0%`, 2-4 ms GPU idle at frame start).
- No control loss (`control 1` for all 900 recorded frames).
- Not the fatal "boss fight random" issue alone: the 30 s recording is 30.00
  fps; the dips in `scene_bench2` are phase-dependent main/GPU peaks (main p95
  31.8 ms, max 34.3 ms; GPU p95 27.3 ms).

### 2.7 Profile-tooling caveat (guest stack addresses on EU builds)

`main_profile.py`'s self time is correct (host pc -> ELF `STT_FUNC` symbols).
Its **guest stack** return addresses are *this build's* addresses (e.g.
`f_02821D28` contains `PPC_ENTER(0x028225E8)` = EU address), while the
`f_XXXXXXXX` symbols are canonical USA ids and the decomp comments are
canonical ids. Feeding a raw EU guest address to `guest_sym()` can therefore
label intermediate frames with a nearby wrong symbol (and produce nonsense
chains like `EnvironmentManager::destroy <- FormatState::parseFlags`). The
tables `g_guest_code_steps` in `build/gen/table.c` invert the
canonical->build shift; the chains in this document were translated with that
table. Host self time is unaffected. A small follow-up in
`tools/switch/main_profile.py` should translate guest frames (or accept a
`--guest-steps`/build table) before future caller analysis is trusted.

## 3. Rejected / already-tested baseline for this spot

Do not re-propose these without new evidence (sources:
`docs/grandma-30fps-plan.md`, `docs/recomp-optimization-opportunities.md`,
`docs/submission-pipeline-design.md`, `docs/deko-draw-runs-plan.md`):

| idea | result |
|---|---|
| Same-thread flush batching / generalized `NoSync` deferral / 4 KiB merge | `svcStore` fell but `drainWorkerQueues` grew; neutral/negative; reverted |
| TLS pending-flag optimization (`tlsfix`) | -0.2 fps; reverted |
| Worker scheduling (`workerboost`, `tick_us`, `core2host`, wakes) | neutral; kept defaults unchanged |
| `GroundCrossGrpRp` per-group native hook | slower than original; reverted |
| Display-list snapshot copy deferral/memo (D2/D3) | unsound (uniform blocks rewritten within a frame); required copy |
| CR locals, LTO, CR compare/branch fusion (already in tree), PGO | CR locals neutral; LTO ~neutral/40 min; PGO off by owner rule; fusion kept |
| Clocks, GPU profile, resolution, shadow distance/scale, AO/FXAA/bloom settings | forbidden as a fix; picture/settings unchanged |
| Render-thread micro-optimizations while main is the wall | out of scope until main < ~28 ms; render currently has ~11 ms slack |
| `DCFlushRangeNoSync` / JPA flush broad batching | absorption risk; only targeted JPA flush experiment with strict stop rule |

## 4. Plan

Order is by measured payoff on the critical main thread, then GPU headroom,
then shared/incidental work. Every phase has its own A/B and a stop gate.

### Phase 1 - JPA particle path (largest main-thread cluster, shared with WarpD/grass)

Evidence: JPA is 31.5% of game-thread samples (~10.5 ms/frame wall), direct JPA
self functions 15.7%, and 2.98% `svcStore` from JPA vertex uploads. The draw
path is per-particle guest code called through virtual visitors, so the port's
hook mechanism (native hook_XXXXXXXX with f_XXXXXXXX_orig fallback,
`WWHD_HOOK_CHECK=1` differential check) fits the same pattern as the audio and
lighting hooks.

**P1.1 - Native draw-visitor hooks (first, highest ROI)**
- Add `02832B34 JPADrawExecBillBoard::exec` to `tools/recomp/hooks_perf.txt`
  and implement `hook_02832B34` in a new runtime source (e.g.
  `runtime/src/hooks_jpa.cpp`).
- Behavior preserved exactly (see `JPADrawVisitor.cpp` lines 477-506):
  - direct corner stores instead of `JPAConstructArray`/`JPAVec2Construct`;
  - inline `JPAMultVec` math using the same PPC single-precision helpers
    (`gabi::fmuls_ppc`/`fadds_ppc`/`fsubs_ppc`) and operand order;
  - cache/inline the `JPAInverse(clip->mDrawMtxPtr)` result per clip/pass
    (the draw matrix is constant for all particles of one pass; key the cache
    on the clip pointer plus the matrix's words or invalidate on matrix
    writes; fall back to recompute if changed). Preserve exact bits;
  - fold/retain `clearVertexCache` and vertex writes only if bit-identical to
    the original destination bytes; verify padding bytes with
    `WWHD_HOOK_CHECK=1`.
- Then do the same for `02832D6C JPADrawExecRotBillBoard::exec` (2.00% self in
  the old WarpD profile) and the other hot shape visitors
  (`02833DE4 JPADrawExecDirectionalCross::exec`, etc.) only after measuring
  the first.
- Expected: **0.6-1.2 ms main** for the billboard family (first target 0.3-0.6
  ms from 2.44% self plus its helper calls).

**P1.1 result (2026-12-19, first hook only: `JPADrawExecBillBoard::exec`):**
- `hook_02832B34` implemented in `runtime/src/hooks_jpa.cpp` (listed in
  `tools/recomp/hooks_perf.txt`): skips the side-effect-free
  `JPAConstructArray`/`JPAVec2Construct`, inlines the `JPAMultVec` and
  `JPAInverse` step order with PPC single rounding, caches the inverse on the
  12 matrix words (`thread_local`; falls back to `f_02832B34_orig` when the
  determinant is degenerate), keeps the exact clear/corner/vertex stores and
  calls the generated `finishGpuBuffers` (`f_02825158`) unchanged.
- `WWHD_HOOK_CHECK=1` (via `settings.ini [dev]` on console): **0 mismatches**
  over >740,000 Billboard calls, comparing position multvec, inverse and each
  vertex output against the generated `f_028E8F64`/`f_028E91EC` helpers.
- Console lockstep `ab` `pre_billboard.nro` vs new NRO, `outset_grass` 120
  frames (skip 30): **IDENTICAL** (also covers the corner/side-effect path).
- Apples-to-apples Xboss0 (same reload -> warp 112 -> 15 s settle -> 30 s
  `raw profile 30 30` -> `bench rec 900`; `build/wl/billboard_xboss0_rec900_2.txt`):
  main median **29.42 -> 29.14 ms**, mean 29.75 -> 29.38 ms, p95
  **31.75 -> 31.38 ms**, p99 33.33 -> 32.39 ms; frame p95 34.80 -> 34.91 ms
  (mean both 33.33 ms, 30.00 fps); GPU median 26.12 -> 25.97 ms.
  Profile: `f_02832B34` 2.44% + `f_028EFE58` 0.54% became `hook_02832B34`
  1.54% self (net ~1.1% game thread); `drainWorkerQueues` 3.66% -> 3.21%,
  `svcStoreProcessDataCache` 4.93% -> 4.95%, no new wait growth
  (`build/prof/billboard_xboss0_2_game.txt`).
- Full `scene_bench2.py` all four spots still 30.00 fps; Xboss0 settled samples
  `29.5, 30.0, ..., 28.3` still show the phase dips (draws 4470, render busy
  645 ms/s vs 654 baseline), so the gate passes on main median/p95 and no wait
  growth, but the target main p95 <= 30 ms is not reached.

**Revision after the burst data (2026-12-19, corrected assumptions):**
The calm-phase profile/rec above was not representative of the Xboss0 dips.
Repeated 60 s Xboss0 `bench rec` (`build/wl/heavy_scan1800.txt`) and calm vs
burst 6 s profiles show periodic ~3-5 s bursts:
- draws ramp smoothly from **4420 to ~5240**; main median **29.4 -> 35.8 ms**
  (max 41 ms); GPU sampled peaks **32-34 ms**; burst FPS **27.3-27.8**.
  In the first raw run that happened to include a burst, main p95 was 36.07 ms
  and p99 38.81 ms (`build/wl/billboard_xboss0_rec900.txt`).
- In calm frames `svcSleepThread` is ~7% of the 6 s game-thread samples
  (about 2.3 ms/frame of idle wait): the 29.4 ms main is below the 33.3 ms
  present cadence, and frame interval is uncorrelated/slightly negatively
  correlated with main (`corr(dt, main) -0.34`). Main savings smaller than
  that idle slack become sleep, not frame time - this absorbed part of P1.1
  and explains why a 0.3-0.4 ms main win did not move `scene_bench2` dips.
- Calm -> burst 6 s profile deltas (`calm_xboss0_6s` vs `heavy_xboss0_6s`,
  windows partly overlapping the burst): JPA direct self **+4.16 pp**
  (`drawGpu` 1.96 -> 2.90%, `hook_02832B34` 1.39 -> 1.90%, `setPrmColor`
  0.98 -> 1.46%, `drawHDParticle`/`drawAlternateParticle` 1.92 -> 2.40%,
  calc/visitors +~1 pp); bind/set-state **+1.52 pp** (`bindTextureSampler`
  1.30 -> 1.89%, `VertexInputSet::bind` 2.20 -> 2.60%); cache flush
  **+0.84 pp** (`svcStore` 4.64 -> 5.32%); `drainWorkerQueues` wait
  **+1.18 pp**; `svcSleepThread` drops ~5.9 pp (idle absorbed by the burst).
- Burst GPU passes (`heavy_profile_session.log`): main scene draw pass
  `1280x720 color25 depth2062` grows **5.7-6.7 -> 7.4-8.5 ms** with
  2500-3000 -> 3200-3700 draws; `640x360 color26` **3.4 -> 4.1 ms**;
  **radial blur appears at 2.3 ms**; a 1920x1080 color25 pass appears
  ~1.6 ms; sampled GPU active average 28.5-28.8 ms with real peaks >33 ms.
- The heavy burst is therefore a **JPA particle burst** (about +800 draws),
  each extra draw costing roughly **~7 us main CPU + ~2.5 us GPU** spread
  over JPA draw visitors/wrappers, texture/vertex state binds, vertex
  flushes and GPU draw/fill passes. The old plan's assumption that the
  steady 30 s profile + median 29.4 ms main was the wall to optimize was
  false: `self %` of calm frames overstates removable headroom, the P1.1
  hook's original self was largely necessary compiled math, and both main
  **and** GPU must fit under 33.3 ms during the bursts. Prototype crash/
  loading frames also show up in an unfiltered hitch profile, so slow-frame
  measurement must exclude load frames and gate on the burst separately.

**Corrected next approach (in order):**
1. **Gate on the burst, not steady rec900.** Run 60-90 s at Xboss0 and report
   calm vs burst (draws >4600, or windows with +400 draws / fps <29.5),
   plus `scene_bench2` settled dips; compare main **and** GPU p95/max and
   burst FPS; use a profile aligned to the burst (or filtered slow frames).
2. **Target the burst's per-particle submission path end-to-end**, not one
   visitor math routine: native `drawGpu` (2.90% burst self), `setPrmColor`
   (1.46%), `drawHDParticle`/`drawAlternateParticle` (2.40%), `finishGpuBuffers`
   (0.96%) plus `bindTextureSampler`/`VertexInputSet::bind` and the targeted
   JPA vertex-flush coalescing (0.84 pp cache flush). Only keep each if the
   burst main p95/peak drops with no worker/render wait growth.
3. **Evaluate reducing the number of particle draws / allowing batch
   continuations as the structural lever.** The extra ~800 draws cost most
   of the ~6 ms burst main spike; per-function hooks can recover only a
   fraction. `[dk] draw runs` already continues ~3318/4470 draws/frame via
   `alu_continue`, but 707/frame break on `SQ_PGM_START_VS` (0xA216), 69 on
   `SX_ALPHA_TEST_CONTROL` (0xA104), 59 on 0xF006; inspect whether the burst's
   JPA draws are among the 1128 declined draws and whether they can be
   batched/continued while remaining pixel-identical (lockstep). Batching
   identical-order/additive particle quads per emitter is the high-ceiling
   option; preserve exact blend order for alpha particles.
4. **Fix the burst GPU co-limit too:** radial blur (2.3 ms burst-only),
   main scene draw pass growth (+~1.5-2 ms from +800 draws) and the
   640x360/1920x1080 passes need A/B under burst conditions; test existing
   renderer switches (tiled cache/depth compression/barrier options) only
   with burst FPS + GPU p95 + lockstep, never by changing player picture
   settings. Target GPU burst p95 <33.3 ms with margin.
5. Do **not** blindly continue the old P1.2/P1.3 visitor list in calm-phase
   order; treat it as a source pool, and keep P1.1's hook as a small win
   (0.3-0.4 ms calm/main mean; verified exact) rather than evidence that
   visitor hooks solve Xboss0.

**Result of the generic bind-wrapper slice (2026-12-19, `runtime/src/hooks_bind.cpp`):**
Implemented native `027BFE5C` (`VertexInputSet::bind`), `027BE53C` (`bindTextureSampler`)
and `027FE5B8` (`RenderTextureBindings::bindOwned`), listed in `hooks_perf.txt`
and built/deployed non-PGO EU. Console lockstep `pre_billboard.nro` vs this NRO
on `outset_grass` 120 frames: **IDENTICAL**. Profile (`bind_xboss0_game.txt`):
their combined self time went **4.63% -> 4.35%** (`1.99 -> 2.09` for VertexInput,
`1.72 -> 1.27` bindTextureSampler, `0.92 -> 0.99` bindOwned — net ~0.1 ms/frame
steady). 60 s Xboss0 burst windows: **34.13 -> 34.03 ms main median, p95 38.71 ->
38.94 ms** in the largest burst (unchanged within noise); full `scene_bench2.py`
all four spots still 30.00 fps, Xboss0 settled dips remain (`29.0, 29.3`).
Conclusion: rewriting already-`-O3` hot wrappers only recovers the small register/
frame overhead; the real cost is the memory/state work and the +~800 particle draws.
Next lever must reduce repeated per-particle state/command work or the draw count
itself (display-list register-write dedup/state cache, or JPA particle batching),
not more single-function wrapper rewrites.

**Result of display-list register-write dedup (2026-12-19, tried and reverted):**
In the display-list recorder (`gx2_core.cpp`), added a per-recording register shadow
(`RecReg` with an epoch stamp, reset on `GX2BeginDisplayListEx` and invalidated by
non-`OP_SET_REGS`/`OP_DRAW` commands; `OP_DRAW` invalidates `VGT_PRIMITIVE_TYPE`).
A repeated identical `OP_SET_REGS` write inside one recorded list was dropped.
Built non-PGO EU and deployed; 60 s Xboss0 `bench rec 1800` with `[gx2]` stats:
- It cut executed commands from ~30,000 to ~22,000/frame and recorded display-list
  calls from ~43,000 to ~24,000/frame + ~18,500 deduped/frame (merges fall
  16,200 -> 5,400). Calm-frame render-thread CPU improved **23.26 -> 22.82 ms
  (-0.44 ms)**, showing the dropped render execution is real.
- Main-thread CPU regressed **29.25 -> 29.47 ms p50 (+0.22 ms)** on calm frames
  (`build/wl/bind_ab1-scene.txt` vs `build/wl/dedup_burst-scene.txt`), because the
  per-write shadow checks on the game thread cost more than the saved staging copies
  (many dropped writes were already cheap coalesce merges). Burst windows in the two
  boots differed in draw mix (`n=256` vs `227`), so their p50s are not comparable;
  the calm main regression is the clean signal and fails the main-thread gate.
Conclusion: register-write dedup shifts work from render to main, the wrong direction
while main is the burst limiter; reverted from `gx2_core.cpp`, clean tree rebuilt/deployed.
Next: either make the reduction happen without per-write game-thread matching (JPA
viewer/draw batching ahead of `GX2Draw*`), or target a real main-thread cost
(`drawGpu`/`setPrmColor`/`drawHDParticle` native hooks).

**P1.2 - Native per-particle GPU and state wrappers**
- `02825284 JPABaseParticle::drawGpu` (2.31% self): native hook preserving the
  exact `shader->apply` -> `JPAParticleSetDrawContext` ->
  `JPAParticleShapeDraw` -> `JPAParticleDrawIndexed` order and looping; remove
  redundant guest frame/register traffic only. Leave the compile-time
  `PORT_NATIVE_DRAW` branch untouched (off on Switch).
- `02825430 JPABaseParticle::setPrmColor` (1.04% self) and
  `028255F8 applyEmitterColors` (0.16%): native wrappers with the same
  `skipAnmTone` behavior and color-scale math.
- `02825158 finishGpuBuffers` (0.74% self): native wrapper; keep the exact
  pool swap and `JPAParticleVertexSetData` calls.
- `0282D754 drawHDParticle` / `0282C9D0 drawAlternateParticle` (1.65% + 0.86%
  self): native loops may cache the execution visitor array/counts and
  `baseShape()->getListOrder()` per pass while preserving every hidden check
  and virtual call order; do this only if P1.1 shows the hook ABI/shrinkage
  pays.
- Expected: **0.4-0.8 ms main** combined.

**P1.3 - JPA simulation/draw-calc hooks (after P1.1/P1.2)**
- `0281FBD8 JPABaseEmitter::calcParticle` (1.51%), `02826720 calcVelocity`
  (0.92%), `JPADrawCalcScaleX/Alpha/ColorAnmFrameMerge` (~1.6% combined) and
  `0282DCBC JPADraw::calcParticle` (0.47%) are per-particle loops with exact
  RNG and PPC single/double arithmetic. Native hooks are feasible but
  precision/RNG-order verification is stricter; keep these as the next slice
  after the draw hooks have a proven differential harness.
- Expected: **0.3-0.6 ms main** (if exact).

**P1.4 - Targeted JPA flush reduction (gated, after the above)**
- `finishGpuBuffers`/`drawAlternateParticle` account for ~2.98% `svcStore` +
  ~0.44% `flush_deferred` (~1.1 ms wall). Instrument the exact
  `JPAParticleVertexSetData` ranges per frame (count/bytes/coalescing
  opportunity); if multiple particles write the same/contiguous pool buffer,
  clean once per contiguous dirty range rather than once per particle HLE
  call, with a proof that the range is flushed before the GPU consumes it.
- Do not retry broad flush batching/offload; if the saved main time moves into
  `drainWorkerQueues`/`render_sync` or the GPU, stop and revert.

**Phase 1 gate**
- `WWHD_HOOK_CHECK=1` run for each new hook (original vs hook output bits on
  captured inputs), then Eden gameplay, then console lockstep on a
  deterministic scene (grass hash) and `scene_bench2.py` + `bench rec 900` at
  Xboss0. Require main median and p95 down, no new `drainWorkerQueues` /
  `render_sync` / `svcWait*` growth, and no picture/behavior change.

### Phase 2 - Magma boss + J3D bind/upload path (second main cluster)

Evidence: Magma bucket 15.34% (~5.1 ms wall); named self includes
`MagmaBall::draw` 1.41%, `prepareRendering` 0.66%, `uploadMaterialValues`
1.22%, `uploadFrameValues` 1.02%, `ModelBinding_build` 1.13/0.71%,
`VertexInputSet::bind` 2.49%, `bindTextureSampler` 1.62%,
`RenderTextureBindings::bindOwned` 1.17%, `GX2SetFetchShader` 0.89%,
`ModelPacket_update` 0.83%, `ShapePacket::submitShape` 0.51%.

**P2.1 - PipelineFrameQueue/upload experiment (cheap instrumentation first)**
- Confirm why `uploadMaterialValues` and `uploadFrameValues` run synchronously
  on the main thread from `PipelineFrameQueue::enqueue` during
  `MagmaBall::prepareRendering` / `dMagma_ballBoss_c::update` (guest chain
  shows `enqueue -> upload...`; `update_ubo` is 78% parked). Count inline
  executions vs queued sends per frame; if the message queue is full or the
  enqueue path intentionally falls back, fix capacity/handshake or batch
  per-model uploads (bit-identical final uniform contents).
- Target: remove the main-thread upload + `FrameWorkerSet::append` flush share
  (**0.3-0.8 ms main** expected if the fallback is avoidable); if it merely
  shifts work to `update_ubo` and increases `PipelineFrameQueue::finishFrame`
  wait, stop.

**P2.2 - Native hooks for hot J3D binding wrappers**
- `027BFE5C agl::VertexInputSet::bind` (2.49%): native loop preserving
  `bindGraphicsFetchShader` and per-buffer `bindGraphicsVertexBuffer` call
  order/values; no state-skip caching (the GX2 state may change elsewhere).
- `027BE53C bindTextureSampler` (1.62%) and `027FE5B8
  RenderTextureBindings::bindOwned` (1.17%): native wrappers avoiding guest
  frame/AutoFrame overhead while preserving exact dirty updates and stage
  binding calls.
- `027FDA54 ModelBinding_build` (1.13%) / `027FB678_orig ModelPacket_update`
  (0.83%) / `027F16E8 ShapePacket::submitShape` (0.51%): only if profile
  shows the same self cost after the above; they are called per model/draw.
- Expected: **0.5-1.0 ms main** across the binding family, shared with the
  save spot and WarpD; verify hook spill overhead does not eat the savings
  (the `docs/recomp-optimization-opportunities.md` hook-call-spill note).

**P2.3 - Magma draw path audit (measure before rewrite)**
- Trace `magmaDrawMaterial` / `MagmaFloor::draw` per boss frame: ball count,
  strips per ball, shader state re-binds, uniform block sets and sampler binds
  (it already has a shader/graphics cache). Only change what the trace proves
  redundant; a whole native `MagmaBall::draw` rewrite is high-risk and not a
  first step.

**Phase 2 gate:** same absorption rule; keep only if main drops and uniform
worker/render waits do not grow; verify all four `scene_bench2` spots and
lockstep.

### Phase 3 - GPU headroom (26.1 ms -> target <24 ms; prerequisites done before main <29 ms)

**P3.1 - Identify and optimize the 640x360 RGBA8 four-draw post pass (4.1 ms)**
- It is the largest GPU pass after the main scene and is shared by all spots.
  Use the existing trace machinery (`WWHD_DK_TRACE_FRAMES`/`trace_pass`) or
  pixel-program/surface logs to identify the four draws and their shader
  hashes; only then decide whether to fuse equivalent passes, cache invariant
  resources, or reduce shader instruction count while keeping the picture
  identical. Do not change quality settings or skip the pass.
- Target if removable overhead is found: **0.5-1.5 ms GPU**.

**P3.2 - A/B the untested existing GPU options in separate builds**
- `WWHD_DK_DEPTH_COMPRESSION=1` (currently off; depth main D32F + 3 shadow
  layers; watch depth-readback/feedback paths, shore foam, fog composites).
- `WWHD_DK_TILED_CACHE=1` (+ `WWHD_DK_TILE_SIZE` 128/256; currently off; watch
  block artifacts, passes missing earlier contents, and `[dk] GPU passes`).
- `WWHD_DK_DUAL_ISSUE=1` (needs its own offline DKSH cache; watch the known
  grass speck regression from PR #78).
- `WWHD_DK_SUBMIT_DRAWS` tuning only if trace shows mid-frame submit overhead.
- These are existing code flags, not settings/quality changes; keep only with a
  console A/B (GPU active ms, frame p95, no visual regression / lockstep where
  deterministic). Reference: `docs/gpu-optimizations-spike.md`,
  `docs/deko3d-plan.md` P4.

**P3.3 - FXAA (2.9 ms) and radial blur (2.3 ms, Xboss0 boss attacks)**
- FXAA is a player setting that is on in the current picture; optimize the
  present-shader FXAA path only if it can be proven pixel-identical (or keep
  the existing output; do not disable it). Radial blur is the built-in mod on
  by default; optimize its shader/pass structure without changing the look or
  strength mapping. Lower priority than P3.1/P3.2 unless phase 1/2 lands.

**P3.4 - Barrier/transfer path (already partly optimized)**
- `[dk] GPU sync per frame` reports 23 Fragments / 28 Full barriers, mostly
  transfer barriers (13 before + 15 after transfers). Trace the transfers in
  one steady Xboss0 frame and remove only barriers that provably preserve
  ordering; do not re-enable or retest already-on lazy barrier/zcull/defer
  options. Reference G4 in `docs/gpu-optimizations-spike.md`.

**Phase 3 gate:** GPU active p95 and frame p95 improve on Xboss0 and no spot
regresses; picture check required (lockstep/frame dump or owner visual check;
agents never take screenshots).

### Phase 4 - Deferred / secondary (only if Phase 1-3 leave a gap)

- **Collision** (3.63% in Xboss0; much larger in WarpD): Xboss0 is not the
  right place to start; for WarpD see section 7. If revisited, start with
  census/data before any per-group hook (per-group `GroundCrossGrpRp` remains
  rejected).
- **HUD / layout** (~1.34 ms): `LayoutPane::updateMatrix_orig` still 1.11% plus
  `hook_028766CC` 0.48%; only a small residual fast path (16:9 panes with no
  offsets/fades) after main work; existing aspect fast path was within noise.
- **Display-list snapshot `memmove`** (4.76%): D2/D3 unsound and required;
  no code proposal here.
- **Core-0 flush helper** (`docs/core1-wait-plan.md` P3): only if targeted
  flush work still leaves >0.5 ms and a ticket handshake proof is implemented;
  historical flush offload was absorbed.
- **JPA draw batching / fewer particle draws** (not a Phase 1 item): would
  reduce both main submit cost and GPU draw count, but requires vertex/index
  lifetime and translucent-order proof; evaluate only after native hooks and
  GPU pass work, with lockstep and frame-dump checks.

## 5. Expected stack and success criteria

Current baseline: main median 29.42 ms / p95 31.75 ms / max 34.27 ms; GPU
median 26.12 ms / p95 27.27 ms; frame p95 34.80 ms, 30.00 fps over 900 frames,
but `scene_bench2` settled samples include 28.5.

- Phase 1 expected **-1.0 to -2.0 ms main** (hooks on JPA visitors/wrappers;
  simulation and targeted flush only if exact/positive).
- Phase 2 expected **-0.5 to -1.5 ms main** (upload fallback + binding
  wrappers).
- Phase 3 expected **-0.5 to -2.0 ms GPU** (post-chain identification and
  existing compression/tiled-cache/barrier options; only if valid).

Target for this spot: main median **<= 27.5 ms**, main p95 **<= 30 ms**,
frame p95 **<= 33.33 ms**, GPU active **<= 27 ms**, all `scene_bench2.py`
settled Xboss0 samples 30.0 over repeated runs, and no regression at the
save/WarpD/warp3 spots. Keep each phase only on interleaved console A/B with
the absorption gate; revert anything whose savings show up as longer waits.

## 6. Code and data pointers

- Baseline data: `build/wl/rebench_scene2.log`,
  `build/wl/current_xboss0_rec900.txt`, `build/prof/current_xboss0.samples`,
  `build/prof/current_xboss0_{game,render,worker2,update_ubo}.txt`,
  `build/session_xboss0.log`.
- JPA decomp: `decomp/wwhd_src/JSystem/JParticle/JPADrawVisitor.cpp`
  (billboard/visitor exec), `JPAParticle_gpu.cpp` (`drawGpu`, `setPrmColor`,
  `finishGpuBuffers`), `JPADraw_alternate.cpp` (`drawHDParticle`/
  `drawAlternateParticle`), `JPA_particle.cpp` (`calcParticle`,
  `calcVelocity`), `JPAEmitterManager.cpp`/`JPAEmitter.cpp`.
- Runtime hook examples: `runtime/src/hooks_audio.cpp`,
  `runtime/src/hooks_lighting.cpp`, `tools/recomp/hooks_perf.txt`;
  differential runner `WWHD_HOOK_CHECK=1`.
- Magma/J3D: `decomp/wwhd_src/d/d_magma.cpp` (`magmaDrawMaterial`,
  `MagmaBall::draw`, `prepareRendering`), `agl/VertexInput.cpp`,
  `agl/TextureSamplerLifecycle.cpp`,
  `JSystem/J3DGraph/RenderTextureBindings.cpp`,
  `JSystem/J3DGraph/RenderMaterialUniforms.cpp`,
  `JSystem/J3DGraph/RenderFrameUniforms.cpp`,
  `JSystem/J3DGraph/PipelineFrameQueue.cpp`.
- GPU: `runtime/src/gfx/deko/backend.cpp` (GPU pass marks, radial blur/FXAA
  passes), `surfaces.cpp` (post targets/mip chains), `draw.cpp` (pass marks,
  FXAA/radial switch, AO), `runtime/src/mods/radial_blur.cpp`.
- Prior plans/results: `docs/nonpgo-4-spot-profiles.md`,
  `docs/grandma-30fps-plan.md`, `docs/recomp-optimization-opportunities.md`,
  `docs/gpu-optimizations-spike.md`, `docs/deko3d-plan.md`,
  `docs/submission-pipeline-design.md`.

## 7. Carry-over from WarpD (previously next-lowest; now 30.00 all reports)

The 2026-12-18 WarpD profile (28.60 fps, 1901 draws, main 34.41 ms, render
14.79 ms, GPU 19.9 ms) had two dominant game-side clusters:

- **Floor Master `daFm_c::areaCheck`**: 12 line checks per Floor Master per
  frame; `cM3d_Cross_MinMaxBoxLine` was 5.99% self and `LineCheckGrpRp` 0.65%,
  with 5.44% of all samples in `MinMaxBoxLine` under `daFm_c::areaCheck`
  (corrected guest chain). A native hook of `daFm_c::areaCheck` (0x0214264C)
  or `cM3d_Cross_MinMaxBoxLine` (0x02010FFC) is the concrete WarpD CPU target
  if it becomes the lowest spot again; do not use the rejected per-group
  `GroundCrossGrpRp` hook.
- **JPA draw path**: same functions as Xboss0 (`JPADrawExecRotBillBoard::exec`
  2.00%, `JPABaseParticle::drawGpu` 2.15%, `calcParticle` 1.74%, etc.), plus
  collision line checks. Phase 1 native JPA hooks therefore pay on both
  WarpD and Xboss0; re-profile WarpD after Phase 1 before starting
  WarpD-specific collision work.
