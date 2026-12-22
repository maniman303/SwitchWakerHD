# Four-spot profile on the non-PGO EU build (2026-12-18, Default shadows)

> Historical profile (2026-12-18): the labels "Shadow details Default" and "shadow filtering 0"
> describe settings that were later removed. The current Default-only system and remaining
> Shadow maps option are documented in [shadow-system.md](shadow-system.md).


Console: handheld, stock clocks **CPU 1020 MHz / GPU 384 MHz / memory 1331 MHz**
(`[dk] clocks`), non-PGO EU build from checkout `243b3bad` plus the low-overhead
GPU pass profiler and the warp-control guard, NRO 65,198,768 bytes. Player
settings (unchanged during the run): Shadow details **Default**, shadow filtering
**0**, shadow scale 1.0, AO/FXAA on, radial blur on, aniso 8, dynamic resolution
off, resolution 1.00.

The earlier Continuous+ session that showed ~95% GPU and 12 ms shadow passes is
obsolete: its 4608x4608 shadow map was the cause. With Default shadows the shadow
target is 1024x1024 and shadow pass/clear are ~0.5-1.7 ms. All numbers below are
from the current settings.

## 0. New four spots

`tools/switch/scene_bench2.py` now benchmarks:

1. **Outside grandma house** (`save`, entry recipe from `scene_bench.py`)
2. **WarpD** (`warp 111`, room 0 point 0)
3. **Xboss0** (`warp 112`, room 0 point 0; the Dragon Roost Cavern boss arena
   `Xboss0` per `decomp/wwhd_src/d/d_meter_00.cpp`)
4. **Dragon Roost Island** (`warp 3`, room 13 point 0)

WarpD and Xboss0 replace the old warp 6 (Forest Haven inside) and warp 12
(Hyrule Castle), which now run at the 30 fps cap with Default shadows.

### 0.1 How they were found

The remaining `kAllWarps` destinations were swept after the warp guard fix,
waiting for shader drain and Link's control before each `bench rec` sample
(`build/wl/scan_low_*.log`). Known unsafe sweep destinations `M2tower`,
`M_DaiB`, `Mjtower` were skipped or used only for the warp-guard test; cutscene
traps such as Ojhous/Ojhous2 were skipped. Lowest steady measured fps:

| warp | stage | fps (`bench rec`, 300-900 frames) | draws | main ms | render ms | notes |
|---:|---|---:|---:|---:|---:|---|
| 111 | WarpD | **28.58** | 1895 | 34.41 | 14.79 | steady 28.5-28.8 |
| 112 | Xboss0 | **29.03-29.63** | 4422-4510 | 32.44-33.13 | 21.5-22.2 | boss fight varies 25.6-29.7 |
| 113 | Xboss1 | 29.67-29.74 | 946-1038 | 22.0-22.7 | 11.0-11.2 | next-lowest; not chosen |
| 3 | Dragon Roost (kept) | 29.55-29.83 | 2400-2442 | 32.48 | 20.75 | early-save arrival event |
| save | Outside grandma (kept) | 29.50-29.95 | 7235-7252 | 32.73 | 24.58 | main-bound |
| 70 | M_DragB | 30.01 | 4479 | 31.28 | 20.73 | at cap |
| 0, 2, 5, 11, 23, 47, 110 and the remaining warps | — | ~30.0 | — | — | — | scanned |

Warp 3 is ordered last in `scene_bench2.py`: its arrival event refuses later
warps under the warp-control guard.

## 1. Measurements

### 1.1 `scene_bench2.py` 50 s settled samples

Raw log: `build/wl/new_scene_bench2.log` (last 10 settled 5 s `[dk]` reports per
spot, median).

