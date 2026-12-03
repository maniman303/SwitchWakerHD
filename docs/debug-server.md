# Debug server (Switch)

A TCP port on the console for the development machine: the log as it is written, files on the SD card,
controller presses, warps, screenshots, and a new build deployed and restarted without touching the console.
It is off unless the settings menu turns it on. There is no password, so use it only on your local network.

## Turning it on

Hold Minus for the settings menu, **Dev** tab: tick **Show developer options**; its first section is **Debug server**:
tick **Debug server (network)**. It is
saved (`switchDebugServer=1` in `sdmc:/switch/wwhd/settings.ini`) and the server starts at the **next** start
of the game, on port 6543. At start the log says
`[debug] server listening on <ip>:6543`. A fixed address for the console (a DHCP reservation in the router)
saves looking it up each time.

On the Mac, tell the client where the console is, either with `export WWHD_SWITCH_HOST=<ip>` or with the
address on the first line of `build/switch_host.txt` (`build/` is not in git).

## Developer variables: the `[dev]` section of `settings.ini`

The `WWHD_*` variables for development and tests (traces, renderer switches, A/B tests: the README lists
them) go at the end of `sdmc:/switch/wwhd/settings.ini`, under a `[dev]` header, one `NAME=value` per line:

```
# Wind Waker HD settings
switchFpsCounter=1
switchDebugServer=1

[dev]
# the passes of two frames in the log
WWHD_DK_TRACE_FRAMES=2500,2501
WWHD_SCHED_STATS=2
```

