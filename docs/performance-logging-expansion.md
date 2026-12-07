# Performance logging: what we have and what to add

Research only, 2026-12-07. Nothing here is implemented beyond the frame profile of
`runtime/src/frame_profile.{h,cpp}`. The goal of this document is to decide which measurements would
actually make optimization work possible before adding more instrumentation.

The short version: we already measure **how long** things take at a coarse level (thread CPU, GPU pass
time, frame pacing, per-draw stage averages). What we mostly lack is **attribution** (which game pass,
actor or resource the cost belongs to), **distributions** (a few outliers hiding inside an average) and
**volumes** (draws, triangles, state changes, bytes moved). Those three are what turn a number into a
fix.

## Status (2026-12-08)

Implemented in `runtime/src/frame_profile.{h,cpp}` and its call sites:

- **Pass tags** (`OP_PROFILE_TAG`, `fprof::Tag`): the shadow pass, the play scene's draw, the HUD mark,
  the native post passes (FXAA, radial blur), the present pass and the settings overlay. Every counter
  below is split by tag.
- **Exact counters per tag**: draws, instanced draws, triangles, vertices, index bytes, texture binds,
  target changes, barriers and full barriers, clears, copies, scans, invalidates, submits, uploads and
  uploaded bytes, shadow draws, shader waits, draws skipped for shaders, shader translations.
- **Sampled draw cost**: log2 histogram (p50/p90/p99 approximate), index-byte histogram, and the eight
  slowest draws with tag, primitive, count, index bytes, VS and PS addresses.
- **Frame history**: the last 600 frames in a fixed in-memory ring (frame time, draws, tag, hold, ms
  per part), written to `logs/fprof_history.txt` only on request (Dev tab button or debug server
  `fprof dump`).
- **Waits by site**: flip, DrawDone, CopySurface, vsync, save state, other.
- **GPU pass kinds** in the same report (draw, clear, copy, present, post, idle), from the deko3d
  timestamps.
- **Self-check**: the parts' self times must telescope to the root spans, and no part's self time may
  exceed its total; a mismatch is logged as `[fprof check]`.

Still open (the P1/P2 items below): actor tags on draws, per-thread occupancy, per-request asset detail,
texture churn, bandwidth estimate, hardware GPU counters, the no-mid-frame-submit test mode, and a
machine-readable output format.

## 1. What we collect today

Everything below is collected somewhere in the runtime; "opt-in" means a switch or env var.

### Frame and thread CPU

| Data | Source | When | Where it goes |
|---|---|---|---|
| Main-thread pass, physics (process execute), asset load, shadow pass, game wait, base shape, shading, shadow draws, render other, present path, GPU wait, render wait | `frame_profile.{h,cpp}` (`fprof`) | Dev tab **Frame profile** / `WWHD_FRAME_PROFILE=1`; GPU parts reuse `GpuPasses` | one `[fprof]` line per 120 swaps, latest line in the Dev tab |
| Game CPU, render CPU, GPU interval | `perf_metrics.{h,cpp}` | while the Graphics panel is visible / the overlay wants it | `[prof]` report, Copy performance report |
| Render-thread op counts and sampled op times (draws, registers, clears, copies, scans, invalidates, flushes, DrawDone, swaps) | `render_prof.{h,cpp}` (`rprof`) | `WWHD_PROFILE`, **Render profiler**, `WWHD_RENDER_STATS` | `[prof]` lines, latest report |
| Draw phases (shader, indices, targets, pipeline, uniforms, textures, descriptors, pass, record, vertex, submit), uniform sub-phases, draw classes | `rprof` | as above | `[prof]` lines |
| Uploads by kind (vertex, index, UBO, uniform vars, texture), unique guest bytes, write-backs, texture checks/releases/remakes | `rprof` | as above | `[prof]` lines |
| GPU spans (busy / idle between command buffers) | `rprof` (`add_gpu_span`) | as above | `[prof]` lines |
| Main-thread runtime-call sampler (where the thread is: runtime call, wait, GX2, FS, core wait), dispatches, sends, queue-full waits | `main_profile.{h,cpp}` (`mainprof`, `HleMark`) | `WWHD_MAIN_SAMPLER`, Dev tab | `[main]` lines every 5 s |
| Pass CPU by kind (logic, blended hold, record), model stats, frames/step, paced drawn share | `interp.cpp`, `PassTimer` | `WWHD_INTERP_PASS_STATS` | `[interp]` lines |
| Stack samples of the game/render threads (PC/LR/FP), hitch-only mode | `platform/thread_sampler*` | debug server `profile [s]`, `WWHD_SAMPLE_THREADS` on desktop, hitch flag | `logs/prof_*.samples`, `tools/switch/main_profile.py` |

