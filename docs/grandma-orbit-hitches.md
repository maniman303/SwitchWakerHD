# Grandma-house orbit hitches: task, evidence and fix

Date: 2026-12-20. Build: non-PGO EU, stock clocks (CPU 1020 / GPU 384 / memory 1331 MHz),
player defaults untouched (`settings.ini` unchanged), never edit `decomp/` or submodules.

## Task and goal

Goal: make `tools/switch/scene_bench3.py` report a stable **30.0 fps through the whole
camera orbit** (20 s default), loading `tools/switch/perf_states/grandma.wwstate`
(outside grandma's house), with the thread profiler recording the orbit and flushing
after the camera is released.

Current state (2026-12-20, second pass): the harness is fixed and frame pacing is
runtime-enforced, but the dense-grass headings (7,000-7,500 draws) still exceed
the 33.33 ms budget by ~0.5-1 ms. Best verified run (`build/wl/xboss_shadow_pack.nro`):
600 frames / 20.017 s = 29.975 fps, frame dt median 33.34 / p95 33.53 / max
34.77 ms; 200 x 0.1 s bins min 29.46 / median 30.00 / max 30.03 fps, 2 bins below
29.5. Dense bins averaged 29.89 fps (main 31.02 ms, render 25.77 ms). Later runs
with `lookup_text` (`shadow_pack3`) and the reverted `fastkind` experiment showed
run-to-run variance plus dense dips (min 28.54-28.56 fps, p95 34.12-34.21 ms).
The last deployed `emitregs` experiment crashed the console during the orbit and
is reverted; the current tree (shadow + pack + lighting cache + lookup_text +
audit fixes) builds cleanly but has not been re-deployed/verified because the
console debug server stopped answering. See "Second pass" below for details.

## Useful tools and files

- `tools/switch/scene_bench3.py` — orbit bench: reload, boot to gameplay, `bench load
  grandma`, wait arrival/control, shader drain, settle, `profile <profile_s> <flush_s>`
  with a 1 s tail after the orbit and flush after that, hold right stick 1.0, record every
  frame with `bench rec` (no console log/status polling during the orbit), write the
  0.1 s CSV, release, download the profile.
  - `--no-reload` reuses the running game; `--state NAME` picks
    `tools/switch/perf_states/NAME.wwstate`; `--stick-x` defaults to 1.0 (right
    stick fully tilted, the owner's manual orbit) and `--seconds` defaults to
    20. The orbit samples no console log during movement; `[dk]` reports come
    from one `logtext` fetch after camera release.
- `tools/switch/perf_test.py` – `Console.status()` (`bench status`), `boot_to_gameplay`,
  `ensure_states`.
- `tools/switch/scene_bench2.py` – `sample`, `parse_log`, `report` helpers (the `[dk]`
  fps line is a 5 s report); `read_log` calls `wwhd_debug.py lastlog` every poll.
- `tools/switch/wwhd_debug.py` – debug server client (`raw logtext`, `raw profile`,
  `raw stick`, `lastlog`, `get`, `put`, `reload`, `ping`).
- `tools/switch/main_profile.py` – report from `*.samples` using the matching
  `build/switch-dk/wwhd.elf`:
  `python tools/switch/main_profile.py FILE --elf build/switch-dk/wwhd.elf --thread game --top 35`
  (threads: `game`, `render`, `worker1`, `worker2`, `worker3`, `worker4`, `update_ubo`).
- `tools/bench/thread_profile.py` – host/profile reports (not used for Switch sampler).
- Console debug server: `192.168.100.18:6543` (`build/switch_host.txt`), FTP `:5000`
  (`switch`/`switch`).
- Latest captured profile: `build/bench3_orbit.samples` (21 s full-tilt run,
  2026-12-20 03:10:03, 138,901 samples, 0 failed), copy
  `build/prof/grandma_orbit_fulltilt_21s.samples`; reports
  `build/prof/grandma_orbit_fulltilt_21s_{game,render,worker2}.txt`. Earlier
  half-tilt profile: `grandma_orbit_fixed_21s.samples` and
  `grandma_orbit_quiet_21s.samples` (the latter after removing log polling).
- Latest orbit log: `build/wl/scene_bench3_fulltilt.log` (script stdout) and
  `build/wl/fulltilt_orbit_session.log` (console `logtext` snapshot); previous
  half-tilt logs `build/wl/scene_bench3_20s_fixed.log`,
  `build/wl/orbit_fixed_session.log`, `build/wl/quiet_orbit_session.log`.
- Hitch profiler (built in, documented in `docs/hitch-profiler-plan.md`): create
  `sdmc:/switch/wwhd/logs/hitch_profile.flag` (empty = frames over 40 ms threshold,
  or a number in ms), restart the game so frame 120 arms it; slow frames write
  `logs/hitch_<n>.samples`; report with
  `main_profile.py hitch_<n>.samples --hitches --thread all --elf build/switch-dk/wwhd.elf`.
  Remove the flag afterwards.
- Earlier evidence: `docs/grandma-orbit-smoothness.md` (30 s orbit, profiler flush
  finding), `docs/grandma-30fps-plan.md`, `docs/30fps-demanding-scene.md`,
  `docs/recomp-optimization-opportunities.md`, `docs/core1-wait-plan.md`,
  `docs/findings-30fps.md`, `docs/hitch-profiler-plan.md`.

## Evidence so far

### Newest 21 s profile (20 s orbit + 1 s tail, `grandma_orbit_fixed_21s.samples`)

- Thread stats: 19,796 samples per thread, 0 failed; pause 7.7 us/sample (worst 248 us).
- Game (main): 61.6% recompiled game code / 38.4% runtime and libraries. Top self:
  `svcSleepThread` 17.02%, `svcWaitProcessWideKeyAtomic` 4.20%,
  `drainWorkerQueues` 1.95%, `GroundCrossGrpRp` 1.70%, `gx2::emit` 1.49%,
  `call_display_list` 1.21%, `LayoutPane::updateMatrix` 1.19%, `wave_move` 1.07%,
  `ModelBinding_build` 1.02%, `drawVrkumo` 0.96%, `daSea_packet_c::execute` 0.93%,
  `JPADrawExecStripeCross` 0.91%, `hook_02562F5C` 0.83%, `ShapePacket::submitShape`
  0.82%, `WallCorrectGrpRp` 0.82%, `GroundCrossRp` 0.77%, `hook_02555E5C` 0.75%.
- Render: `svcWaitProcessWideKeyAtomic` 49.81% (idle waiting), `pack_uniforms_cached`
  5.59%, `draw_impl` 5.51%, `apply_regs_now` 4.82%+1.69%, `memmove` 2.88%,
  `gx2::execute` 2.59%, `svcStoreProcessDataCache` 1.87%, `svcSendSyncRequest` 1.66%.
- Worker2: 83.25% wait, `gx2::emit` 2.58%, `submitShape` 2.07%, `radix_sort_by_addr`
  0.44%, `bind_texture_sampler` 0.38%. Worker1 99.79% wait, update_ubo 92% wait.
- Core busy during orbit (console `[cpu]` lines): core 0 ~26%, core 1 (main) ~69-72%,
  core 2 (render) ~46-50%. During the static dense spot before orbit they were
  45 / 94 / 79%. Average orbit load is far below saturation; hitches are occasional
  5 s-window misses, not steady overload.

### Log around the orbit hitch

- `[profile] sampling 7 threads for 21 s` then `[hitch] frame 9674 took 69 ms:
  render 13 ms, 1666 draws (8 ms; 0 skipped), shaders 0.0 ms (0 DKSH loads);
  uploads 0 (0.2 ms), clears/copies/invalidates/scans 0.1 ms, submits 2 (0.1 ms),
  present 0.0 ms`. Only ~13 ms is attributed to the render thread/draw work; the
  remaining ~56 ms is main-thread/other time or waiting for the next 2-refresh
  present slot.
- Orbit reports from the fixed-flush run: `29.9, 29.8, 29.7, 30.0` (29.85 fps median,
  3077 draws, render busy 504 ms/s, GPU active 58.0% 19.3 ms/frame).
- Previous 20 s run (before flush fix) had a 261 ms `[hitch]` frame 1837 (render
  17 ms, 1651 draws, uploads 0, clears 0.3 ms, submit 0.4 ms). Both hitches occurred
  at a similar low draw count and not during any upload/shader/file load.

### Strong suspect in the harness: `lastlog` polling during the orbit

- `scene_bench3.py` samples `[dk]` reports via `scene_bench3.sample_orbit` →
  `scene_bench2.read_log(tmp)` → `wwhd_debug.lastlog`, which every second:
  1. connects and `ls`es `logs/`,
  2. tries `get` of the running session log file,
  3. falls back to `logtext` (running log is open for writing): server holds
     `g_logMu` and copies the entire 2 MiB log buffer into a string, then sends
     it over TCP.
- The console log shows clusters of `[debug] connection from 192.168.100.7` lines
  during the orbit, and the 69 ms hitch frame 9674 appears immediately after a
  cluster of debug connections ~2 s into the orbit; CPU/network/SD bursts from the
  harness can push a near-deadline frame past the 33.33 ms vsync slot.
- The sampler itself costs ~8 us per pause (~1% of each sampled thread); the
  `lastlog` poll costs a 2 MiB copy under `g_logMu`, network transfer, and file
  operations every second.

## Hypotheses to verify (avoid known dead ends)

1. Harness-induced hitches from `lastlog` polling (2 MiB `logtext` / `get`/`ls` per
   second) and/or profiler sampling overhead. Fix: stream only new log lines via
   the debug server's `log` stream (or another low-cost method) instead of polling
   `lastlog`; keep profile flush after camera release; verify a clean orbit.
2. A game-side main-thread spike at a particular camera heading (e.g. collision /
   visibility / asset one-off) causing a >33.33 ms frame. Verify with hitch profiler
   (`hitch_profile.flag`) if harness fix does not remove all slow frames.
3. Known rejected/avoid-repeat items from docs: same-thread flush batching/deferral,
   TLS pending-flag in `switch_cache`, per-group `GroundCrossGrpRp` hook, worker
   schedule tweaks, snapshot copy offload to render thread (D2/D3), DrawDone
   deferral, PGO/LTO/CR-locals/clock/GPU-profile/quality changes, render-thread
   micro-optimizations before main <33 ms, lighting/aspect hooks already in tree
   (don't blindly redo).

## Root cause found and fix

1. **Right-stick tilt was too low.** The bench held the right stick at `x = 0.5`
   (half tilt). The owner's manual orbit tilts it fully (`x = 1.0`). With the
   slow half-tilt sweep the camera dwells longer around the slower headings;
   a 20 s orbit reported `29.9, 29.8, 29.7, 30.0` and occasionally crossed the
   33.33 ms vsync deadline even though core averages were only ~70% (main) and
   ~50% (render). Changing the default to `--stick-x 1.0` gives a faster orbit
   and a clean 20 s run:
   - **30.00 fps, reports 30.0, 30.0, 30.0, 30.0** (3002 draws median,
     render busy 498 ms/s / CPU 480 ms/s, GPU active 58.0%, 19.4 ms/frame)
   - **no `[hitch]` lines** during the orbit; profile 138,901 samples, 0 failed
     (paused 7.4 us/sample, worst 306 us); core busy during orbit
     37–46 / 78–94 / 59–79%.
   - Profile saved to `build/prof/grandma_orbit_fulltilt_21s.samples`.
2. **Harness interference removed** (needed even for the half-tilt runs):
   - during the orbit `scene_bench3.py` no longer polls `lastlog` (which
     repeatedly copied/sent the 2 MiB log buffer under `g_logMu`); the `[dk]`
     reports are parsed from one `logtext` fetch after camera release.
   - profile duration is orbit + 1 s and the flush interval is after that, so
     the single end write happens after the camera is released.
   - the 69 ms and 261 ms logged hitches disappeared after removing the log
     polling and moving the flush (`scene_bench3_fulltilt.log` has no
     `[hitch]` lines in its orbit segment).

## First-pass status (2026-12-19)

- [x] Task/goal/tools written down.
- [x] Newest profile symbolized for all threads; cores and profile show no
      saturated core during the orbit (not a CPU-bound steady overload).
- [x] Orbit log hitches and core lines extracted; harness polling and flush
      placement fixed; profile samples kept.
- [x] Right-stick default set to full tilt `1.0`.
- [x] Full-tilt orbit verified stable at ~30.0 fps in the 5 s report, no
      `[hitch]` lines, profile recorded (138,901 samples, 0 failed).
- [x] Documented in this file. First pass made no runtime/recompiler or settings
      change; known rejected optimizations were not retried.

## Second pass (2026-12-20): pacing, runtime changes, remaining gap

### Harness and pacing

- `tools/switch/scene_bench3.py` now loads `tools/switch/perf_states/grandma.wwstate`
  by default, holds the right stick at full tilt `(1.0, 0)` for 20 s, records every
  frame with `bench rec 600`, bins them to a 0.1 s CSV (`--csv`, default
  `build/bench3_orbit_0.1s.csv`), and samples no log/status during movement.
  It profiles 21 s with a 22 s flush interval, so the single end write happens after
  camera release. `--recipe`, `--state`, `--seconds`, `--samples`, `--no-reload` remain.
- `runtime/src/gfx/deko/backend.cpp`: `pace_present()` holds the render present to a
  fixed `2 * 16.666667 ms` grid (sleep with bounded 0.25-1.5 ms spin wait, reset on a
  late frame), controlled by swap interval 2 / normal frame mode / no fast-forward.
  Pace wait is excluded from `presentNs`, `g_times.presentNs` and `fPresent`; bench's
  present timestamp is taken at the submit/present completion point.
- No `settings.ini` changes; player defaults remain untouched.

### Runtime changes kept in the tree

- `runtime/src/gx2/gx2_core.cpp`: sparse dirty-block shadow flush (256-word blocks,
  exact-shadow fast path, `gx2_ss_save` flush) preserving the old range-flush
  semantics for the draw-mutated `VGT_PRIMITIVE_TYPE`; `lookup_text()` used by
  `ppc_dispatch`/ijump/icall slow paths (`runtime/src/core.cpp`). Saved states now
  start with `g_shadowExact = false` (`gx2_ss_load`), because older saves can have an
  active context shadow that does not match the live register file.
- **Register-write cache removed entirely (2026-12-20).** The `set_regs_cached` /
  `t_reg_cache` / `invalidate_reg_cache` / `reg_cache_allowed` cache in
  `runtime/src/gx2/gx2_resources.cpp`, `gx2_fast.h` and `gx2_core.cpp` was dropped:
  it introduced too many issues — random hangs, pop-ins and broken textures (the
  same class of problem as the earlier inventory-menu glitch). Texture, sampler,
  border and fetch-shader setters now always call `set_regs`; no duplicate-write
  elision remains.
- `runtime/src/gfx/deko/shaders_dk.cpp`: 64-bit `put16` compare/store, grouped
  uniform pack removes the per-op `copy_op` filter, per-pack `g_ufStats.ops` batching.
- `runtime/src/hooks_lighting.cpp`, `runtime/src/gfx/gamepad_ui_state.cpp`: lighting
  addresses/GC/GD constants resolved once instead of scanning the address map per
  call.
- `runtime/src/savestate.cpp`: portable-state load guard rejects a pending load while
  `control_problem()` is non-empty (avoids the resource-phase scene-change assert).
- Audit fixes after the last runs: `hooks_lighting.cpp` had `kViewOffset =
  kViewOffset` (zero) instead of `GI(0x5FA4)`; fixed. The shadow block flush was
  made bit-identical to the old range copy (primitive type outside the written range
  is left as the old shadow value) and the unsafe same-context `set_context()` early
  return was removed.

### Verified runs (0.1 s CSV + profile)

| build | files | orbit fps | dt p95 / max ms | 0.1 s min / <29.5 bins | dense >6000 draws: fps / main / render |
|---|---:|---:|---:|---:|---:|
| `xboss_shadow_pack.nro` | `build/bench3_shadow_pack.csv`, `.samples` | 29.975 | 33.53 / 34.77 | 29.46 / 2 | 29.89 / 31.02 / 25.77 |
| `xboss_shadow_pack2.nro` (+ lookup_text + ALU branchless exp) | `build/bench3_shadow_pack2.csv`, `.samples` | 29.930 | 34.01 / 35.24 | 28.95 / 13 | 29.70 / 31.55 / 25.45 |
| `xboss_shadow_pack3.nro` (+ lookup_text, ALU reverted) | `build/bench3_shadow_pack3.csv`, `.samples` | 29.916 | 34.12 / 35.48 | 28.54 / 16 | 29.64 / 31.51 / 25.54 |
| `xboss_fastkind.nro` (reg fastkind table; reverted) | `build/bench3_fastkind.csv`, `.samples` | 29.911 | 34.21 / 35.61 | 28.56 / 17 | 29.60 / 31.72 / 25.56 |

Profiles confirm clocks `CPU 1020 / GPU 384 / memory 1331 MHz` in the session logs,
render thread ~3.5 us/draw at ~7,348 dense draws, light-const hook self dropped out of the
top list (`hook_02555E5C`; `hook_02562F5C` ~0.42-0.61%), and shadow flush memmove fell
from render top-list 2.89% to ~1.16%. The branchless ALU `apply_regs_now` experiment
regressed render `apply_regs_now` from ~6.77% to 8.13% and p95 from 33.53 to 34.01 ms;
it is reverted. The hardware `emitregs` experiment bypassed display-list recording for
register writes and crashed the console during the orbit; it is reverted.

### Current console state and next steps

- **2026-12-20 later:** the register-write cache was removed entirely (see above) and
  the EU non-PGO build (`build/switch-dk/wwhd.nro`) was rebuilt and deployed. The
  Forest Haven sea dialogue (`warp 5`) and the paused inventory menu (short MINUS)
  were exercised on hardware; the inventory menu was left open for inspection. PGO
  training was stopped after the cache problems and is not deployed (partial EU/USA
  training-build artifacts remain under `build/`; console `settings.ini` unchanged).
- Remaining gap: dense headings need ~0.5-1 ms less work on the critical path
  (main active ~31.0-31.5 ms, render ~25.5 ms; dense frame >33.33 ms). Preferred next
  work: main-thread `emit`/`call_display_list`/snapshot-build and collision census
  (Phase 3 of `grandma-30fps-plan.md`), or render `pack_uniforms_cached`/`apply_regs_now`
  only with strict ABBA gates. Do not retry the register-write cache (random hangs,
  pop-ins, broken textures), same-thread flush batching, TLS pending flag, per-group
  `GroundCrossGrpRp` hook, worker scheduling tweaks, snapshot copy offload, DrawDone
  deferral, PGO/LTO/CR-locals, clock/GPU-profile/quality changes, or the reverted
  ALU/fastkind/emitregs experiments.
