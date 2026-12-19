# Xboss0 30 fps: saved bench run and per-core analysis (2026-12-19, 22:26)

Saved so the measurement does not need rerunning. Raw recording:
`build/wl/diag_xboss-scene.txt` (1800 frames, 60.5 s); session log:
`build/wl/diag_xboss_session.log`; harness `tools/switch/wl_rec.py diag_xboss 1800`.

## How the recording was reached

- Build: `build/wl/xboss_opt6_safe.nro` (known-good opt6 tree, uncommitted docs only).
- State: loaded `sdmc:/switch/wwhd/bench/xboss0_a.wwstate` (Xboss0, `time 150.00`, control
  1800/1800, all 1800 frames valid). `control 1` throughout.
- **Diagnostic settings were active** (temporary `[dev]` lines, now removed from the SD
  settings file): `WWHD_SYNC_STATS=1`, `WWHD_LOG_FLIP_PACING=1`, `WWHD_SCHED_STATS=2`,
  `WWHD_LOG_SLOW_SWAP=40`. They add ~0.7-1.2 ms to main/render, so exclude this run's
  absolute means from A/B comparisons; the **per-draw/phase correlation and core loads
  are the signal**.

## Result

| metric | mean | p50 | p95 | max |
|---|---:|---:|---:|---:|
| dt (render present interval) | 33541 us | 33366 | 36644 | 42533 |
| render active | 26642 us | 25977 | 30930 | 36826 |
| main CPU ticks | 27537 us | 26909 | 32200 | 35158 |
| GPU active (sampled n=60) | 26046 us | 25511 | - | 32482 |

- Frames: 29.73 fps over the run, 4544 draws mean (min 4413, max 5243), passes 1.0.
- Present intervals >34.5 ms: **389 of 1800 (21.6%)**; >40 ms: 9.
- One-second windows: median 30.00, p5 28.75, min 28.4 fps.
- `[gx2 flips]` over 300-frame windows (actual flip-notice intervals): alternating
  periods of `30.0 flips/s, p95 33.34 ms, 0 >34 ms` and `29.6-29.7 flips/s, p95
  36.2-36.6 ms, 50-62 of 300 >34 ms`. This is periodic, tied to boss phases, not random.

## Draw-count phases (the cause of the dips)

| draws/frame bucket | frames | late >34.5 ms | dt mean | main mean / p95 | render mean / p95 |
|---|---:|---:|---:|---:|---:|
| < 4600 | 1434 | 227 (15.8%) | 33.3 ms | 26.7 / 28.1 ms | 25.9 / 27.2 ms |
| 4600-4800 | 131 | 18 (13.7%) | 33.2 ms | 29.0 / 30.4 ms | 27.9 / 29.6 ms |
| 4800-5000 | 82 | 18 (22.0%) | 33.7 ms | 30.4 / 31.9 ms | 29.4 / 31.2 ms |
| **5000+ (boss burst)** | **153** | **126 (82.4%)** | **35.7 ms** | **32.4 / 34.2 ms** | **31.1 / 33.1 ms** |

The extra ~700-800 JPA/magma draws in burst frames cost ~5.7 ms main and ~5.2 ms
render (about 7.5-8 us per extra draw on each core). In the 5000+ bucket the **main
thread alone averages 32.4 ms and its p95 (34.2 ms) is over the 33.33 ms budget**, and
the render thread averages 31.1 ms with p95 33.1 ms; both miss the vsync deadline.
Rare heavy tail frames also show GPU active up to 32.5 ms.

Per-300-frame windows (diag run):
- 0-299: 29.7 fps, 67 late, draws 4659 max 5243, main p95 32.6, render p95 31.2
- 300-599: 29.6 fps, 86 late, draws 4641 max 5240, main p95 33.1, render p95 31.6
- 600-899: 30.0 fps, 50 late, draws 4482 max 4773, main p95 28.8, render p95 28.0
- 900-1199: 29.6 fps, 92 late, draws 4624 max 5236, main p95 33.4, render p95 31.8
- 1200-1499: 30.0 fps, 45 late, draws 4419 max 4424, main p95 27.8, render p95 26.8
- 1500-1799: 30.0 fps, 49 late, draws 4442 max 4761, main p95 29.3, render p95 28.0

## Core load (which cores struggle and what to do)

From the `[cpu] cores busy` and `[sched]` lines in this run (5 s windows):

| host core | busy in Xboss0 | main occupants | verdict |
|---|---:|---|---|
| **core 0** | 52-59% (23% early load) | `update_ubo` 17-20% cpu, `WorkerMgr/Worker2` 15%, JAS/audio 8-10%, ResMgr/shader helpers | **~40-45% idle: the offload target** |
| **core 1** | 80-88% average; 5000+ bucket main CPU 32.4 ms = ~97% of the 33.33 ms frame | game main thread alone (pinned) | **primary wall in bursts** |
| **core 2** | 80-88% average; 5000+ bucket render active 31.1 ms = ~93% of frame | GX2 render thread alone (pinned) | **co-limit in bursts** |

Main thread waits measured at the same time: `GX2DrawDone` 60 calls/s x 1.10-1.29 ms
(~2.2-2.6 ms/frame), `GX2WaitForVsync` + worker drains make up the rest of main's
non-CPU ~20%. Render thread on slow frames (opt6 hitch profile): 18.9% of samples were
still waiting for main commands; its active costs were `apply_regs_now` 3.73 ms/frame,
`draw_impl` 3.28, `pack_uniforms_cached` 2.87, `bind_vertex_streams` 1.28, `execute`
1.23, `svcStoreProcessDataCache` 1.18 (plus range sort), `memmove` 1.07,
`submitted_uniform_block_held` 0.95, `prepare_stage` 0.81, `alu_continue` 0.72,
`program_hash_entry/at` 1.10.

Consequences for the fix:
1. Do **not** move more work onto core 2 (e.g. the earlier off-thread cache-clean
   helper was reverted; keep D2' as is unless it can be moved safely to core 0).
2. The burst fix must cut **both** core 1 (main) and core 2 (render), because each is
   individually at/over the 33.33 ms budget in 5000+ frames.
3. Move offloadable main/render work to **core 0** only where ordering is provable.
4. Prioritize the **shared JPA particle burst path** (extra 700-800 draws/frame), which
   is the reason both cores jump ~5-6 ms together, then the remaining main/runtime
   items (snapshot copy, emit/staging, JPA visitors, Magma/model/layout) and render
   per-draw costs (`apply_regs_now`, `pack_uniforms_cached`, `draw_impl`, uniform
   block lookup, cache-clean on render).

## Console state when this was saved

The SD `settings.ini` was restored to `build/settings_before_jpa.ini` after the run.
The running process still has the diagnostic env until the next `reload`/deploy.
The game is at Xboss0 (portable state `xboss0_a`), control 1. The previous saved
opt6 baseline recording is `build/wl/opt6b_xboss0-scene.txt` and the no-burst run is
`build/wl/opt6_xboss0-scene.txt`.
