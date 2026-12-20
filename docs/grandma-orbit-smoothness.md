# Grandma-house camera orbit: smoothness findings and fix

Date: 2026-12-19 (updated 2026-12-20).

> **Update 2026-12-20:** the orbit bench, present pacing, runtime optimisations and
> current verified limits are in [grandma-orbit-hitches.md](grandma-orbit-hitches.md).
> The 2026-12-19 notes below are the baseline history; the latest build still has
> dense-heading frames above 33.33 ms, and the 2026-12-20 `emitregs` experiment crashed
> the console and is reverted (see the hitch doc for current console/build state).

Spot: Outside grandma house (save), non-PGO EU build, stock clocks
(CPU 1020 MHz / GPU 384 MHz / memory 1331 MHz), Default shadows / filtering 0,
no settings or quality changes.

## Symptom

Rotating the camera continuously around Link makes the frame rate wobble around
29-31 fps with small hitches. The large 200-740 ms hitches seen in the 60 s log
were an artifact of the old profiler, not gameplay.

## What the data showed

### The big hitches were the profiler

Every large `[hitch]` frame in the 60 s capture fell inside the profile window and
had its time in `submits` / `nvIoctl2`, not draw work. The sampler was flushing
samples to the SD card every 1 s or 2000 samples:

- 60 s run: 118,188 samples total, only ~16,884 rounds/thread (~17 s of 1 ms samples)
  because the sampler spent most of the wall time blocked in SD writes.
- After moving flushing to the end of the run: 30 s run produced 197,645 samples
  (28,226 rounds/thread) with 0 failed and no hitches during the run.

### The real limiter is the 33.33 ms deadline

- Static dense view (`bench rec 300`, 7101-7147 draws): main thread median
  **32.64 ms**, p95 **33.44 ms**; render thread median **24.44 ms**, p95
  **25.27 ms**; frame time median **33.43 ms**, p95 **34.52 ms** (> 33.33 ms).
- After Phase 1 lighting/aspect fixes, the earlier dense-view `scene_bench2`
  samples were at 29.75-30.00 fps (main ~31.7-32.7 ms depending on run).
- During camera orbit the visible set changes: draw count swings from ~1200 at
  light headings through ~3000 average to ~7500 at the dense-grass heading.
- Render thread cost scales with draws (~3.9-4.6 us/draw); main-thread
  collision / grass / sea / cloud / animation / culling work varies with the
  visible content too.
- The frame is paced with hardware swap interval 2. A frame that misses 33.33 ms
  is held for 3 refreshes (~50 ms), which is the visible micro-hitch. When the
  camera sweeps through the dense-grass heading, both threads approach the
  deadline and frames slip; lighter headings fit.
- The main thread also blocks ~0.66 ms/frame in `render_sync` at `GX2DrawDone`
  waiting for the render thread to catch up (1.98% of the orbit profile).

### Not the cause

- **Streaming / asset loading**: `files` stays ~1 per 5 s (3-16 ms), uploads 0,
  shader translations/compiles 0, surface count 278 constant, image heap constant,
  evicted textures constant.
- **Memory flushing**: `svcStoreProcessDataCache` is constant per-frame overhead
  (2.39-2.49% main, 2.64-2.85% update_ubo) and was lower during orbit than in the
  static dense profile. Earlier same-thread batching/offload experiments were
  absorbed by worker waits and were not retried.

## Implemented fix

Low-risk runtime hot-path reductions (no visual or behavioral change):

- `runtime/src/platform/switch_cache.cpp`
  - `flush_deferred()` handles a single pending NoSync range without sorting,
    swapping or allocating; multi-range sorting is in place and the vector keeps
    its capacity instead of being destroyed every drain.
- `runtime/src/gx2/submitted_uniforms.h`
  - `radix_sort_by_addr()` skips bytes that are identical in all addresses
    (uniform blocks are aligned; the high byte is usually constant) and copies
    back from the scratch buffer only when an odd number of passes ran.
  - `Snapshot::build()` accepts already-deduped ranges from
    `DisplayListIndex::blocks()` and skips the redundant dedupe pass.
  - Added a 200-range radix-sort test in `runtime/tools/submitted_uniforms_test.cpp`.
- `runtime/src/gx2/gx2_core.cpp`
  - `start_render_thread()` uses an atomic fast path instead of `std::call_once`
    on every GX2 command; snapshot build passes the pre-deduped flag.

## Profiler and test tooling

### Profiler flush parameter

`profile [seconds] [flush_seconds]`:

- Default (`flush_seconds` omitted) keeps the old behavior: flush every 1 s or
  2000 samples.
- A custom flush interval buffers serialized samples in memory and writes at that
  interval; `flush_seconds >= seconds` therefore writes once at the end.
- `scene_bench3.py` uses `profile 30 30` to capture a full 30 s orbit without
  SD-card stalls during movement.

### `tools/switch/scene_bench3.py`

Combines the `scene_bench2` Outside-grandma-house entry recipe with `scene_bench`
camera movement:

1. reload and run the Quest Log/save recipe (plus shader drain and settle);
2. start profiling for 30 s with a single end flush;
3. hold right stick `(0.5, 0)` for 30 s while sampling the `[dk]` reports;
4. release, wait for the final flush, download the samples to
   `build/bench3_orbit.samples`. By default it now loads the proper outside-grandma-house spot from
   `tools/switch/perf_states/grandma.wwstate` (portable state); `--recipe` keeps the old file-select
   recipe behaviour. Later updates (2026-12-20): default orbit is 20 s at full right-stick tilt `1.0`,
   probes no log during movement, and flushes after release (see
   [grandma-orbit-hitches.md](grandma-orbit-hitches.md)).

Options: `--seconds`, `--flush-seconds`, `--no-reload`, `--settle`, `--stick-x`,
`--stick-y`, `--samples`.

## Verification (2026-12-19, final build deployed)

- `submitted_uniforms_test`: passed (host MSVC build).
- `scene_bench3.py` orbit, final build:
  - 30.00 fps median at 3004 draws
  - render busy 476 ms/s (CPU 457 ms/s)
  - GPU active 19.8 ms/frame (59.5%)
  - 6 reports: 30.1, 30.0, 29.9, 30.1, 30.0, 30.0
  - profile: 197,645 samples, 0 failed, no hitches during camera movement
- Profile counter comparison (indicative; orbit paths differed slightly):
  - worker2: `radix_sort` 0.52% -> 0.46%, `dedupe` 0.10% -> 0.07%,
    `flush_deferred` 0.67% -> 0.63%, `__aarch64_read_tp` 0.45% -> 0.34%
  - game: `emit` 1.45% -> 1.27%, `flush_deferred` 0.59% -> 0.48%,
    `__aarch64_read_tp` 0.34% -> 0.31%

## Remaining headroom

The dense-grass heading is still close to the 33.3 ms budget; this pass reduces
constant runtime overhead and removes the profiler-induced stalls, but the next
real gains require the larger Phase 2/3 items in
[grandma-30fps-plan.md](grandma-30fps-plan.md): emit/submission/worker-drain work,
collision descent census/cache, and render-thread draw-count work (same-state draw
runs / shadow-pass draw cost).