### Renderer

| Data | Source | When | Where it goes |
|---|---|---|---|
| FPS, GX2 ops/frame (draws, clears, copies, scans, invalidates, flushes, waits), render busy/CPU, present split (fence, acquire, submit), GPU behind %, command/stream/heap/image/shader memory, file calls, audio gaps | `gfx/deko/backend.cpp` `frame_stats()` | every 5 s | `[dk]` lines |
| Per executed draw: us/draw = lookup + indices + resources + state + submit; skips by reason; memo/combo/texture-cache hit rates; KiB/frame vertex, index, uniform, stream, reused; submits, GamePad draws | `Renderer::Perf`, `draw.cpp` `Lap` | every 5 s | `[dk]` draws line |
| Shader stats (translated, DKSH memory/cache hits, queued, compiled + ms, failed, pending, draws skipped, load ms, code KiB) | `gfx/deko/shaders_dk.cpp` `ShaderStats` | every 5 s | `[dk]` shaders line |
| Surfaces (count, MiB, render targets MiB), uploads/frame + KiB + ms, clears/copies/invalidates/scans ms, descriptor and sampler stats, hitches, resolution, FXAA/HUD shares | `gfx/deko/surfaces.cpp`, `backend.cpp` | every 5 s | `[dk]` surfaces / resolution lines |
| **GPU time per pass** (timestamp every 30th frame, label = kind + target size/format, draws), GPU idle at frame start vs CPU time to the first pass | `GpuPasses` (`WWHD_DK_GPU_PASSES`, on by default) | every 30th frame | `[dk] GPU passes`, `[fprof]` |
| Barriers by reason, pass changes, deferred uploads, zcull drops | `gfx/deko/gpu_sync.cpp` | every 5 s | `[dk] GPU sync` |
| Draw-run census (identical / VS-only / VS+PS / ALU / weather / index joins, breakers, by VS) | `gx2/draw_run_census.h` | `WWHD_DRAW_RUN_CENSUS=1` | `[run census]` |
| Native draw / J3D / pass / description counters, MDI and shader-rewrite batches, verify mismatches | `native_draw/native_draw.cpp`, `gx2/native_*` | every 300 frames, gated by `rprof::stats_logs()` | `[native-draw]`, `[j3d-desc]`, `[native-pass]`, `[j3d-d1]`, `[j3d-desc-depth]`, `[pkt-persist]` |

### Pacing, waits, flips

| Data | Source | When | Where it goes |
|---|---|---|---|
| Flip intervals p50/p95/p99/max, over 25/34 ms, swap-to-flip | `gx2_core.cpp` `log_flip_pacing` | `WWHD_LOG_FLIP_PACING=1` | `[gx2 flips]` every 300 flips |
| Per-site render sync waits (flip, DrawDone, vsync, savestate, CopySurface) | `render_sync`, `sync_stat` | `WWHD_SYNC_STATS=1` / `[gx2]` | `[gx2] render_sync` line |
| Hot vsync spins vs sleeps, vsync trace, flip trace, step trace | `gx2_core.cpp`, `interp.cpp` | `WWHD_LOG_VSYNC`, `WWHD_TRACE_FLIPS`, `WWHD_TRACE_STEPS` | log / trace files |
| Per-frame render-thread parts, present holds, flips, display timing, game waits/vsync/passes/drops | `gfx/vulkan/frame_breakdown.{h,cpp}` + `stutter_trace.h` | `WWHD_VK_FRAME_BREAKDOWN=1` + `WWHD_VK_STUTTER_TRACE=file` (Vulkan) | `stutter.csv` |
| Drawoff hazard census, event trace, c2 flip waits | `drawoff/drawoff.{h,cpp}` | `WWHD_DRAWOFF_CENSUS`, `WWHD_DRAWOFF_TRACE` | `[drawoff]` lines |
| Thread core use, message queue counts, ticks, rendezvous waits | `threads.cpp` | `WWHD_SCHED_STATS=2`, `WWHD_MSGQ_STATS`, `WWHD_TICK_STATS`, `WWHD_TRACE_RDV` | `[sched]`, `[msgq]`, `[tick]`, `[rdv]` |

