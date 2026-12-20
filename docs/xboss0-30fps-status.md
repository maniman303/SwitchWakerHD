# Xboss0 30 fps — status and working notes (2026-12-19)

This is the honest running status after the 2026-12-19 optimization pass. It separates
what is measured, what was kept, what was tried and dropped, and where the remaining
frame-time dips come from.

## Goal and constraints

- Non-PGO EU Switch build, stock clocks (`CPU 1020 MHz, GPU 384 MHz, memory 1331 MHz`),
  player settings / quality / resolution / FXAA / shadows unchanged.
- Target: Xboss0 (warp 112) stable 30 fps in calm and in the boss-attack JPA bursts
  (~800 extra particle draws, 4400 -> 5200 draws/frame).
- `decomp/` and `mods/ZeldaWWHDMods/` untouched.
- Settings on the console were restored to `build/settings_before_jpa.ini`
  (`WWHD_DK_RUNS=1`, `WWHD_DK_UF_CACHE=2`) before the final measurements; the current
  working tree's defaults turn on guest MEM2 import, depth compression and tiled cache
  (`runtime/src/gfx/deko/memory.cpp`, `surfaces.cpp`, `gpu_sync.cpp`).

## Current measured state

Latest deployed test build: `build/wl/xboss_opt6.nro` (working tree at that commit-less
state; `build/gen` regenerated with the new hooks, two hook-abi warnings still present
in the generated table because the declaration fix came after that recomp).

60 s stationary Xboss0 recordings (`wl_rec.py LABEL 1800`, 1800 frames):

| build | all fps | dt p50 / p95 ms | main mean / p50 / p95 ms | render p50 / p95 ms | sampled GPU max ms | main frames >33.3 ms | slow >34.5 ms |
|---|---:|---:|---:|---:|---:|---:|---:|
| opt4 (pre-J3D/JPA-calc hooks) | 29.88 | 33.33 / 35.20 | 27.64 / 27.21 / 31.42 | 24.91 / 27.99 | 31.16 | 24 | 12.5% |
| opt5b (+ native J3D uploads/binds, calcParticle) | 29.80 | 33.38 / 35.49 | 27.65 / 27.03 / 32.40 | 25.75 / 30.49 | 32.92 | 24 | 14.8% |
| **opt6b (latest, with draw-loop prefetch and first-particle prefetch)** | **29.90** | **33.38 / 35.02** | **26.84 / 26.51 / 29.43** | **25.41 / 28.38** | **30.44** | **5** | **11.7%** |

opt6 (the 60 s run just before opt6b) happened to contain no >5000-draw burst
(max 4768 draws): main mean/p95 = **26.57 / 28.45 ms**, 0 frames >33.3 ms, 1800 frames
in 60.09 s (29.96 fps). opt6b did hit the burst (max 5237 draws, 51 frames >5000):

| opt6b slice | frames | dt p50 / p95 | main mean / p50 / p95 | render p50 / p95 |
|---|---:|---:|---:|---:|
| calm, draws <=4600 | 1575 | 33.31 / 34.86 | 26.47 / 26.36 / 28.00 | 25.26 / 26.90 |
| burst, draws >4600 | 225 | 33.61 / 35.86 | 29.43 / 28.89 / 32.56 | 27.53 / 30.79 |
| big burst, draws >5000 | 51 | 34.87 / 37.32 | 31.93 / 31.88 / 33.42 | 30.16 / 31.71 |

`scene_bench2.py --spots 112 --settle 15 --warp-wait 0 --sample 50` on opt6:

```
warp 112 Xboss0: 30.00 fps at 4466 draws, 7.464 us/draw, render busy 759 ms/s
(CPU 743 ms/s), GPU behind 100% of presents, GPU active 76.0% (25.4 ms/frame)
(settled median of the last 10 reports: 30.0, 30.0, 29.4, 30.0, 30.0, 30.0, 30.0, 29.9, 29.5, 30.0)
```

