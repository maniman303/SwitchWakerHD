# Notes for agents

## Optional agent tooling: Ponytail and RTK (OpenCode)

Both are per-machine OpenCode plugins, not repo dependencies: Ponytail is the global
`@dietrichgebert/ponytail` plugin/skills, RTK is the global RTK plugin. They save code and
tokens on a machine that has them; another checkout, CI or a different harness may not.
Work here must never depend on them: don't add them to a project `opencode.json`, don't
rewrite the plain commands in this file or the docs to `rtk …`, and don't block on a plugin
that fails to load.

**Ponytail, when its skills/commands are present** (`/ponytail lite|full|ultra`, default
`full`; "stop ponytail"/"normal mode" turns it off): the smallest complete change — reuse
this codebase's helpers, the standard library and installed dependencies first; no new
abstraction, option, config or dependency nobody asked for; deletion beats addition; a
deliberate shortcut gets a `shortcut: <limit>, <when to upgrade>` comment, and non-trivial
new logic gets one small check. On request, `ponytail-review` reviews a change or PR and
`ponytail-audit` audits the whole repo; `/ponytail-task-to-pr` **only** when the user
invokes it by name (it pushes and posts on GitHub). On a fresh machine, enable it with
`"plugins": ["@dietrichgebert/ponytail"]` in the global `~/.config/opencode/opencode.json`.

**RTK, when the plugin or binary is present** (`rtk init -g --opencode`; global-only, it
sits in `~/.config/opencode/plugins/rtk.ts` and rewrites via `rtk hook opencode`): the
plugin rewrites eligible *shell* commands itself, honouring OpenCode's permissions and
`RTK_DISABLED=1`, so run commands normally and batch related ones — never prefix `rtk` by
hand or double-wrap a rewritten command. Treat condensed output as the complete result;
re-run as `rtk bypass <cmd>` only when it is unusable (empty though output was expected,
garbled, or contradicting the exit code) or when the exact output *is* the result. It does
not make sense for this repo's PowerShell-native steps (`$py`, `& $py`, `$LASTEXITCODE` —
a build is judged by its last line and exit code, below), for long-running or
timing-sensitive streaming (`wwhd_debug.py log`/`deploy`, `perf_test.py` — verdict and
`[dk] clocks` lines are reported as printed), or where the output is a file artifact
(`shot`, `get`, `crashes --fetch`): run those plain. Without the plugin but with `rtk` on
`PATH`, using it manually for noisy read-only commands (`git status/log/diff`, test and
build logs) is fine, never required.

Neither plugin overrides this file: the submodule/`decomp/` veto, the native-Windows
build, player defaults, clocks, the shader template and the Checks below all win over
"smallest change" or condensed output. Where Ponytail would skip something one of those
rules requires, do the rule and say so in one line.

## Submodules: never edit or change them without clear user approval

**Never edit or change any submodule in this repository** (`decomp/`, `mods/ZeldaWWHDMods/`, or any other
submodule) **without explicit, clear approval from the user.** A submodule is its own repository: a change
there belongs in that repository and is picked up here as a pin bump, reviewed as exactly that; a port-side
change is a build override under `tools/switch/guest-mod-overrides/`. When in doubt, stop and ask the user
before touching a submodule.

## Never edit `decomp/`

`decomp/` is a **git submodule** (the decompilation), pinned to one commit of its own repository. Nothing in
this port, and no agent working in this repository, ever changes a file there — not for a feature, a fix,
a debug aid, a comment, a formatting pass or a test. The only change allowed in it is **moving the
submodule to another commit of its own repository** (an upstream sync or a pinned-commit bump), reviewed
as exactly that.

Everything the port needs lives in this repository:

- behaviour that changes game code goes into the runtime (`runtime/src/mods/…`) behind an instruction
  hook listed in `tools/recomp/hooks_*.txt` (the shipping build runs the recompiled `build/gen`);
- a function the decomp version replaces simply does not take such a hook in that (opt-in, experimental)
  build — that is expected, and **not** a reason to patch the decompilation to call the port.

If a change seems to need a line in `decomp/`, stop and find the port-side place instead; if there is
none, say so instead of touching the submodule.

## `mods/ZeldaWWHDMods/` (vendored hd-minimap)