### Benchmark and black-box tooling

| Data | Source | When | Where it goes |
|---|---|---|---|
| Per presented frame: frame time, render busy, main CPU, sampled GPU, GPU behind, draws, internal resolution, control | debug server `bench rec` (`platform/bench_switch.{h,cpp}`) | on request | text reply, parsed by `tools/switch/perf_test.py` |
| fps, fps p5 window, dt p50/p95/p99, main ms, render ms, GPU ms, draws, behind %, resolution | `perf_test.py summarise()` | on request | JSON/CSV tables, verdicts |
| Frame-time and `[prof]` window fields (render CPU, ops, idle, GPU wait, draw classes, uploads, ...) | `tools/bench/run_bench.py` | on request | `summary.json` / `summary.csv` |
| Hitch summary: frame ms, render ms, draws, shader ms, uploads, clears/copies/invalidates/scans, submits, present | `check_hitch`, `[hitch]` | always (first 300) | log |
| Full profile / hitch stack samples | thread sampler | debug server, hitch flag | `.samples` files |

There is also a long tail of debug traces (light, camera, Link, particles, random numbers, aspect, decomposition stats, ...). They are useful for correctness work but not performance measurement; the doc does not cover them.

## 2. What the current numbers can and cannot answer

They can answer: *is the frame limited by the main thread, the render thread, the GPU or vsync (roughly);
did a build get faster; where in the renderer's per-draw stages is the CPU; which GPU pass kinds are
expensive; did a hitch happen; is the heap/stream/memory growing.*

They cannot answer most of the questions that decide what to optimize:

- **Which game system or pass owns the cost.** `[fprof]` knows "base shape 2.1 ms" but not whether it was
  the shadow cascades, the main scene, the HUD or the GamePad picture. `[dk] GPU passes` labels GPU
  passes but the CPU counters are global.
- **Which actor, model or texture is expensive.** The averages are over thousands of draws; one model
  with a pathological index conversion, one 8 MiB texture re-upload or one shader miss disappears in them.
- **The shape of the distribution.** We log means and a few percentiles of frame time, but not the
  distribution of draw cost, upload size, state changes per draw, or shader lookup time. Optimization
  targets the tail, not the mean.
- **How much work there is.** Draws/frame is logged, but triangles, vertices, index bytes, instances,
  render passes, render-target switches, pipeline/descriptor/texture binds and barrier counts are
  mostly not (barriers only in the GPU sync line; runs only in an opt-in census).
- **How much memory traffic a frame causes.** Uploads are counted; render-target writes, texture reads,
  scan copies, write-backs and cache effects are not joined into one bandwidth figure, although the
  CPU and GPU share one LPDDR4 bus (~21 GB/s at 1331 MHz, `docs/gpu-optimizations-spike.md`).
- **Whether the GPU time is real GPU work.** The GPU pass timestamps include gaps where the GPU waits
  for the render thread's next submit (the spike doc's caveat); only the frame-start idle is separated.
- **Why a hitch happened.** `[hitch]` logs the frame itself, but not the frames or events before it, and
  it is capped at 300 lines.
- **Which shader/pipeline/asset load stalled a draw.** Counts exist; per-program, per-texture and
  per-request costs do not.
- **How the threads are scheduled.** `[sched]` is opt-in; the standard report has no per-core occupancy
  or blocked-time breakdown.

## 3. Principles for the next instrumentation

1. **Attribution before more timers.** A tag on the command stream and on counters multiplies the value
   of everything already measured. One pass tag turns every existing counter into a per-pass counter.
2. **Counters are cheap, clocks are not.** Always-on counters (draws, bytes, binds, triangles) cost an
   increment; timers cost two clock reads. Time per draw must stay sampled (1 in 64 as `rprof` does);
   counts can be exact.