| spot | warp | fps | draws | us/draw | render busy (CPU) ms/s | GPU behind | GPU active % (ms/frame) |
|---|---:|---:|---:|---:|---:|---:|---:|
| Outside grandma house | save | 29.50 | 7252 | 4.674 | 726 (712) | 100% | 68.0% (22.9) |
| WarpD | 111 | **28.60** | 1902 | 18.383 | 427 (416) | 100% | 57.0% (20.1) |
| Xboss0 | 112 | **28.45** | 4510 | 7.795 | 663 (647) | 100% | 77.5% (26.5) |
| Dragon Roost Island | 3 | 29.70 | 2400 | 14.032 | 621 (608) | 100% | 58.0% (19.6) |

Run-to-run variance between boots is about 0.2 fps on the same spot (save was
29.95 in the previous run; Xboss0's samples ranged 25.6-29.7 as the boss fight
progresses).

### 1.2 `bench rec 300` per-frame metrics and thread profiles

Raw data: `build/wl/new_profile_run.log`,
`build/wl/new_profile_{save,warpd,xboss0,warp3}.json`, samples
`build/prof/new_{save,warpd,xboss0,warp3}.samples`, and reports
`build/prof/new_*_{game,render,worker2,update_ubo}.txt` (20 s `raw profile` per
spot, compiled ELF `build/switch-dk/wwhd.elf`).

| spot | fps (median) | main ms | render ms | p95 frame ms | GPU active ms/frame |
|---|---:|---:|---:|---:|---:|
| Outside grandma house | 29.75 (29.81) | 32.73 | 24.58 | 34.70 | 22.9-23.1 (69%) |
| WarpD | 28.58 (28.34) | **34.41** | 14.79 | 36.27 | 19.8-20.0 (56-57%) |
| Xboss0 | 29.63 (29.63) | **32.44** | 22.18 | 35.64 | 25.6-26.0 (74-75%) |
| Dragon Roost Island | 29.83 (29.92) | 32.48 | 20.75 | 35.10 | 19.6-19.8 (58%) |

`behind` is 100% at presents on all four; that flag is not sufficient by itself
to call a spot GPU-bound when the main thread is also ~32-34 ms.

### 1.3 GPU passes (Default shadows, 1024x1024 shadow target)

From the 5 s `[dk] GPU passes` lines captured in the JSON files; representative
medians/ranges (a pass's ms is GPU active time; draws are the pass's own draws).

| spot | active | main 1280x720 color+depth | 640x360 color 25/26 | FXAA | radial blur | shadow 1024x1024 depth 5 | shadow clear | 1920x1080 color 25 | present | GPU idle at frame start |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| save | 23.0 ms (68-69%) | 7.8 ms (2977) | 3.5 ms (4) + 0.5-0.7 | 3.2 ms | — | 1.3 ms (3431-3488) | 0.5-0.6 | — | 1.4 ms | 2.3-2.6 ms |
| WarpD | 19.9 ms (57%) | 5.0-5.1 ms (1019-1506) | 4.0 ms (4) + 0.5 | 3.1 ms | — | 0.8 ms (261) | 0.5 ms | — | 1.4 ms | **10.2-13.4 ms** |
| Xboss0 | 25.6-26.0 ms (74-75%) | 6.6-7.1 ms (2977-3321) | 4.1 ms (4) + 0.7 | 2.8-2.9 ms | **2.3-2.4 ms** | 1.5 ms (203-204) | 0.5 ms | — | 1.4 ms | 2.7-2.9 ms |
| Dragon Roost | 19.6-19.8 ms (58%) | 5.4-5.9 ms (1039-1163) | 2.4 ms (4) + 0.9 | 2.7 ms | — | 1.0-1.1 ms (945-993) | 0.5 ms | — | 1.4 ms | 5.6-10.0 ms |

Other passes: 320x180 color 2070 ~0.6-0.8 ms (1 draw) on all spots; 640x360
color 2054 / 1280x720 color 25 extras ~0.3-0.5 ms each. GPU sync per frame:
save 17 Fragments / 29 Full barriers; WarpD 19/29; Xboss0 23/28; warp3 17/31.

Key observations:

- **Default shadows are cheap:** shadow pass 0.8-1.5 ms and shadow clear
  0.5-0.6 ms on every spot, not the bottleneck.
- **WarpD has huge GPU idle (10-13 ms/frame)** while main is 34.4 ms: CPU is
  feeding the GPU slowly, so GPU work has ample headroom.
- **Xboss0 is the most GPU-loaded spot:** active 25.6-26.5 ms (74-77.5%), plus
  the only spot with radial blur active (2.3-2.4 ms). Main is also 32.4 ms, so
  it sits just inside both the main-thread and GPU budgets.
- **The 640x360 4-draw post target (~3.5-4.1 ms) and FXAA (~2.7-3.2 ms)** are
  shared GPU costs on every spot.

## 2. CPU profiles and bottlenecks

### 2.1 Outside grandma house (main-bound, 29.5-29.8 fps)

Main thread uses **32.73 ms/frame**, render 24.58 ms, GPU active 23 ms (68%).
Game code 72.5% / runtime 27.5%. Top main self time:

| function | % | ~ms/frame |
|---|---:|---:|
| `svcStoreProcessDataCache` | 4.03% | 1.32 |
| `memmove` | 2.29% | 0.75 |
| `svcWaitProcessWideKeyAtomic` | 1.98% | 0.65 |
| `gx2::emit` | 1.94% | 0.63 |
| `sead::worker_runtime::drainWorkerQueues` | 1.88% | 0.62 |
| `cBgWMesh::GroundCrossGrpRp` | 1.84% | 0.60 |
| `WorldSkeleton_l::updateWorldCompensated` | 1.21% | 0.40 |
| `ShapePacket::submitShape` | 1.21% | 0.40 |
| `ModelBinding_build` | 1.15% | 0.38 |
| `LayoutPane::updateMatrix_orig` | 1.13% | 0.37 |
| `drawVrkumo` | 1.11% | 0.36 |
| `hook_02555E5C` + `hook_02562F5C` | 0.97 + 0.91% | ~0.62 |
| `dBgS::WallCorrect` + `WallCorrectGrpRp` + `WallCorrectRp` + `cM3d_CalcPlaHD` | 0.97 + 0.93 + 0.73 + 0.75% | ~1.10 |
| `JPADrawExecStripeCross::exec` | 0.87% | 0.28 |
| `flush_deferred` | 0.83% | 0.27 |

Render thread: 26.51% parked/wait, active top `pack_uniforms_cached` 10.30%,
`apply_regs_now` 8.09% + 2.59%, `draw_impl` 7.22%, `execute` 3.78%, `memmove`
3.44%, `alu_continue` 2.87%, `submitted_uniform_block_held` 2.19%,
`prepare_stage` 2.16%, `bind_vertex_streams` 2.10%. Worker2 parked 76.5% but
`submitShape` 3.38% + `gx2::emit` 3.12%; update_ubo parked 87.2% but
`svcStoreProcessDataCache` 3.97%. Main-thread-bound; GPU has ~8 ms headroom.

### 2.2 WarpD (main-bound, 28.6 fps - lowest new spot)

Main thread **34.41 ms/frame** exceeds the 33.33 ms budget; render only 14.79 ms
and GPU active ~20 ms (57%, with 10-13 ms GPU idle at frame start). Game code
73.3% / runtime 26.7%. Top main self time is dominated by particle/effect work:

| function | % | ~ms/frame |
|---|---:|---:|
| `cM3d_Cross_MinMaxBoxLine` | 5.99% | 2.35 |
| `drainWorkerQueues` | 3.25% | 1.27 |
| `memmove` | 3.01% | 1.18 |
| `svcStoreProcessDataCache` | 2.95% | 1.16 |
| `JPABaseParticle::drawGpu` | 2.15% | 0.84 |
| `svcWaitProcessWideKeyAtomic` | 2.25% | 0.88 |
| `svcArbitrateLock` | 2.01% | 0.79 |
| `JPADrawExecRotBillBoard::exec` | 2.00% | 0.79 |
| `JPABaseEmitter::calcParticle` | 1.74% | 0.68 |
| `agl::VertexInputSet::bind` | 1.66% | 0.65 |
| `gx2::emit` | 1.39% | 0.55 |
| `JPADraw_l::drawHDParticle` | 1.15% | 0.45 |
| `flush_deferred` | 1.12% | 0.44 |
| `GroundCrossGrpRp` | 1.06% | 0.42 |
| `RenderTextureBindings::bindOwned` | 1.04% | 0.41 |
| `LayoutPane::updateMatrix_orig` | 0.94% | 0.37 |
| `JPABaseParticle::setPrmColor` + `finishGpuBuffers` + `JPADrawExecDirectionalCross` + `drawAlternateParticle` | 0.92+0.86+0.78+0.78% | ~1.32 total JPA |

JPA particle update/draw is ~10%+ of main; plus geometry/clip `cM3d` ~6%,
worker locks/queues ~5%, memory copies/flushes ~6%. Render is mostly idle
(56.14% wait); active top `pack_uniforms_cached` 5.01%, `apply_regs_now`
4.91% + 1.25%, `draw_impl` 4.26%, `program_hash_entry` 3.01%, `memmove` 2.56%,
`execute` 2.21%, `bind_vertex_streams` 1.56%. Worker2 89.2% parked; update_ubo
86.3% parked but `svcStoreProcessDataCache` 3.79% and
`uploadDirtyMaterialValues` 2.88%. Main-CPU-bound; GPU has large headroom.

### 2.3 Xboss0 (mixed GPU + main, 28.45-29.6 fps)

Main **32.44 ms/frame**, render 22.18 ms, GPU active 25.6-26.0 ms (74-75%;
`scene_bench2` median 77.5%). Game code 64.1% / runtime 35.9%. Top main self
time shows heavy JPA/particles and renderer resource work:

| function | % | ~ms/frame |
|---|---:|---:|
| `drainWorkerQueues` | 4.82% | 1.56 |
| `svcStoreProcessDataCache` | 4.78% | 1.55 |
| `memmove` | 4.46% | 1.45 |
| `svcArbitrateLock` | 3.78% | 1.23 |
| `gx2::emit` | 3.17% | 1.03 |
| `JPABaseParticle::drawGpu` | 2.36% | 0.77 |
| `JPADrawExecBillBoard::exec` | 2.14% | 0.69 |
| `agl::VertexInputSet::bind` | 2.06% | 0.67 |
| `svcWaitProcessWideKeyAtomic` | 2.03% | 0.66 |
| `flush_deferred` | 1.77% | 0.57 |
| `bindTextureSampler` | 1.51% | 0.49 |
| `JPABaseEmitter::calcParticle` | 1.45% | 0.47 |
| `JPADraw_l::drawHDParticle` | 1.30% | 0.42 |
| `ModelBinding_build` | 1.24% | 0.40 |
| `MagmaBall::draw` + `prepareRendering` | 1.22 + 0.83% | ~0.67 |
| `JPADraw_l::drawAlternateParticle` + `finishGpuBuffers` + `setPrmColor` | 1.14 + 0.98 + 0.94% | ~1.0 |
| `RenderTextureBindings::bindOwned` | 1.00% | 0.32 |
| `ModelPacket_update` | 0.94% | 0.31 |
| `uploadMaterialValues` + `uploadFrameValues` | 0.85 + ... | — |

