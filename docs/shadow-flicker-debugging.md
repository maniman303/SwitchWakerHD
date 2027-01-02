# Sun-shadow flicker debugging workflow (Switch console)

How to connect to the console, capture numeric shadow evidence, model the mask offline and run
the benches. General references: [debug-server.md](debug-server.md),
[perf-test.md](perf-test.md). The system: [shadow-system.md](shadow-system.md); results:
[shadow-history.md](shadow-history.md).

No screenshots: agents use logs, probes, counters and trace rows only.

## 1. Console connection

- The game is started from the HOME-menu forwarder, with **Debug server (network)** on
  (Minus > Dev tab > tick Show developer options > Debug server; starts at the next game start).
- The console's address is in `build/switch_host.txt` (first line), or environment
  `WWHD_SWITCH_HOST`, or `--host`. This console was `192.168.100.18`, port `6543`.
- Client: `tools/switch/wwhd_debug.py [--host HOST] COMMAND ...`.
  On this Windows PC, run it with the installer's Python:
  `C:\Users\maniman303\SwitchWakerHD-Build\python\python.exe -I tools\switch\wwhd_debug.py ...`.
- From a Python script use the client class from `tools/switch/wwhd_debug.py`:

```python
import sys
sys.path.insert(0, r'tools\switch')
from wwhd_debug import Conn, default_host
c = Conn('192.168.100.18', 6543, timeout=120)  # or default_host()
print(c.command('info').decode())
log = c.command('logtext')                     # last 2 MiB of console log text (UTF-16)
c.close()
```

Commands are the debug server's own names (`info`, `deploy`, `press`, `stick`, `peek`, `get`,
`put`, `reload`, and the `raw`-only commands such as `shadowprobe`, `shadowdiag`,
`shadowmode`, `wind`, `replay`, `bench`, `profile`, `logtext`). From PowerShell:
`& $py -I tools\switch\wwhd_debug.py raw logtext > build\log.bin` for the last 2 MiB of console
log text (UTF-16); do not write `c.command('raw', 'logtext')` in Python, it errors.

## 2. Build and deploy (Windows, pinned toolchain)

Never build in Docker/WSL on Windows (AGENTS.md). The players' build uses the pinned toolchain
and installer Python:

```powershell
$py = 'C:\Users\maniman303\SwitchWakerHD-Build\python\python.exe'
$env:WWHD_TOOLCHAIN_DIR = 'C:\Users\maniman303\SwitchWakerHD-Build\toolchain\699a0b2aa752'
& $py -I tools\switch\build_switch.py *> build\build_shadow.log
"{0} exit={1}" -f (Get-Content build\build_shadow.log -Tail 1), $LASTEXITCODE
& $py -I tools\switch\wwhd_debug.py deploy
```

`build_switch.py` needs an existing `build/gen`; it builds only the NRO incrementally (Ninja,
`build/switch-dk`). `deploy` uploads `build/switch-dk/wwhd.nro`, checks CRC32, reloads the game
and waits for the debug server. A failed deploy leaves the console on the previous game.

## 3. Enter Outset gameplay (file/Quest Log navigation)

After a deploy the game is at the title (`stage sea_T`). `stage Name` is the file-select
screen. On this console Quest Log 2 is the Outset test save:

```powershell
& $py -I tools\switch\wwhd_debug.py reload
Start-Sleep -Seconds 12
& $py -I tools\switch\wwhd_debug.py press A 150          # title -> file select (stage Name)
Start-Sleep -Seconds 4
& $py -I tools\switch\wwhd_debug.py raw filesel 1         # select Quest Log 2; read back raw filesel
& $py -I tools\switch\wwhd_debug.py press A 150           # details / select
Start-Sleep -Seconds 2
& $py -I tools\switch\wwhd_debug.py press A 150           # start
Start-Sleep -Seconds 10
& $py -I tools\switch\wwhd_debug.py info                  # expect stage sea
```