3. **Aggregate in memory, never per frame to a file.** A ring buffer of the last N frames dumped on
   demand gives hitch context at no I/O cost. Only the 5 s / 120 frame summaries go to the log.
4. **Distributions and top-N, not only means.** Histograms (log2 buckets) and the worst offenders with
   their identity (pass, actor, shader, texture, file) are what lead to a fix.
5. **Every number must be attributable and checkable.** Sum of parts against the total; draws counted
   in two places must agree; GPU busy + idle against the sampled wall time.
6. **One switch per level of detail**, off by default: always-on counters, then a Dev-tab profile
   switch, then an on-demand trace.
7. **Measure the observer.** A/B the profiler on/off on the same scene and keep the overhead below the
   noise of the thing being measured.

## 4. Proposed additions

Each group lists the metrics, what optimization they enable, the cost, and a priority (P0 = do first,
P1 = next, P2 = when a question needs it).

### 4.1 Attribution: pass and actor tags (P0)

The single highest-value change. Add a small `OP_PROFILE_TAG` command (or reuse the existing mark
mechanism that `OP_HUD_MARK` / `OP_LAYOUT_ROOT` already use) carrying an enum:

`shadow near / middle / actor / far`, `main scene`, `post (bloom, AO, blur, FXAA, shadow mask)`, `HUD/UI`,
`GamePad`, `present`, `settings overlay`.

Emit it at the pass boundaries we already hook: `hook_02736C10` (shadow), `dScnPly_Draw`/`025AF8A0`,
the J3D/hud marks, the present pass, the overlay. The render thread keeps the current tag and every
counter below adds into `counter[tag]`.

- **Enables:** splitting base shape, shading, GPU time, draws, bytes and barriers by pass; answering
  "the shadow cascades are 35 % of GPU time but only 10 % of CPU draws" with one report; attributing any
  future metric automatically.
- **Cost:** one command per pass (tens per frame), one enum copy per counted event.
- **Second step (P1): a model/actor tag on draws**, at least sampled or only for the top-N slow draws.
  `fpcM_Draw` and the J3D model hooks can name the actor/profile being drawn. This is what turns
  "6,900 draws" into "2,100 of them are grass from three actors".
- **Payoff:** per-actor LOD, culling, model cache and batching decisions.

### 4.2 Draw, geometry and state counters (P0)

Per frame and per pass tag, exact counters (no clocks):

| Metric | Why / what it enables |
|---|---|
| draws, instanced draws, instances | batching, instancing |
| triangles, vertices, index bytes processed | LOD, culling, index format choices |
| primitive types, index formats | conversion paths, strip vs list |
| pipeline binds, descriptor binds, texture binds, UBO binds | state-change cost, cache sizes, state sorting |
| render-target changes, render passes | pass merging, tiling |
| barriers by type and reason | the spike doc's 11 Full barriers; pipeline drains |
| clears, copies, scans, invalidations (counts and bytes) | redundant work |
| submits, draws per submit | batch size tuning |
| draws per pipeline / per render target / run length | batching efficiency |
| rasterized-pixel estimate: `sum(scissor area)` per pass | an upper bound on fill work; overdraw when compared with target pixels |
| render-target bytes touched per pass | bandwidth estimate |

- **Cost:** a handful of increments per draw. At ~7,000 draws and ~10 counters that is ~70k increments
  a frame, on the order of 0.05-0.15 ms on the Tegra cores; keep them in the existing draw path where
  the data is already in registers, and consider counting every draw but timing sampled.
- **Payoff:** every batching, culling and state-cache decision becomes measurable.

### 4.3 Distributions and top offenders (P0)

Means hide the tail. Add log2 histograms and top-N lists per window:

- Draw cost (sampled, µs): histogram and the 8 slowest draws with pass tag, VS/PS address, primitive,
  count, index type.
- Index conversion output bytes per draw: histogram; top consumers.
- Texture upload bytes/ms per texture: histogram; top 8 with address/format/size.
- Shader lookup/translation ms per program: top 8 with program hash and draws.
- GPU pass ms per pass label: full sorted list, not only the top 10 (already in `GpuPasses::totals`,
  only the report truncates).
- Frame time: the existing percentiles, plus a histogram.
- Hitch context: see 4.9.

- **Cost:** cheap (a bucket index and a small fixed top-N array per window).
- **Payoff:** finds the 1 % of draws that cost 30 % of the time.