Render thread is 32.56% wait, active `pack_uniforms_cached` 8.28%, `draw_impl`
8.16%, `apply_regs_now` 6.41% + 2.62%, `bind_vertex_streams` 3.76%, `execute`
3.58%, `memmove` 3.32%, `alu_continue` 2.34%,
`submitted_uniform_block_held` 2.26%, `svcSendSyncRequest` 2.01%. Update_ubo
has 5.58% `svcStoreProcessDataCache`, 3.38% `uploadDirtyMaterialValues`,
2.56% `uploadMaterialValues`, 1.97% `uploadFrameValues`. GPU passes add radial
blur (2.3-2.4 ms) missing on the other spots; main 1280x720 pass 6.6-7.1 ms and
640x360 color26 4.1 ms dominate GPU. Both main and GPU are near budget; improving
only CPU or only GPU leaves the other near 30 fps.

### 2.4 Dragon Roost Island (main-bound, 29.6-29.8 fps, early-save arrival event)

Main **32.48 ms/frame**, render 20.75 ms, GPU 19.6 ms (58%). Game code 73.7% /
runtime 26.3%. Top main self time:

| function | % | ~ms/frame |
|---|---:|---:|
| `svcStoreProcessDataCache` | 3.06% | 0.99 |
| `memmove` | 2.43% | 0.79 |
| `svcWaitProcessWideKeyAtomic` | 2.28% | 0.74 |
| `fpcSch_JudgeByID` | 2.22% | 0.72 |
| `cBgWMesh::GroundCrossGrpRp` | 1.69% | 0.55 |
| `ModelBinding_build` | 1.67% | 0.54 |
| `drawVrkumo` | 1.48% | 0.48 |
| `cNdIt_Judge` | 1.41% | 0.46 |
| `gx2::emit` | 1.41% | 0.46 |
| `hook_02562F5C` + `hook_02555E5C` | 1.37 + 1.32% | ~0.87 |
| `ShapePacket::submitShape` | 1.30% | 0.42 |
| `LayoutPane::updateMatrix_orig` | 1.17% | 0.38 |
| `setLight_bg` | 1.13% | 0.37 |
| `JPADrawExecStripeCross::exec` | 1.09% | 0.35 |
| `fopAcM_findObjectCB` + `cTgIt_JudgeFilter` | 1.00 + 1.00% | ~0.65 |
| `wave_move` | 0.98% | 0.32 |
| `ModelPipeline_l::updateLighting` | 0.96% | 0.31 |
| `flush_deferred` | 0.93% | 0.30 |
| `dBgS::WallCorrect` | 0.91% | 0.29 |

The early-save arrival event is visible as the process/tag search cluster
(`fpcSch_JudgeByID` + `cNdIt_Judge` + `fopAcM_findObjectCB` + `cTgIt_JudgeFilter`
= 5.6%, ~1.8 ms). Render: 37.16% wait, `draw_impl` 8.30%, `apply_regs_now`
6.89% + 2.72%, `pack_uniforms_cached` 6.49%, `memmove` 3.24%, `execute` 3.19%,
`prepare_stage` 2.09%, `svcSendSyncRequest` 1.80%. Worker2 89.4% parked;
update_ubo 87.8% parked with `svcStoreProcessDataCache` 3.26%. Main-CPU-bound
during the early-save arrival event; a late-progress Dragon Roost profile is
still needed to separate event cost from steady gameplay.

## 3. Ranked findings and next steps

1. **WarpD (warp 111): reduce main-thread JPA particle update/draw CPU.**
   JPA functions total ~10% of main (2-3 ms) plus `cM3d_Cross_MinMaxBoxLine`
   ~6% (~2.4 ms), `drainWorkerQueues`/locks ~5%, memory flush/copies ~6%.
   The GPU is only 57% active with 10-13 ms idle, so any main-CPU saving here
   translates directly into fps. Profile a captured frame / identify the
   particle emitters and box-line clipping callers, then add batch/culling or
   avoid redundant JPA emitter updates; verify with `bench rec` and profile.