So the main-thread CPU wall has been pushed from ~29.4 mean / ~31.8 p95 / ~34.3 max
to ~26.8 mean / ~29.4 p95 / ~33.4 burst p95, and the 1 s window fps p5 went to 29.92
with median 30.00. **Remaining gap:** two of ten `scene_bench2` settled samples still
read 29.4 / 29.5, and 11.7% of frame intervals exceed 34.5 ms (jitter around 33.3 ms,
not a lower average: mean frame interval is 33.38 ms). The dips are now subtle but not
gone; the goal remains all ten samples at 30.0.

## What actually worked (kept)

Measured from thread-sampler profiles (`build/prof/opt5b_xboss0_game.txt`, `pf2`, etc.)
and the recording runs above:

1. **Uniform-block snapshot copy** (`runtime/src/gx2/submitted_uniforms.h`):
   - NEON 64-byte copy and 2-ahead line prefetch of the scattered guest uniform blocks
     in `Snapshot::build` (`call_display_list` was 4.66% of main; copy is ~550 KB per
     display list, ~6 lists/frame). Prefetch loop was unrolled to fixed cache-line
     checks (`640 B` cap) because the loop itself had become ~half of call_display_list.
   - Net: call_display_list 4.66 -> 4.1%, plus large burst benefit on the copy stalls.
2. **Native J3D uniform uploads** (`runtime/src/hooks_j3d.cpp`, hooks
   `027FB880`, `027FBACC`, `027FC118`): reimplemented `UniformBuffer::clear`,
   `writeWords` and `flush` inline using the same field-descriptor/type tables and
   exact byte-reversed word stores. `uploadMaterialValues` 1.04% -> ~0.03%,
   `uploadFrameValues` 0.47% -> ~0.07%, `uploadMatrixValues` gone from the top.
3. **Native uniform-block binds** (`027FF75C/027FF88C/027FF9C0/027FFB48`): same
   location lookups, `note_uniform_block` and `GX2Set{Pixel,Vertex,Geometry}UniformBlock`
   register writes through `gx2::fast_set_*_uniform_block` (no guest frame/import).
4. **Native `JPABaseParticle::calcParticle` (`0281FBD8`)** with two-ahead list/particle
   prefetch, forwarding to the original helpers (`f_02826720`, `f_0282DCBC`,
   `f_0282685C`, ...). `calcParticle` 1.52% -> 0.74%, `calcVelocity` 0.75% -> 0.39%
   (its particle lines are now warm). Semantic control flow copied from the generated
   EU body.
5. **JPA draw-loop prefetch / caches** (`hooks_jpa.cpp`, `hooks_bind.cpp`):
   - two-ahead particle/node prefetch in `drawHDParticle` (`0282D754`) and
     `drawAlternateParticle` (`0282C9D0`);
   - billboard matrix cache (`MatrixCache`: matrix words + double matrix + double
     inverse; skips 24 matrix re-reads/conversions per particle); `02832B34`
     1.68% -> 0.89%;
   - prefetch of `RenderTextureBindings` mask + owned `Textures/Samplers` objects
     before `shader->apply` (`hook_02825284`); `hook_027FE5B8` 1.32% -> 0.14%;
   - prefetch of pool swap/layout lines and uniform-pair `advance()` input; prefetch
     of next particle vertex-input descriptor lists (first particle before apply,
     pipeline for the rest).