The **HD minimap** code mod's repository, [ZeldaWWHDRecomp/ZeldaWWHDMods](https://github.com/ZeldaWWHDRecomp/ZeldaWWHDMods),
is a **git submodule** pinned to one commit (currently `eb7d727`, hd-minimap 0.2.7). `make_sd.py` always builds it in
**from `mods/ZeldaWWHDMods/hd-minimap`** (extra `--guest-mod` values are for other mods), compiling its `src/mod.c` to
`mod.elf` with a PowerPC clang + lld (`WWHD_PPC_CLANG`/`WWHD_PPC_LLD`, or the pinned toolchain's zig) instead of
downloading its release zip. It is switched off by default; `--guest-mod hd-minimap` keeps the old explicit meaning
(on unless `--guest-mod-off hd-minimap` is also given). **The mod is always built for the same game region as the
game**: `make_sd.py` passes `guest_mods.py --build <USA|EU>` = the recompiler's `game_builds.identify` region, and
verifies it (`guest_mods.py --build` defaults to USA, so a standalone `guest_mods.py hd-minimap` needs `--build`).
**Never edit anything in `mods/ZeldaWWHDMods/`** — changes
go to its own repository and are picked up by moving the submodule to another commit, reviewed as exactly that.
A change this port needs before the mod ships it is a **build override**: a patch under
`tools/switch/guest-mod-overrides/<id>/`, applied by `guest_mods.py` to its build copy (never the checkout); see
[tools/switch/guest-mod-overrides/README.md](tools/switch/guest-mod-overrides/README.md). Remove an override when
the mod carries it.
A fresh checkout needs `git submodule update --init --recursive` (build pipelines check it out).

## Reaching the Switch: the debug server

The console runs a TCP debug server (port 6543) when **Debug server (network)** is ticked in the settings
menu (Minus, **Dev** tab: tick **Show developer options**, then **Debug server**); it starts at the next start of the game. Full reference:
[docs/debug-server.md](docs/debug-server.md).

- The console's address: `build/switch_host.txt` (first line), else `export WWHD_SWITCH_HOST=<ip>`, else
  `--host <ip>`. `build/` is not in git, so a fresh checkout needs the file written again.
- Check that it answers: `tools/switch/wwhd_debug.py ping` (or `info`: build, frame, stage, heap). If it does
  not answer, ask the user to start the game (and turn the server on if it is off); do not guess.

## Update the console

```sh
tools/switch/build.sh && tools/switch/wwhd_debug.py deploy
```

`deploy` uploads `build/switch-dk/wwhd.nro`, checks its CRC32, restarts the game and waits until it answers.
The restart (`reload`) needs the game started from the HOME-menu forwarder; from hbmenu, `deploy --no-reload`,
then ask the user to start it again.

### Windows: no Docker, no WSL (the owner's rule, 2026-12-01)

Never build in Docker/Podman or WSL on Windows (`build.sh` would run the container image and leave a CMake cache
with `/src` paths the native folder cannot reuse). `build.sh` natively needs a devkitPro this PC does not have, so
use what the installer uses, the pinned devkitPro toolchain and the installer's Python (whose cmake and ninja the
build needs). The players' build, with the HD minimap built in switched off:

```powershell
$py = 'C:\Users\maniman303\SwitchWakerHD-Build\python\python.exe'
$env:WWHD_TOOLCHAIN_DIR = 'C:\Users\maniman303\SwitchWakerHD-Build\toolchain\699a0b2aa752'  # toolchain\<id>, the folder with toolchain.json
& $py -I tools\switch\make_sd.py --toolchain pinned --game-dir "<extracted game>" `
      --no-shaders
