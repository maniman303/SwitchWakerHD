# Shadow flicker investigation — task log

Rules: small tasks, each run separately, result recorded here before the next task is chosen.
No screenshots; numeric/log/probe evidence only. No edits to `decomp/` or submodules.

Status: **active investigation** (2027-01-02). The previous near-cascade change did not fix the
Outset flicker seen by the player; this log tracks the follow-up.

## Task 1 — Deterministic input + state recording/replay mechanism
**Status:** done (2027-01-02)
**Goal:** let the player record the exact controller input from a known portable state (stage, room,
Link position/angle, time of day/date) and let the agent replay the same input repeatedly for
numeric instrumentation.

**Implemented**
- `runtime/src/input_replay.{h,cpp}`: records the exact `input::PadState` stream the game reads
  (via `crashrec::read`, covering VPAD and KPAD), saves a portable `.wwstate` at record start,
  writes a human-readable `.info` file (stage, room, Link position/angle, time of day/date,
  camera pose at capture), and saves the camera view plus `dCamera_c` state (mode, style, work,
  timers, view cache) to a `.camera` sidecar so replay starts with the same camera angle.
- Replay loads the `.wwstate` (restores time of day and Link place), waits for portable-load
  arrival, restores the recorded start time/date after the settle frames, then feeds each pad's
  recorded reads in order. Input is suppressed while loading.
- Debug-server command: `replay record NAME | stop | play NAME | wait [s] | status | cancel`.
- Files live in `sdmc:/switch/wwhd/replays/NAME.{wwstate,input,camera,info}` and are fetched
  with `tools/switch/wwhd_debug.py get replays/NAME.*`; documented in `docs/debug-server.md`.

**Result**
- Built and deployed; boot/navigation/New mode normal, no crash.
- Test recording `test1` from `probe_ref` (stage `sea`, room 44, Link pos
  `-193706.062,500,316878.625`, angle -10474, time of day 150, date 0, camera eye/center in
  `.info`): 90 pad reads (3256-byte `.input`, includes 12 non-neutral right-stick frames).
- Replayed `test1` twice: both runs consumed 90/90 input reads (~3.00 s after arrival), restored
  `bench status` time 150.00/date 0, and shadow-trace `V` camera coordinates at the same relative
  steps after arrival matched exactly between both replays.
- Caveats: the portable state reload settles ~30 frames before replay input starts, so start
  recordings from a standing/idle pose; motion/gyro sensor input is not recorded yet
  (buttons/sticks/touch/virtual inputs are).
- Camera restore fix (2027-01-02, after the player saw the replay camera angle was wrong):
  the portable state rebuilds the camera at the default behind-Link view (radius 200, V=0,
  centre height 92) instead of the recorded view. Replay now restores `.camera` when present;
  legacy recordings without it restore the recorded eye/center/up/fov pose from `.info` and
  keep the follow-camera centre/eye there. Verified on `outset_flicker`: 4 trace frames after
  restore show eye `-199562.922,503.489,315804.781`, center `-200039.172,266.273,316108.219`
  exactly matching `.info`, mode 0. Verified on `camtest` (mode 12, style 57, work `FLLW`):
  `.camera` snapshot saved and replay restored the same mode/style/eye/center.

## Task 2 - Player records the Outset flicker scenario
**Status:** done (recording captured; camera fix applied afterwards)
**Goal:** capture the exact player movement/camera input where shadows flicker strongly on Outset.
**How to record**
1. The console is left on **Quest Log 2 ("Test")**, which starts on Outset Island (room 44,
   time 150). For future restarts: title -> A to file select, `raw filesel 1` moves the game's
   selector to Quest Log 2, then A (details) and A (start).
2. Stand still with the camera view you want (the camera pose is written to `.info` and the full
   camera state to `.camera`; the portable state restores Link's place, angle, time of day/date).
3. Tell the agent “start recording” (or run
   `tools/switch/wwhd_debug.py raw replay record outset_flicker`). The command returns once the
   state is written and recording is armed; then move/turn through the flicker.
4. Tell the agent “stop recording” (or run `... raw replay stop`); the agent fetches
   `replays/outset_flicker.wwstate`, `.input` and `.info` and logs the exact start metadata.

**Result:** recorded `outset_flicker` (2027-01-02 01:04:30): 1116 input reads over 37.24 s;
portable state stage `sea` room 44, Link pos `-200039.172,153.350,316108.219`, angle -10342,
time of day 150, date 0, file slot 1 ("Test"); camera eye `-199562.92,503.49,315804.78`,
center `-200039.17,266.27,316108.22`. Files: `build/outset_flicker.{wwstate,input,info}`.
The recording has no right-stick or button input: 17 left-stick walking runs only, so the
original camera is the follow camera (mode 0); the earlier replay's wrong angle was the
portable-load default pose, now fixed by the `.info` pose fallback (no `.camera` sidecar exists
for this pre-fix recording).

**Re-recording `outset_flicker2` (2027-01-02 01:20:39):** the player reported the legacy replay
still drifted the camera after a good start (the missing follow-camera work state made the
camera turn on its own, changing camera-relative stick movement). The portable state was
clean-loaded to reset the camera, then `outset_flicker2` was recorded on the new build:
1761 reads over 58.76 s (10 left-stick walking runs, 11 right-stick camera runs), stage `sea`
room 44, Link pos `-200039.172,153.350,316108.219`, angle -10342, time 150, date 0, camera eye
`-199871.797,245.495,315998.750`, center `-200039.172,245.495,316108.219`; `.camera` sidecar
saved (mode 0, style 90, 2352 bytes). Replay restored the snapshot (`mode=0 style=90`, nine
body ranges, work `00000000`, same eye/center) and consumed 1761/1761 reads.

## Task 3 — Replay and isolate the moving shadow variable
**Status:** in progress (2027-01-02)
**Goal:** replay the recording repeatedly while capturing shadow-pass state ring and surfaces
(`shadowtrace`, `shadowprobe`) and compare fixed-world points / shadow map layers through the
recorded movement. Use the outcome to pick the next smallest diagnostic task.

**Plan**
- Replay `outset_flicker` with `shadowtrace` active; fetch the trace and replay logs, confirm
  the full 1116 reads are consumed and collect per-pass camera/split/projection state during the
  recorded Outset movement.
- Identify the first frame interval of strongest shadow-edge movement and capture `shadowprobe`
  at those frames for state/map/mask comparison.

**Result (camera check, 2027-01-02):** replay camera angle mismatch reproduces: a portable load
alone leaves the camera at radius 200, V=0, eye `-199871.80,245.50,315998.75`, center
`-200039.17,245.50,316108.22`, not the recorded `-199562.92,503.49,315804.78` /
`-200039.17,266.27,316108.22`. With the camera restore fix, `outset_flicker` starts at the
recorded pose and holds it over the settle frames; `camtest` confirms exact `.camera` snapshot
restore. Next: replay `outset_flicker` with the restored camera and continue collecting shadow
pass/map comparisons.