They are read at the next start, before anything else, and the log lists each one (`[settings] [dev] ...`).
The menu rewrites only its own lines and keeps the `[dev]` section as it is. A variable the menu has a
setting for (`WWHD_CPU_CLOCK`, `WWHD_GPU_PROFILE`, `WWHD_DEBUG_SERVER`, `WWHD_MAIN_SAMPLER`, `WWHD_MOD_*`,
`WWHD_FPS`, the picture's, `WWHD_RES_SCALE`...) is ignored there, with a log line: use the menu.

With the server running, edit it from the Mac:

```
tools/switch/wwhd_debug.py get settings.ini build/settings.ini
# edit build/settings.ini: add or change lines under [dev]
tools/switch/wwhd_debug.py put build/settings.ini settings.ini && tools/switch/wwhd_debug.py reload
```

An `env.txt` from earlier builds is converted once at start: its variables with a menu setting become that
setting, the others go into `[dev]`, and it is renamed `env.txt.old` (the log lists every line).


Folders (Switch, read at start-up): `WWHD_GAME_DIR` (default `game`) and `WWHD_SAVE_DIR` (default `save`), relative to
`sdmc:/switch/wwhd`, and `WWHD_STATE_DIR` (default `sdmc:/switch/wwhd/states`) for save states, e.g. a European game in
`game-eu` with its own saves next to the usual USA one:

```
[dev]
WWHD_GAME_DIR=game-eu
WWHD_SAVE_DIR=save-eu
WWHD_STATE_DIR=sdmc:/switch/wwhd/states-eu
```

## The client: `tools/switch/wwhd_debug.py`

| Command | What it does |
|---|---|
| `info` | build, frame, stage, heap, battery (charge, charger, handheld or docked), applet type, address |
| `log [--all] [--save F] [--grep RE] [--seconds N]` | the log as it is written; `--all` starts with the last 2 MiB |
| `deploy [NRO] [--no-reload]` | uploads `build/switch-dk/wwhd.nro`, checks its CRC32, restarts the game, waits until it answers again |
| `shot [OUT.png] [--game]` | PNG of the next frame: the window as shown, or only the game's picture with `--game` |
| `press A [B ...] [ms]` | buttons pressed together (`A+B` is the same); 120 ms by default; replies once released |
| `hold X`, `release [X]` | held until released (`release` alone lets go of everything) |
| `stick L\|R x y [ms]` | stick override, -1..1, y up; `stick L 0 0` lets go |
| `warps`, `warp N`, `warp STAGE [ROOM] [POINT]` | the Warp tab's destinations, by number or by name |
| `get`, `put`, `ls`, `rm`, `mkdir` | SD card files; paths are relative to `sdmc:/switch/wwhd` unless they start with `/` |
| `logs`, `lastlog [LOCAL]` | the session logs in `logs/`; download the newest one. The running session's file cannot be opened while the game writes it (its listed size stays 0), so `lastlog` then takes the text the console keeps in memory (`logtext`: the last 2 MiB; the server starts before the first log line) |
| `crashes [--fetch DIR]` | Atmosphère's crash reports (`/atmosphere/crash_reports`) |
| `peek ADDR [BYTES]` | MEM2 (0x10000000–0x4FFFFFFF) as hex words, 16 bytes/line, up to 4 KiB |
| `poke ADDR WORD` | write one big-endian word to MEM2; logs old and new value |
| `raw bench status\|save NAME\|load NAME\|clock [freeze [T]\|run]\|rec N` | the performance test's console side (portable states in `bench/`, the clock held, per-frame recording): use `tools/switch/perf_test.py` ([perf-test.md](perf-test.md)) |
| `raw bench hash NAME N [SKIP] [mem]` | lockstep frame hashes: loads `bench/NAME.wwstate` with the fixed seeds and counters and hashes the picture the window shows (the GamePad's in GamePad play) for N frames after SKIP logic steps; `mem` adds the diagnostic (tile hashes, a memory diff against the run before, the first picture as `lockstep_N.png`); use `tools/switch/lockstep.py` ([lockstep.md](lockstep.md)) |
| `raw aniso [1\|2\|4\|8\|16]`, `raw shadowscale [0.5\|1\|2]`, `raw noao [0\|1]`, `raw miiverse [0\|1]` | live and not saved (the Picture tab's aniso level, shadow maps and ambient occlusion, which the menu saves; and the Dev tab's Miiverse switch): anisotropic filtering level, the shadow maps' scale, the ambient-occlusion pass skipped, the Miiverse thread (`0` parks it); with `perf_test.py toggle` |
| `raw shadowdistance [low\|default\|high\|veryhigh]` | live and not saved (the Picture tab's shadow distance, which the menu saves; [shadow-distance-plan.md](shadow-distance-plan.md)): the cascade distances; `low` removes the near pass (cascade 1 covers the near + middle lengths), `high`/`veryhigh` grow the near pass and the maps; no argument reports the mode; with `perf_test.py toggle` |
| `raw shadowquant [0\|1]` | live and not saved (test): 1 gives the near shadow cascade the port's texel-quantized, cropped projection (the far cascades' mode), which stops its edges swimming on foliage but crops the map to the bounds' diameter and loses ~a third of its texels (reads as blur). 0 (the default) keeps the game's projection. No argument reports it |
| `raw shadowfit [off\|hold\|quantize\|tight]` | live and not saved ([shadow-middle-pass-plan.md](shadow-middle-pass-plan.md), test in `hold`): the middle/actor cascades' mode 2 crop is a square sized from the camera frustum slice's far-plane diagonal every shadow pass, so the map is re-rasterised on a new grid every frame while the camera moves. `tight` (the default) holds the *slice's footprint* side instead of its diagonal, so the middle/actor maps get about a third more texels a unit of area; `quantize` holds the game's own diagonal side (the A/B of the tightening); both as a windowed peak on a coarse ladder, never below what the slice needs. `hold` latches the first side and never grows it (a grown band then clips at the map's edges: the diagnostic); `off` is the game's per-frame side. It only runs while the Picture tab's **Shadow filtering** is on (any level but 0), and the near pass (mode 1) is never touched. **Low**'s merged cascade has its own always-on tight crop (`shadowlowtight`, [shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) 2 C). No argument reports the mode and whether it is active; each change logs `[shadow-fit] <context> crop side A -> B (game ..., band far ..., +x.x%)` |
| `raw shadowlowtight [0\|1]` | live and not saved (test, [shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) 2 C): **Low**'s merged cascade (cascade 1) crop - `1` (the default) crops it to the camera frustum slice's tight light-space footprint and holds that on the windowed peak/ladder, so the 3.5x map spends its texels on the slice instead of the game's far-plane square; `0` is the game's square (the A/B). One `[shadow-low] merged cascade ... crop: tight side X of the game's square Y (r x), held` line on the first pass; changes log `[shadow-fit]`. Other distances are untouched. No argument reports it |
| `raw fxaa [0\|1]` | live and not saved (the Picture tab's edge smoothing, which the menu saves); no argument reports the state; a known picture change for `lockstep.py toggle` |
| `raw hudmark [0\|1]` | live and not saved: the Dev tab's "FXAA at the game's HUD start" (`0`: the per-draw guess alone, issue #58); no argument reports the state |
| `raw fsr [0\|1]` | live and not saved (the Picture tab's FSR 1 upscale and sharpening, which the menu saves); no argument reports the state; with `perf_test.py toggle` |
| `raw asynccopy [0\|1]` | live and not saved (the Dev tab's "Vertex copies on a copy thread"): the draws' vertex copies made by a copy thread on core 3 instead of the render thread (issue #145; on by default where the process has core 3); with `perf_test.py toggle` |
| `raw asynccopyspin [us]` | live and not saved (a test): how long the copy thread spins for the next copy before it sleeps (default 300) |
| `raw drawruns [0\|1]` | live and not saved (the Dev tab's "Same-state draw runs"): recognize consecutive same-state draws (the tall grass; only vertex-shader block addresses change) at their own position, no hold; no argument reports the state; with `perf_test.py toggle` |
| `raw drawreplay [0\|1]` | live and not saved (the Dev tab's "Replay same-state draws"): draw a recognized continuation with only its changed vertex-shader blocks (O1); `0` recognizes them but every draw takes the full path (the detection-only A/B window); with `perf_test.py toggle` |
| `raw drawdirect [0\|1]` | live and not saved (the Dev tab's "Replay continuations directly", default on): a continuation copies its one changed block, binds it and draws (6.5); `0` sends every continuation through the 2-piece planner instead (the A/B window for the planner's per-continuation cost) |
| `raw recentcaches [0\|1]` | live and not saved (the Dev tab's "Recent draw caches"): the title-screen round's three per-draw caches, together — little-endian index lists uploaded as written, the front cache for alternating program pairs, and the ufBlock input memo; with `perf_test.py toggle` |
| `raw pacing [0\|1]` | live and not saved (the Dev tab's "Frame pacing"): `1` the game's hardware swap interval (two refreshes a frame at 30 fps, the default), `0` one refresh |
| `wait`, `quit`, `reload`, `ping`, `help`, `raw CMD ...` | `raw logtext` prints the kept log text |

Button names: `A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT LS RS`. Presses go in where the controller is
read (`platform/input_switch.cpp`), as if they came from the controller, so they reach the settings menu too:
`press MINUS 600` opens it.

A typical loop:

```
tools/switch/build.sh && tools/switch/wwhd_debug.py deploy
tools/switch/wwhd_debug.py log --save build/session.log &
tools/switch/wwhd_debug.py warp 4 && sleep 10 && tools/switch/wwhd_debug.py shot
```

`reload` restarts the application (`appletRestartProgram`), so it only works when the game was started from
the HOME-menu forwarder. Started from hbmenu, use `quit`, then start it again. A game that crashed takes the
server down with it: start the game again from the console, then fetch `lastlog` and `crashes`.

## Protocol

Plain TCP, one command per line: `name arg arg ...`. An argument with spaces goes in double quotes. Every
reply is `ok <n>\n` or `err <n>\n` followed by n bytes (text, or a file's contents).
`put <path> <size>\n` is followed by the file's bytes and replies `crc32 <hex> size <n>`. The file is
written to `<path>.part` and then renamed, so a broken upload never replaces a good file. `log` replies `ok 0`,
then streams the log's text until the client closes the connection. At most 4 connections are open at once,
each with its own thread.

## Code

- `runtime/src/platform/debug_server.{h,cpp}`: the server. It knows nothing about the game, and it builds on
  the Switch and on POSIX hosts, so the same pair can go into SwitchWaker.
- `runtime/src/platform/debug_switch.{h,cpp}`: the game's commands (`info`, `warps`, `warp`, `shot`, `reload`,
  `quit`) and the start from the saved setting (`settings.ini` `switchDebugServer`).
- The hooks:
  - `core.cpp` `log_flush`: the log's text goes to `log` streams.
  - `input_switch.cpp`: the injected buttons and sticks.
  - `gfx/deko/backend.cpp`: the host loop ends on `quit`, and `request_pictures` arms the capture of the
    next frame's pictures (`gfx/deko/capture.cpp`).
- `tools/switch/debug_server_host_test.cpp`: the server on the Mac with stand-in commands, for testing the
  protocol and the client without a console. The build command is at the top of the file.