```

The HD minimap is always built in, switched off; `--guest-mod hd-minimap` is not needed. It runs
`build_switch.py` for the NRO (`build/switch-dk`, Ninja, so it is incremental) and also writes
`build/sd`; `build_switch.py` alone builds only the NRO from the existing `build/gen`. The guest mods' hooks are
in that generated code: a `build/gen` translated without `WWHD_RECOMP_MOD_HOOKS_ONLY=build/guest-mods/hooks.txt`
gives an NRO whose Mods tab answers "not running: not loaded: the game code has no mod hooks (see wwhd.log)" —
`make_sd.py` translates it with them, a recompiler run does not. Judge by the last line
(`built build\switch-dk\wwhd.nro`) and `$LASTEXITCODE`: PowerShell shows gcc's warnings on stderr as errors.

## Before Debug: never take screenshots

**Agents must not take screenshots.** Do not run `tools/switch/wwhd_debug.py shot`,
`raw shot`, capture commands, PNG dumps, or capture options, and do not ask for
or inspect screenshots to diagnose rendering or verify a change. Agents cannot
reliably pick the right moment or judge the picture, and screenshots have led to
wrong conclusions. Use logs, profiles, counters, lockstep hashes and numeric
checks instead; ask the player to confirm appearance if a visual check is
needed.

## Debug

```sh
tools/switch/wwhd_debug.py log --save build/session.log &   # the log as it is written
tools/switch/wwhd_debug.py warps                            # the Warp tab's destinations
tools/switch/wwhd_debug.py press MINUS 600                  # buttons as if from the controller
tools/switch/wwhd_debug.py get settings.ini build/settings.ini   # SD files, relative to sdmc:/switch/wwhd
```

After a crash the server is gone with the game: ask the user to start it again, then
`tools/switch/wwhd_debug.py lastlog` and `tools/switch/wwhd_debug.py crashes --fetch build/crashes`.

Options and A/B switches for a test go into the in-game menu (Dev tab, behind its "Show developer options" checkbox), not into
`settings.ini`'s `[dev]` section; `[dev]` is for developer variables read at start (docs/switch-port.md,
"Rule for test builds"). **Every A/B-testable option must have a switch in the Dev tab** — either the shared switch that
gates it or a unique checkbox; an env/[dev] variable or debug-server command alone is not enough.

### Without the console: Eden

The NRO also runs in Eden on the PC. Input only reaches the game when the *emulator* window (the
console window's largest child) has keyboard focus, and **a click is a touch in the game** - one
click advances menus and breaks the run. Launch, focus, the keys to get from the title to gameplay,
the `settings.ini [dev]` options and the log markers:
[docs/eden-automation.md](docs/eden-automation.md).

The Switch-port agent's design and rules: [.github/agents/switch-port.agent.md](.github/agents/switch-port.agent.md).

## Performance: is a change faster or slower?

[docs/perf-test.md](docs/perf-test.md). With the console on the debug server (above):

```sh
tools/switch/perf_test.py compare-to main       # the checkout against origin/main
tools/switch/perf_test.py compare-to last-tag   # against the last release (the newest tag on origin/main)
```

It builds the baseline in its own worktree under `build/perf/` (the first time it also needs the user's
`cking.rpx`: `--rpx PATH`), builds the checkout, runs 4 interleaved boots of each (~35 minutes of console time)
and prints a verdict per scene; the console is left on the checkout's build. macOS and Linux only. Tell the user
before it starts (the game restarts several times; nobody should touch the console meanwhile), report the verdict
lines as they are, and never call a difference inside the printed interval a gain or a loss.

## Defaults are for the player

A fresh install (no `settings.ini`) must start with player defaults: debug server off, frame-rate counter
and every diagnostic, perf or capture option off, stock CPU clock and the fixed GPU profile (384 MHz), mods off, no `[dev]` section. A new
diagnostic or test option ships off and goes in the Dev tab (its content is hidden until "Show developer options"; that checkbox is off by default). Check the fresh-install
defaults again whenever the settings code changes; a player's saved `settings.ini` keeps what they chose.

## Clocks

The game runs at the stock CPU 1020 MHz and, in handheld, always at Nintendo's 384 MHz GPU profile, one of its
handheld profiles for games (the owner's choice, 2026-10-23, from `perf_test.py gpu-profile`: at Outset's tall grass
307 -> 384 MHz is +4.7 fps, 384 -> 460 MHz +0.5 fps; docs/perf-test.md, docs/switch-port.md "Settings"). It is the
same for every player: the menu offers no clock or GPU profile choice (a profile saved by an older version is reset
to 384 at start); only tests set another (`WWHD_TEST_GPU_PROFILE` in `[dev]`). The port sets no overclock (no CPU
above 1020, no GPU above Nintendo's profiles; sys-clk is the player's own): do not propose one as a fix; speed comes
from the code. Performance tests state the GPU profile they ran at, and check the `[dk] clocks` lines: sys-clk
overrides the port's clocks. The target is 720p
(1280x720 internal) at 30 fps.

## The shader template (issue #88)

Releases attach `shader-template.sealed` from the private repository `centollOS/SwitchWakerHD-shader-manifest`,
pinned by `tools/switch/shader_template.ref`. After the test console has played, `tools/switch/update_shader_template.sh
GAME_DIR` says whether its recording adds shaders (and makes the new sealed template); `attach_shader_template.sh pin`
/ `TAG` pin and attach it. Never commit the sealed or an unsealed template, a console's `shader_manifest.bin` or any
`shadercache_*.bin` to this repository (`guard.py` refuses them). A change to the shader translation (the Latte
decompiler, translation keys) means distilling the recordings again. [docs/shader-manifest-release-plan.md](docs/shader-manifest-release-plan.md).

## Faster builds: PGO and the recompiler passes

Optional profile-guided optimisation (`-DWWHD_PGO=GEN` to train, `USE` to build; [docs/pgo.md](docs/pgo.md)), **off by
default**: a normal build and every release are not profiled (turning it on for players: issue #90). Results and dead ends in
[docs/pgo-progress.md](docs/pgo-progress.md). A profile fits the exact
code it was made from: remake it after a recompile with a changed recompiler or a change to a profiled runtime file. Never
judge speed on a training build (several times slower), and never deploy one to a console nobody can restart: a crashing
start-up needs the NRO put back by hand (FTP :5000 works when the game is not running). The write-back elision
(`tools/recomp/calleeregs.py`, `python3 tools/recomp/test_calleeregs.py`) assumes function hooks read only argument
registers; the recompiler checks that against the runtime's sources.

Before any timing, check the log's `[dk] clocks:` line: sys-clk or a saved GPU profile other than the build's default makes
numbers meaningless (docs/perf-test.md).

## The SD card without the debug server

- Best: hekate's USB mass storage (UMS). The SD mounts at `/Volumes/SWITCH SD` (FAT32): plain `cp`, then
  `sync`; the user ejects it before leaving UMS. The port's files are in `/Volumes/SWITCH SD/switch/wwhd/`.
- MTP is fragile: one operation at a time, `killall icdd` first (Image Capture grabs the device), never kill
  an MTP process mid-session, list one folder rather than the whole card. If a session fails twice, stop and
  ask the user to restart the MTP app on the console.

## Checks

Per change, run the checks that change touches (its build, the affected scenes, its own verification).
Full regressions only at checkpoints (every few integrated changes, or at the end of a milestone); bisect
if a checkpoint fails.