From Python, `perf_test.boot_to_gameplay` does all of this (set `perf_test.QUEST_LOG = 2`,
pass it `perf_test.Console(default_host())`). A replay cannot load from the title screen ("no
game in progress"): get into a Quest Log first.

`raw bench load NAME` also loads gameplay from the current file-select state. Give a loaded
state time to arrive and settle; 4 s was not always enough for deterministic camera poses after
a bench load, 8 s was.

## 4. Shadow diagnostic switches and state checks

All are live, not saved; default fresh-install state is off unless noted:

- `raw shadowmode [stability|new|off]` — shadow mode radio; `new` is default (baseline +
  staircase motion fix). `raw shadowmode` reports the flags.
- `raw shadowdiag [normal|noblur|nofootprint|biasconst|nocrossfade|oldfilter|oldsilhouette] [0|1]` —
  diagnostic mask switches, all off by default. Reset all seven to `0` before an A/B run (the
  capture scripts reset only the first five). `nocrossfade` also turns off the whole-pixel filter.
  A first switch compiles a shader: shadows can vanish for a couple of seconds.
- `raw wind [0|1]` — temporary Dev-tab option "Disable wind (freeze sway)" (off by default,
  not saved). `1` zeroes the weather wind speed/levels, freezes grass/tree/flower sway slots,
  bush matrices and weather/sky sprites, so J3D palm actors (`daObjLpalm_c`) and the other
  wind-driven foliage stop.
- `raw shadowscale [0.5|1|2]` — shadow map resolution test (not saved); restore `1` after.
- `/dev` settings and fresh defaults: do not write test switches into `[dev]`; options that are
  A/B-testable have a Dev-tab switch behind "Show developer options".

Useful checks:

```powershell
& $py -I tools\switch\wwhd_debug.py raw wind
& $py -I tools\switch\wwhd_debug.py raw shadowmode
& $py -I tools\switch\wwhd_debug.py raw logtext > build\curlog.bin
```

## 5. Recording and replaying gameplay (`replays/`)

The portable state + controller-input replay is the authoritative repro:

- Recorder (player moves while recording): `raw replay record NAME`, then later
  `raw replay stop`. Files are `sdmc:/switch/wwhd/replays/NAME.{wwstate,input,camera,info}`
  (`camera` holds the follow-camera state so the start pose matches). Fetch with
  `wwhd_debug.py get replays/NAME.wwstate build/NAME.wwstate` etc.
- Playback: `raw replay play NAME`, poll `raw replay status` (lines `loading`, `playing,
  k/n input reads`, `done`), or `raw replay wait [s]`; `raw replay cancel` stops it.
- `outset_flicker2` is the authoritative 58.76 s walking/camera-turn recording (1761 reads);
  `walkpose` is a 14-read recording at the walk pose used for matched idle captures. Playback
  loads the replay's `.wwstate` itself (from gameplay) and the
  `.camera` sidecar restores the camera pose. In this repo both replay sets are in
  `tools/switch/shadow_probe/` (copy them to `replays/` on the console when missing).
- A bench state load (`bench load`) and replay load can move heap objects: packet pointers
  logged before the load shift by `+0x100` (seen for tree/wood packets). Re-read logged addresses
  after a replay load.

## 6. Shadow probe capture and analysis

`shadowprobe` reads the renderer's shadow surfaces into `sdmc:/switch/wwhd/shadowprobe.bin`.

- `raw shadowprobe list` (log lines list the tracked surfaces; the shadow maps are
  `218FC800` layers, the mask chain `F415B800`/`F42C2000`/`F43A8800`/`F43B8000`/`F4241800`,
  scene depth `F500E000`).
- `raw shadowprobe capture N INTERVAL` captures N frames every INTERVAL frames; it returns
  immediately, then the console writes the file to SD. Wait **>= 8 s** before
  `wwhd_debug.py get shadowprobe.bin build/probe_xxx.bin` (a probe is 64–128 MB; large probes
  can take longer; the capture block is 32 MiB and larger full-res-mask probes omit surfaces
  over that limit, e.g. `218FC800`).
- Each frame embeds the game state for `frame.step - 1` (camera, splits, shadow matrices `m0..m2`,
  fades) plus surface pixels. Shadow matrices move by whole-texel/depth-integer snaps; compare
  maps after aligning by the matrix shift.
- Parsing: `tools/switch/shadow_probe/probe2_info.py` (`parse_meta`) and `probe_new.py`
  (`parse_states`); projection helpers in `probe2_analyze.py`. Run the standard report on two
  consecutive frames:

```powershell
& $py -I tools\switch\shadow_probe\analyze_pair_generic.py build\probe_camonly_wo_basea.bin CAM_TURN
```

It prints map diff counts, mask (F42C/F415/F424) temporal differences and fixed-world
mask flips. The deterministic camera-turn capture and the replay captures are scripts in the
fixtures folder; each writes its probe to `build/probe_*.bin`:

```powershell
& $py -I tools\switch\shadow_probe\capture_camonly_turn.py basea
& $py -I tools\switch\shadow_probe\capture_camonly_turn.py normal normal
& $py -I tools\switch\shadow_probe\capture_replay_walk.py windoff2 --wind 1 --read 735
& $py -I tools\switch\shadow_probe\capture_walkpose.py windoff2 --wind 1
```

`capture_camonly_turn.py` calls `bench load outset_flicker_clean`, settles 8 s, holds right
stick `-0.8 -0.2` for 0.35 s, captures 2 frames with interval 1, releases the stick and resets
diagnostics. The 8 s settle is important: with less settle the camera position/turn phase
varies by a logic step and old-vs-new probes are not comparable. `capture_replay_walk.py`
arms `shadowprobe capture` at input read `>= 735`, cancels the replay 8 reads later and writes
`build/trace_walk_<tag>.txt` from `shadowtrace`. `capture_walkpose.py` replays `walkpose`,
waits until `done`, waits 2 s for the idle pose and captures.

For the fixed-world-point classification used in the wind-off result, sample screen ground
pixels from frame 0 depth (`F500E000`), unproject to world `W`, project into frame 1, verify
depth agreement, sample `F415B800` G bilinearly at both screen positions, and classify by
whether the per-frame shadow matrix at `W` changed and whether the layer index (from the
`SPLITS` rows) changed. Scripts used for ad hoc analysis during the investigation are in
`build/` and are not committed (they are regenerated/generated per query); the parser and
`analyze_pair_generic.py` are committed here.

### Safety

A 6-frame capture (192 MB) written in one go came right before a full system crash (the `pcv`
and `Bus` system modules). The cause is not proven. The probe now writes in 1 MiB chunks with
pauses; still prefer 2 frames.

### Offline mask model (needs numpy)

- `mask_sim.py PROBE.bin` rebuilds the mask from the capture's depth, shadow maps and matrices
  and reports the error against the console's. Use `raw_mask(..., bias_scale=0)`. It models the
  **old** filter (with derivatives it computes offline), not the New whole-pixel filter or the
  zero derivatives of the console: set `ddx`/`ddy` to zero to reproduce what other modes draw.
- `edge_motion.py PROBE.bin` measures how far static shadow edges move between frames.
- Judge the final picture: pass the mask through the material's contrast curve
  (`clamp(0.5*(2m)^p)`, `p` 4 -> 2 over view depth 1400..1600) before counting changes.
- A probe's game state matches `frame.step - 1`.

`raw shadowprobe list` also logs one `[shadow-material]` line per material that samples
`F415B800`, with its constants.

## 7. Bench (console-side fixed scene) and profiling

### Bench commands

- `raw bench load NAME`: loads `sdmc:/switch/wwhd/bench/NAME.wwstate` (portable state) into the
  current Quest Log in memory. Wait 6 s (or 8 s before camera-turn probes) after it before
  measuring. `raw bench status` prints stage, frame, `control 1`, `arrivals`, frozen clock.
- `raw bench rec N`: records N frames of per-frame timing rows on the console (first column is
  frame interval in microseconds; the scripts discard the first 10 rows). Mean frame time ms =
  `mean(dt)/1000`; fps = `1e6/mean(dt)`. Example:

```powershell
& $py -I tools\switch\wwhd_debug.py raw bench clock freeze 200
& $py -I tools\switch\wwhd_debug.py raw shadowmode stability
& $py -I tools\switch\wwhd_debug.py raw bench load outset_flicker_clean
Start-Sleep -Seconds 6
& $py -I tools\switch\wwhd_debug.py raw bench rec 120
& $py -I tools\switch\wwhd_debug.py raw shadowmode new
& $py -I tools\switch\wwhd_debug.py raw bench load outset_flicker_clean
Start-Sleep -Seconds 12
& $py -I tools\switch\wwhd_debug.py raw bench rec 120
```

- `raw bench save NAME` writes the current place to `bench/NAME.wwstate` (portable state).
- `raw bench hash NAME N [SKIP] [mem]` is lockstep frame hash testing, not used here.
- `tools/switch/perf_test.py compare-to main|last-tag` / `ab` / `gpu-profile` is the full
  multi-boot, alternating ABBA performance harness; use it for changes that touch a perf path.
  It needs macOS/Linux/Docker for `compare-to`; on Windows build both NROs yourself and use
  `perf_test.py ab`, or the direct `bench load` + `bench rec` A/B above (repeat both orders and
  use the same state/settling).
- Always check the log's `[dk] clocks:` line (stock CPU 1020 MHz, handheld GPU 384 MHz, memory
  1331 MHz); sys-clk or a saved non-default GPU profile invalidates timings. Keep the console on
  the final clean build when done.