### 4.4 GPU time and bandwidth (P0/P1)

Already available: per-pass timestamps every 30th frame, GPU idle at frame start, present/fence/acquire
CPU waits.

Add:

- **Pass tag + draws + CPU time of the same pass** next to each GPU pass, so GPU-bound and CPU-bound
  passes are separated. (The pass tag from 4.1 gives the first two for free.)
- **GPU busy, idle and "behind" per window** in the `[fprof]` line (busy and idle exist; behind exists in
  `[dk]`).
- **A no-mid-frame-submit test mode** for sampled frames (the spike doc's M1): record the frame fully,
  submit once, so pass times exclude CPU starvation. Off by default, test frames only.
- **Bandwidth estimate**: render-target bytes written/read per pass (from target size/format and
  draws), texture bytes read (upper bound from sampled units and draw area), plus the already known
  upload/write-back/scan bytes. Report as MiB/frame by direction and a total against ~21 GB/s.
- **Optional deeper counters**: Maxwell exposes performance counters in principle, but whether
  deko3d/homebrew can read them is an open question (section 10). Do not promise them.

- **Payoff:** decides whether to optimize fill, per-draw CPU, bandwidth or sync; validates GPU
  optimizations such as depth compression, tiled cache and zcull A/Bs.

### 4.5 Waits, pacing and threads (P1)

- **Split `game wait` by site** (flip, DrawDone, CopySurface, savestate, vsync) in `[fprof]`, not only
  in the opt-in `[gx2] render_sync` line.
- **Flip interval histogram and holds/drops** in the periodic line: how many frames waited for the
  display, how many in-between frames were planned/dropped, how often the step schedule restarted.
- **Per-thread occupancy**: for the game main, render, GPU worker, copy, loader, audio and Miiverse
  threads: runnable vs blocked ms/frame, core, migrations. `[sched]` already has the data behind
  `WWHD_SCHED_STATS=2`; make a compact always-available summary.
- **Queue depth and wake counts** for the GX2 command queue and the message queues (full waits matter).
- **Present deadline**: due vs issued vs on-screen (display timing on Android exists; the Switch has
  `present_due` holds).

- **Payoff:** tells whether a frame is late because of the game thread, the render thread, the GPU or
  the display, and whether a thread is being descheduled (a common cause on shared cores).

### 4.6 Shaders and pipelines (P1)

- Variants created/reused per frame, translations, cache hits by kind, compiles queued/done, pending
  waits (ms), draws skipped or waiting, per-program top-N by ms and draws.
- Pipeline recipes built, hit, queued, and the wait for a pipeline before a draw.
- The shadow-pass pixel shader split (the spike doc found 3,246 of 3,670 shadow draws keep the full PS
  because of alpha test): count shadow draws by shader kind (empty depth-only vs full) with the pass tag.

- **Payoff:** narrow shader keys, choose what to precompile/background compile, find the draws that
  stall on compiles, and see whether shadow casters are pixel-bound.

### 4.7 Asset loading and streaming (P1)

- Per load request: name, archive/pack, bytes, ms by phase (I/O read, decompress/copy, heap alloc,
  wait for the load task), queue depth at request and at completion. Top-N by ms and bytes.
- File reads by file: calls, bytes, ms (the I/O is already counted globally in `[dk]`).
- Texture uploads: bytes and ms per texture, re-uploads of the same texture (churn), evictions.
- Stream slice usage: bytes/frame, full events, draws skipped because it was full; command memory.
- Where a stage load's time goes: total ms per stage change, split into file, load task, wait, and
  first-draw stall.

- **Payoff:** shorter stage loads, fewer hitches, better caching and async priorities.

### 4.8 Memory and caches (P1/P2)

- One `[mem]` summary of bytes moved per frame: guest→GPU uploads, GPU→guest write-backs, scan copies,
  estimated render-target traffic, texture reads; plus heap/image/shader-code/stream/command use.
- Texture cache: entries, hits/misses, evictions, hashed bytes, write-watch faults per frame.
- Guest page faults / write-watch stamped pages (some counter exists in the texture line).
- Buffer cache / descriptor usage and churn.

- **Payoff:** memory-driven stutters, eviction tuning, upload reduction.

### 4.9 The hitch black box (P0)

A fixed-size ring buffer of the last ~600 frames, ~100-200 bytes each:

```
frame, wall ns, pass counts, logic/main/render/gpu/wait ms, draws, uploads, bytes,
per-pass-tag ms (8-16 buckets), top pass tag, resolution, stream/command use, in-between flag
```

Dump it on demand (debug server `perf dump`, Dev tab button) or automatically when a hitch over a
threshold is seen, together with the existing `[hitch]` line and the thread sampler's hitch mode. No
per-frame file writes.

- **Payoff:** answers "what happened in the 300 frames before the 80 ms frame" without a trace
  running all the time.
- **Cost:** a memcpy of one record per frame; negligible.

### 4.10 Validation and self-checks (P0)

Build the checks into the report from the start:

- `logic` parts sum to the pass total (self + children);
- render parts (base + shading + other + present + waits) against the render-thread busy time;
- GPU pass sum + GPU idle against the sampled frame interval;
- draws counted at GX2, executed by the renderer and drawn by the GPU report agree within known skips;
- uploaded bytes by kind against stream bytes;
- profiler on vs off on the same scene (observer effect).

A `[fprof check]` line with the deltas, logged with the report, makes a wrong number visible instead of
silently misleading an optimization decision.

## 5. Metric catalog at a glance

| Metric group | Priority | Cost | Optimization it unlocks |
|---|---|---|---|
| Pass tag | P0 | tiny | attribution of everything else |
| Draws/instances/triangles/vertices per pass | P0 | small | batching, LOD, culling |
| State changes (pipeline/descriptor/texture/UBO/RT/barrier) | P0 | small | state cache and batching |
| Draw-size and draw-cost histograms + top-N | P0 | small | find the tail |
| Hitch ring buffer | P0 | tiny | root-cause stutters |
| Validation lines | P0 | tiny | trust the data |
| GPU pass correlation + no-submit test mode | P1 | small | fill vs per-draw vs starvation |
| Waits split + flip/hold/drop stats | P1 | small | CPU vs GPU vs display limit |
| Per-thread occupancy summary | P1 | small | descheduling diagnosis |
| Shader/pipeline waits and top programs | P1 | small | shader key/precompile work |
| Asset load per request + texture churn | P1 | medium | stage loads, caching |
| Bandwidth estimate | P2 | medium | memory-bound decisions |
| Actor tag on draws | P1 | medium | per-actor optimization |
| Hardware GPU counters | P2 | unknown | ALU/tex/bandwidth detail |

## 6. Reporting format and tooling

Keep the human lines (`[fprof]`, `[dk]`, `[main]`) as they are. Add a stable machine-readable form
behind a switch (`WWHD_STATS_KV=1`) or as a debug-server reply, one `key=value` per field:

```
win=120 frames=120 fps=30.1
main.logic_ms=14.20 main.logic_self_ms=5.10 main.physics_ms=6.30 main.shadow_pass_ms=2.40 main.wait_ms=2.80
render.base_ms=2.10 render.shading_ms=3.30 render.other_ms=0.90 render.present_ms=2.20 render.wait_ms=3.10
gpu.busy_ms=12.60 gpu.idle_ms=1.10
pass.shadow_near.draws=410 pass.shadow_near.gpu_ms=4.2 ...
```

Conventions: `area.metric[_unit]`, units in the key (`_ms`, `_us`, `_pct`, `_kib`, `_count`), pass
tags as a suffix, no spaces in values. Then `tools/switch/perf_test.py` and `tools/bench/run_bench.py`
can parse fields by name instead of regexes, and new metrics need no tool change on the reading side.

Debug server commands that would make this usable without a PC-side rebuild:

- `profile [s]` (exists: stack samples)
- `perf dump` (the ring buffer)
- `perf tag <name>` / `perf stats` (current window, machine-readable)
- `bench rec N` (exists)

## 7. Overhead budget and measurement hygiene

| Tier | What | Target cost | Default |
|---|---|---|---|
| 0 | counters + ring buffer + pass tags | < 0.1 ms a frame | always on |
| 1 | `fprof` scopes + sampled timers | < 0.5 ms a frame | Dev tab switch |
| 2 | per-pass GPU timestamps | every 30th frame only | on (existing) |
| 3 | traces (stutter, drawoff, census, stack samples) | seconds of data, on demand | off |

Rules: no clock read per draw in a shipping path; per-draw timing stays 1 in 64 or coarser; every
counter lives where its data already is; every new line is one line per window, never per frame; the
ring buffer is the only per-frame storage and it is fixed size.

At the end of a measurement session, A/B the profiler on and off in the same scene and report the
difference next to the numbers.

## 8. Suggested milestones

- **M1 - attribution and volumes (P0).** Pass tag, draw/geometry/state counters, histograms/top-N,
  hitch ring buffer, validation line. This alone makes the existing GPU and CPU numbers attributable.
- **M2 - waits and pipelines (P1).** Wait split, flip/hold/drop summary, per-thread occupancy,
  shader/pipeline stalls, shadow shader-kind split.
- **M3 - assets and bandwidth (P1/P2).** Per-request load breakdown, texture churn, bandwidth estimate,
  actor tags on draws, then the hardware-counter question.

Each milestone should end with a short A/B: profiler off vs on (overhead), and one real optimization
chosen from the new data (does the metric lead to the expected gain?).

## 9. How this connects to the existing optimization research

`docs/gpu-optimizations-spike.md` lists the open GPU questions; the proposals above answer them
directly:

- *M1 "measure the true GPU time first"*: GPU pass timestamps exist; add the pass tag, the same pass's
  CPU time, and the no-mid-frame-submit sampled mode (4.4).
- *The 11 Full barriers a frame*: barrier counters by reason exist in `[dk] GPU sync`; put them in the
  standard line with the pass tag (4.2).
- *3,246 shadow draws keep their full pixel shader*: count shadow draws by shader kind and pass tag
  (4.6).
- *zcull dropped 12, kept 12 binds*: already counted; attribute by pass (4.1).
- *GPU pass times include CPU starvation*: separate GPU idle and CPU-to-first-pass time per pass (4.4).
- *Which view is limited by which thread*: waits split + per-thread occupancy + GPU busy/idle (4.5).

## 10. Open questions

- Can deko3d expose Maxwell performance counters (samples, primitives, ALU/tex cycles) on homebrew, or
  only timestamps? If not, the GPU side stays time-and-volume based.
- How expensive is an always-on counter set on the Tegra cores? Needs the A/B in 7.
- Can actor identity be carried to the render thread cheaply enough to tag every draw, or only sampled
  / only the top-N?
- Which pass boundaries in the game's code are stable enough to tag without touching the decompilation?
  (The port's hooks at `02736C10`, `dScnPly_Draw`, the HUD marks and the present pass are the candidates.)
- Do we want per-pass GPU timestamps on every pass of a sampled frame (they serialize) or only the
  coarse frame start/end plus the existing per-pass marks?
- Is the display/acquire path or the GPU the real present limit? Display timing exists on Android; the
  Switch needs the present-due/hold records in one line.

## 11. Where each piece would live

- Pass tag: `gx2/gx2_cmd.h` (op), emitters at the pass hooks (`interp_fx.cpp`, `aspect.cpp`,
  `native_pass.h`, `gfx/deko/backend.cpp`), current tag in `gx2_core.cpp` / `gfx/deko`.
- Counters: `Renderer::Perf` (`gfx/deko/dk.h`), `draw_impl` (`draw.cpp`), `surfaces.cpp`, `gpu_sync.cpp`,
  `native_draw.cpp`.
- GPU parts: `GpuPasses` (`backend.cpp`).
- Waits: `render_sync`, `GX2WaitForVsync` (`gx2_core.cpp`), `memory.cpp`.
- Frame parts and report: `frame_profile.{h,cpp}`.
- Ring buffer: `frame_profile.cpp` plus a debug-server command in `platform/debug_switch.cpp`.
- Machine-readable output: `frame_profile.cpp` (format), `platform/debug_switch.cpp` (command),
  `tools/switch/perf_test.py`, `tools/bench/run_bench.py` (consumers).
- Asset/load detail: `resmgr_sync.cpp`, `hle/fs.cpp`, `gfx/deko/surfaces.cpp`.
- Shader detail: `gfx/deko/shaders_dk.cpp`, `ShaderStats`.