2. **Xboss0 (warp 112): attack both the GPU post chain and main particle CPU.**
   GPU active 25.6-26.5 ms: radial blur 2.3-2.4 ms, 640x360 color26 4.1 ms,
   FXAA 2.9 ms, main scene 6.6-7.1 ms; main 32.4 ms with JPA particles ~10%,
   worker queues/store/memmove ~14%. Remove/optimize the radial blur or post
   target path without changing pixels, and optimize boss particle (MagmaBall /
   JPA emitter) CPU; measure with both `GPU active` and main ms.
3. **Outside grandma house: main thread CPU is the wall.** 32.73 ms main vs
   23 ms GPU. Top targets: `svcStoreProcessDataCache` 4.03% + `flush_deferred`
   0.83% (4.9%), `memmove` 2.29%, collision set cluster (~5.2%:
   `GroundCrossGrpRp` + `WallCorrect` + `WallCorrectGrpRp` + `WallCorrectRp` +
   `cM3d_CalcPlaHD`), worker queue drain 1.88%, native lighting hooks 1.88%,
   sea/cloud `drawVrkumo` + `wave_move` 1.84%, model/ShapePacket submission
   ~2.4%, LayoutPane 1.13%.
4. **Dragon Roost Island: main CPU during arrival event.** Process/tag search
   cluster 5.6% (~1.8 ms), cache/memmove/flush ~6.4%, lighting hooks 2.69%,
   collision cluster ~2.6%, sea/weather ~2.5%. Re-profile with a late-progress
   save and no arrival event before spending effort on the event-only searches.
5. **Shared GPU costs (all spots):** 640x360 four-draw post target ~3.5-4.1 ms
   and FXAA 2.7-3.2 ms; main 1280x720 pass 5.0-7.8 ms. Optimize the post-chain
   shaders/pass merges with pixel/lockstep checks; do not disable player
   settings. Shadow pass/clear are now only 0.8-1.5 / 0.5-0.6 ms (Default
   shadows), so shadow optimizations are lower priority than CPU particle/cache
   work and the post chain.
6. **Barriers:** 17-23 Fragments and 28-31 Full barriers per frame, mainly
   transfer Full barriers (13-14 before + 15-17 after); worth attributing and
   trimming after the CPU/GPU work above.

## 4. Profiler and verification notes

- The GPU pass profiler is the low-overhead extension (`runtime/src/gfx/deko/`:
  `gpu_pass_mark`, timestamps only in every 30th sampled frame). Its
  base-vs-profiled A/B on the previous four spots was within ~0.2 ms (+0.11 ms
  max at the save spot, other spots within noise), so the percentages and pass
  times above are comparable to base gameplay. `WWHD_DK_GPU_PASSES=0` disables
  it unless dynamic resolution is on.
- `tools/switch/scene_bench2.py` now visits save -> WarpD -> Xboss0 -> Dragon
  Roost (warp 3 last because its arrival event refuses later warps), waits for
  Link's control with `bench status` before warping, retries if refused, and
  reports both `GPU behind` and `GPU active`.
- The warp-control guard added after the `M_DaiB`/`M_DaiMB` crash refuses debug
  and overlay warps while a cutscene/event, message, menu or scene transition
  is active (`docs/debug-server.md`). The scan skipped the unsafe `M2tower`,
  `M_DaiB`, `Mjtower` stages and cutscene-only traps.
- Validation protocol for changes: run `scene_bench2.py` on the non-PGO EU
  build with stock clocks (check `[dk] clocks` CPU 1020 / GPU 384 / memory 1331),
  compare with `bench rec 300` main/render/GPU active, check `[dk] GPU passes`
  and `GPU sync`, verify visuals with screenshots/lockstep where applicable, and
  never change `settings.ini` as a fix.

**Follow-up (2026-12-19):** after the Phase 1 lighting/aspect and runtime hot-path
fixes all four spots report 30.00 fps in a fresh `scene_bench2.py` run; Xboss0 is
now the lowest (only remaining settled dips, highest GPU duty 78%). Fresh Xboss0
profile, re-run table and the next optimization plan are in
[xboss0-30fps-plan.md](xboss0-30fps-plan.md).