6. Earlier kept baseline from this session: native JPA draw/visitor hooks already in
   `hooks_jpa.cpp`/`hooks_bind.cpp`, deferred cache clean batching (D2'), register
   caches for fetch shader/textures/samplers/borders, GPU depth compression + tiled
   cache defaults (owner visual check still advisable; lockstep on grass identical).

## Tried and dropped (do not repeat without new evidence)

- **256-byte unrolled snapshot copy + 4-block prefetch distance** (`pf4`):
  calm main regressed (~27.1 -> ~27.9 ms p50), reverted to 64-byte loop and 2-ahead
  prefetch (`pf`/opt3/opt4 line).
- **Vertex-bind cache inside `drawGpu`** (`vc2`): per-particle fetch-shader/attrib
  argument compare replaced calls that were already cheap global-cache hits, and the
  first version crashed because it passed a uniform-block value instead of the fetch
  shader address (`0xa78e11000` data abort, fixed and removed). No measurable gain,
  reverted.
- **Display-list register-write dedup** (earlier in the session/plan): main regressed
  +0.22 ms while only saving render staging; reverted.
- **Native `calcParticle` calling helpers through `call_guest`** overhead was avoided
  by direct generated-function calls; do not replace direct calls with per-particle
  hit-testing wrappers.
- **Broad same-thread flush batching / offload** (earlier): absorbed into worker/render
  waits; do not retry generalized; D2' render-thread deferred clean batching is the
  kept targeted version.
- **Off-thread cache-clean helper** (2026-12-19): moved the render thread's deferred
  `svcStoreProcessDataCache` batches onto a core-0 helper thread that the render thread
  waited for (`queued >= cleaned`). Both builds crashed early at the title screen in the
  GX2 render thread on bogus draw/clear arguments (`GX2ColorBuffer* = 0x68000000`,
  `GX2DrawIndexedEx(count = 0x226fff60, indexAddr = 1)`) after
  `[gx2] corrupt display list command ...` lines. The guest display-list memory was
  being corrupted: the helper cleaned ranges asynchronously while the main thread kept
  writing them (and the first, higher-priority version produced far more corrupt-list
  lines). Reverted to the render-thread drain. Do not offload cache maintenance while
  the main thread may still write the same lines.
- **Lockstep single-frame picture flake**: `outset_grass` sometimes differs in exactly
  one frame (same game state/draws; e.g. step 45 hash `F119...` vs `82DB...`, step 74
  `6D12...` vs `05E5...`). This reproduces on the **old `jpa5.nro` baseline** under the
  same settings (2 of 2 runs: one fail, one pass) and with GPU flags off, so it is a
  pre-existing timing-sensitive picture nondeterminism (not introduced by the latest
  hooks; last opt6 run was IDENTICAL). Do not use a single lockstep run as a rewrite
  verdict without repeating; still report it honestly.

## Where the remaining time goes / next plan

The main thread is now below frame time for almost all bursts; the remaining 29.4 /
29.5 settled samples and 34.5 ms frame jitter cannot be fixed by CPU cuts alone without
first knowing whether they are main-wall waits, render/GPU burst time, or pacing.

Remaining main-thread self hotspots from the opt5b profile (normalize ~76% active):

- `call_display_list` snapshot copy **4.1%** (~1.3 ms; copy ~0.65 ms + prefetch ~0.3 +
  entry overhead); still the largest single line.
- `gx2::emit` / staging **2.97%** (~1 ms); ~30k commands/frame, per-command
  `recording()` + coalesce + word copies.
- JPA draw path remaining **~8%** (`hook_02825284` 1.7, `hook_027BFE5C` 1.6,
  `bind_texture_sampler`+`set_texture` ~1.3, `hook_02832B34` 0.9, `0282D754` 0.9,
  `0282C9D0` 0.8, `jpa_uniform_pair_advance` 0.6, `hook_02825158` 0.3).
- `ModelBinding_build` (`027FDA54`) **1.64%** (~0.55 ms).
- `MagmaBall::draw` 1.37 + `prepareRendering` 0.99 + magma helpers ~0.5%.
- `LayoutPane::updateMatrix` `f_028766CC_orig` 1.24 + `hook_028766CC` 0.53.
- JPADraw visitors: `028363FC` 0.66, `028328C0` 0.56, `02831054` 0.46,
  `028371F8` 0.44, plus `0282DCBC` 0.55.

Concrete next steps, in order:

1. **Burst-aligned hitch diagnosis.** Enable the existing thread-sampler hitch mode
   (`logs/hitch_profile.flag`, or `WWHD_DK_*` capture diagnostics) across a 60 s
   Xboss0 burst run, then inspect `main_profile.py <hitch file> --hitches`. Identify
   whether slow intervals are: main wall blocked in `svcWait*`/`drainWorkerQueues`/
   depth peek; render thread present/GPU acquire; or GPU burst. This decides whether
   the next work is CPU, wait/ordering, or GPU.
2. **Fix hook-abi declarations and regenerate `build/gen` once** (already edited:
   `0281FBD8` writes include `r1`, `02825158` writes include `r4`; old gen table still
   has the two warnings). This also lets callers elide saves around those hooks.
3. **Snapshot-copy reduction without semantic risk.** The 6 submissions/frame each
   copy ~1000 blocks (~550 KB). Options: share copies across consecutive
   `GX2DirectCallDisplayList` calls inside one `submitDisplayLists` rebuild (only
   between calls with no `finishRenderPass` between; must handle concurrent worker
   writes), or cache per-block bytes with a cheap validity check. This is the only
   remaining >1 ms single main item; prototype carefully and gate on lockstep.
4. **Cheap remaining main cuts:** specialize `emit`/`set_regs` recording path to avoid
   double copies (`set_regs` stack buffer -> `emit` -> display list); native visitor
   hooks for `JPADrawCalc*`; native/wrapper for `ModelBinding_build`; fast path in
   `hook_028766CC` for panes with no aspect/fade/name-filter work.
5. **GPU check if main waits disappear:** settle GPU burst p95 (currently sampled max
   30.4 ms, scene_bench GPU active 76% at 25.4 ms/frame); confirm depth compression /
   tiled cache visually with the owner; if GPU becomes the wall, optimize the burst
   post passes (radial blur / 640x360 chain) in the renderer.
6. **Final validation before calling it done:** all four `scene_bench2` spots (save,
   warp 111, 112, warp 3), repeated 60 s Xboss0 recs, lockstep on `outset_grass`
   (repeat because of the pre-existing flake), restore `settings.ini`
   byte-identical to `build/settings_before_jpa.ini`, and ask the owner to confirm
   the Xboss0/coast/foam/fog picture.

## Code map (current working tree, uncommitted)

- `runtime/src/gx2/submitted_uniforms.h` — NEON snapshot copy, unrolled prefetch.
- `runtime/src/hooks_jpa.cpp` — native JPA hooks, `calcParticle`, draw loops,
  matrix cache, prefetch, `call_guest` cache, uniform-pair advance.
- `runtime/src/hooks_bind.cpp` — native vertex/texture binding hooks.
- `runtime/src/hooks_j3d.cpp` — native J3D uniform uploads and block binds.
- `runtime/src/gx2/gx2_fast.h`, `gx2_resources.cpp` — fast setters, fast uniform-block
  setters (the old register-write cache `set_regs_cached` was removed on 2026-12-20:
  it introduced random hangs, pop-ins and broken textures).
- `runtime/src/platform/switch_cache.h/.cpp` — D2' deferred cache clean batching.
- `runtime/src/interp_fx.cpp` — `hook_027FB678` -> `jpa_uniform_pair_advance`.
- `tools/recomp/hooks_perf.txt` — hook list (new J3D/JPA entries).
- `runtime/src/gfx/deko/{memory,surfaces,gpu_sync}.cpp` — default-on import +
  depth compression + tiled cache (reviewed defaults; env/test overrides remain).
- `build/gen` — regenerated with the new hooks (backup: `build/gen-bak-opt`).
- Console currently runs `build/wl/xboss_opt6.nro` on SD (`switch/wwhd/wwhd.nro`)
  with `settings_before_jpa.ini`; game is at Xboss0 from the last `scene_bench2`.