### Profiling (thread sampler)

- `raw profile SECONDS [FLUSH_SECONDS]` starts the console thread sampler on the gameplay scene;
  default 10 s, default flush 1 s; `raw profile 30 30` buffers a long run and writes once;
  `raw profile status` reports state and the `[profile] logs/prof_<n>.samples` path.
- Fetch and symbolize with the matching build's ELF:

```powershell
& $py -I tools\switch\wwhd_debug.py raw profile 10
Start-Sleep -Seconds 11
& $py -I tools\switch\wwhd_debug.py raw profile status
& $py -I tools\switch\wwhd_debug.py get logs/prof_<n>.samples build\prof\sea.samples
& $py -I tools\switch\main_profile.py build\prof\sea.samples --elf build\switch-dk\wwhd.elf --thread game --top 40
```

See `tools/switch/main_profile.py --help` for `--thread render`, `--top`, `--hitches` and
`--compare --normalise`; the ELF must be the deployed build's (`build/switch-dk/wwhd.elf`).
Profiling slows the game itself; never use a profiled run for timing. For one-off hitch traces
see [hitch-profiler-plan.md](hitch-profiler-plan.md). `scene_bench.py --profile` automates
load + profile + `main_profile.py`.

## 8. Bench/probe files in this repository

Fixtures (small, tracked) are in `tools/switch/shadow_probe/`:

| File | Purpose |
|---|---|
| `outset_flicker_clean.wwstate` | bench state loaded by `bench load outset_flicker_clean` (copy to `bench/` on the console) |
| `outset_flicker2.{wwstate,input,camera,info}` | authoritative replay recording (`replays/`), 1761 reads / 58.76 s |
| `slope_flicker.{wwstate,input,camera,info}` | steep-slope recording (`replays/`), 1060 reads / 35 s; it moves at reads 30-210 and 300-450 |
| `walkpose.{wwstate,input,camera,info}` | idle pose replay used for matched wind-on/wind-off captures (`replays/`) |
| `capture_camonly_turn.py` | deterministic camera-turn shadowprobe capture (8 s settle, diagnostic A/B) |
| `capture_replay_walk.py` | `outset_flicker2` read-735 capture + trace |
| `capture_walkpose.py` | `walkpose` idle capture |
| `probe2_info.py`, `probe_new.py`, `probe2_analyze.py` | shadowprobe binary metadata/state/camera parsers |
| `analyze_pair_generic.py` | fixed-world mask flips, map alignment/counts, layer patterns |
| `mask_sim.py`, `edge_motion.py` | offline mask model and edge movement (numpy) |

Copy fixtures to the console if missing:

```powershell
foreach ($n in 'outset_flicker_clean.wwstate') {
  & $py -I tools\switch\wwhd_debug.py put tools\switch\shadow_probe\$n bench\$n
}
foreach ($n in 'outset_flicker2.wwstate','outset_flicker2.input','outset_flicker2.camera','outset_flicker2.info',
             'walkpose.wwstate','walkpose.input','walkpose.camera','walkpose.info') {
  & $py -I tools\switch\wwhd_debug.py put tools\switch\shadow_probe\$n replays\$n
}
```

Generated in `build/` (ignored by git; delete/refetch freely): `switch_host.txt`,
`probe_*.bin` (64–128 MB probe captures), `trace_*.txt` (`shadowtrace dump`), `build_*.log`,
`wind_log*.bin`, `probe_*.py` ad hoc analysis scripts, `switch-dk/` (NRO/ELF). Console-side
bench states live in `sdmc:/switch/wwhd/bench/`; replay files in `sdmc:/switch/wwhd/replays/`.

## 9. Traps observed during the 2027-01-02 session

- From reading the scripts, not run: `capture_camonly_turn.py` fetches about 0.65 s after the
  capture request (too early with chunked writes), and `probe2_info.py`'s and
  `probe2_analyze.py`'s own `main` do not parse the current `STATE` lines (their helper
  functions work; use `probe_new.load_new`).
- Change the shader variant key or `kTransVersion` with every mask rewrite change.
- `shadowprobe capture` is asynchronous; fetching immediately gets the previous or partial file.
  Wait at least 8 s; a 128 MB probe can take longer.
- `shadowprobe` omits surfaces beyond its 32 MiB capture block; full-res mask surfaces push the
  shadow maps out. `analyze_pair_generic.py` now prints `missing in probe` instead of crashing.
- `raw logtext` via the CLI writes UTF-16; read with Python `.decode('utf-16')`, not UTF-8.
  `raw logtext` in Python `Conn` is wrong (use `c.command('logtext')`).
- `stage Name` means file select, not gameplay; `stage sea_T` is the title. `raw filesel 1`
  only moves the selector when file select is up; verify `filesel focus=1 (Quest Log 2)`.
- Fixed-form bench captures must release the stick at the end; a held turn between runs shifts
  the next camera start. `capture_camonly_turn.py` releases in `finally` and resets all
  `shadowdiag` bits.
- In `wind 1` captures wait for the J3D palm joint quaternions to settle (several logic steps)
  before probing; the cold first frames after toggling still decay.
- Packet addresses can shift after a replay/savestate load (`+0x100` observed); read the new
  packet pointer from the `[wind]` log line after the load before `peek`ing it. `peek` accepts
  at most 4096 bytes; chunk larger dumps.
