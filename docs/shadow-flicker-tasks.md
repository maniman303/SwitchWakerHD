# Shadow flicker investigation — task log

Rules: small tasks, each run separately, result recorded here before the next task is chosen.
No screenshots; numeric/log/probe evidence only. No edits to `decomp/` or submodules.
How to connect, capture, profile and bench, and the fixture files used: [shadow-flicker-debugging.md](shadow-flicker-debugging.md).

**Owner rule (2027-01-02) — NO GO directions:** the goal is to **make the staircasing static**
(world-anchored / camera-phase-independent, no crawling edges when the camera moves). Any
direction that only **hides, shrinks or softens** it is a NO GO workaround, not a fix. This
explicitly includes: higher-resolution shadow mask or mask-chain levels (e.g. 640x360 ->
1280x720 or more, edge-only full-res refinement, supersampling/SSAA), wider blur / screened
footprint kernels / larger PCF taps, temporal accumulation/TAA or temporal reprojection,
mask-chain bypasses that soften, hiding/freezing/suppressing casters, and resolution scaling
as a "solution". A smaller or blurrier moving staircase is still the same defect. Only a
change that removes the camera-dependent movement of the staircase at fixed world points
(counts as evidence) is a candidate fix.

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

**Result (replay `outset_flicker2`, 2027-01-02):** the 58.76 s replay (1761/1761 reads) was
recorded with the post-fix build and exact `.camera` state. Full trace `build/trace_outset2.txt`
shows all cascades mode 2; near/middle/far matrices keep fixed orientation and scale and only
move by whole-texel integer translations plus integer D16 depth steps. Splits/fades still drift
every frame (123 unique split sets, 124 fade sets; middle split roughly 420 -> 976, far scales
proportionally). Thus the near-grid rotation is gone, but map content and split/fade handoff
still change between adjacent frames.

Probe captures (states matched `frame.step - 1`):
- `build/probe_idle.bin` (static camera, 2 frames): aligned map big diffs near 3158/1,042,551
  (0.3%), middle 4620/39,389 occupied (~12%), far 44/18,604; fixed ground raw mask sign flips
  102/48,216, final mask flips 51 (mostly far layer). Static-camera middle/far content still
  changes (animated casters/wind or far reference movement; not yet separated).
- `build/probe_walk.bin` (pure left-stick walk, camera eye moved ~12 units): predicted integer
  matrix shifts (`L0 -12,+16,dz -55`, `L1 -1,+3,dz +7`, `L2 +1,+2,dz +36`); aligned map big
  diffs near 107,453/1,029,290 with add 51,054/rem 56,399, middle 17,637/69,556 with add
  16,154/rem 1,483, far tiny. Fixed ground raw mask sign flips 343 (map model flips 174;
  layer patterns `(0,0):145`, `(1,1):125`, `(2,2):70`); final mask flips 175 matching map
  flips 174.
- `build/probe_turn.bin` (right-stick turn + walk, 3 frames): aligned map big diffs near ~11%,
  middle ~10%, far small; fixed ground raw mask sign flips 775/36,923 (map flips 771; layer
  patterns `(0,0):514`, `(1,1):100`, `(1,2):107` cascade handoff, `(2,2):51`); final mask flips
  873.
- Changed near-map texels with >100 LSB depth change are concentrated at a near-map boundary
  corner (reconstructed world positions near u~0.98, v~0.06, e.g. `(-201172.6,1185.9,317669.5)`
  and `(-202080.6,295.4,317173.9)`), i.e. they may be cascade edge/culling or crop clipping
  rather than visible near receivers. Map sampling itself predicts raw primary mask at fixed
  world points on ~99% of samples (tolerance 0.001 depth), so the probe/map pipeline is
  trustworthy and optimal alignment matches the matrix-predicted integer texel shifts.
- Conclusions so far: (a) the near-world-grid fix removed near-map rotation, but map content
  and cascade selection still change between frames; (b) the dominant remaining visible flip
  source is not yet separated between visible map-content changes (culling/foliage/raster
  edge), split/fade drift (`(1,2)` handoff + middle/far coverage), and receiver/mask resampling;
  (c) static-camera middle diffs show something changes even with no camera motion.
- Next: classify fixed-ground near/middle/far flips by cause (map-depth changed at the actually
  sampled texel vs map unchanged but mask/receiver/cascade changed), check whether near-map
  changes are confined to the cull/crop boundary or affect visible ground, and inspect
  `WWHD_CULLLOG` on a short walk/turn replay segment for caster draw-list changes.

**Result (cause classification and ablations, 2027-01-02):**
- Fixed-ground mask paints (`build/probe_walk_base6.bin`, `probe_camonly_base.bin`,
  `probe_turn.bin`, `probe_idle_walkspot.bin`, etc.; states matched by `frame.step - 1`):
  - About 25% of sampled screen pixels are sky/cloud/high-altitude (world y > 936); they were
    excluded (`W.y <= 600`) from ground-shadow counts. Ground shadow receivers still change.
  - Walking (`probe_walk_base6`): ground primary mask (`F415B800` G) flips are ~104 per frame in
    view depth 300-600, ~12 at 600-1000, ~21 at 1000-2000; final mask (`F4241800`) flips ~46,
    ~14, ~13. Most 300-600 flips coincide with shadow-map depth changes at the receiver
    (`mapchanged`), and static/standing captures also show large canopy depth churn:
    `probe_idle_walkspot` near map changed 73,662 texels per frame (depth+ 38,405 / depth-
    35,257) at world y 1162-1491 (swaying tree canopies); middle layer changed 442 texels.
  - Camera turn with standing Link (`probe_camonly_base`): ground primary flips 60 (0-300),
    0 (300-600), 0 (600-1000), 74 (1000-2000), 68 (2000+); final flips 65/1/6/93/98. Most far
    changes were not map-content changes at the receiver (`mapchanged` only 1 of 83 layer-2
    flips at 1000-2000, 4 of 267 at 2000+), and not sky points (y<=600 filter still shows 98
    far flips). Middle-map caster churn is also real: `probe_camonly` L1 had 5,061 appear / 795
    disappear texels and `probe_turn` L1 4,011 disappear / 424 appear, from camera-rotation
    cull/slice changes.
- Diagnostics used (all off by default; `biasconst` and `nocrossfade` kept as debug-server
  bits; `shadowdiag` also has `nofootprint` now correctly keyed; `mask4`/`mask2x` full-mask
  experiments were temporary and removed):
  - `nofootprint` (single tap, no footprint kernel) on walk/camonly: primary mask temporal
    variation drops sharply in 300-600 (249 -> 34 >3 points) and 600-1000 (139 -> 76), but
    ground final-mask flips and >3 counts do not drop (camonly matched pair final flips
    469 -> 479). Normal offset off alone is small; normal+footprint off is the same as
    footprint off; receiver bias off (`biasconst`) is slightly worse.
  - Full-resolution mask chain (`mask4`: render the 160x90 level at 4x) on matched states:
    final mask meanabs 2.93 vs 2.91, >3 11,069 vs 10,386, flips 481 vs 469 -> no improvement.
  - Full 2x whole mask chain (`mask2x`, primary 1280x720, chain levels 640/320/1280) on walk:
    final flips 198-276 per frame, meanabs 1.2-1.32, >3 3.5-4.2k, essentially unchanged from
    base (flips 176-269, >3 3.8-4.6k). (Also the probe readback exceeded the 32 MiB capture
    block and omitted the shadow-map surfaces.)
  - Disabling near/middle crossfade (`nocrossfade`) on walk: final >3 4.4-4.7k, flips
    172-278 vs base 4.0-4.6k / 176-269 -> no reduction (raw >3 slightly higher).
  - Shadow maps 2x (`raw shadowscale 2`, live): walk final flips 198-276, >3 4.0-4.2k,
    meanabs 1.20-1.32, essentially unchanged from 1x.
- Key corrected facts:
  - The 640 mask chain surfaces are: `F415B800`/`F42C2000` primary mask (640x360; F415 =
    primary output, F42C a near-identical copy/light surface), `F43A8800`/`F43B8000` downsample
    (160x90 guest, 320x180 with P1), `F4241800` final enlarged mask (320x180 guest, 640x360
    with P1). `F415B800` is the primary mask input that tracks the rewrite.
  - Ground final mask flips are not dominated by screen-grid/resolution resampling alone:
    full mask resolution, mask-chain resolution, shadow-map 2x and crossfade ablations all
    leave them essentially unchanged. The remaining motion is dominated by actual shadow-map
    content change (animated/swaying casters, plus cascade cull/crop churn during turns) and by
    sub-texel receiver/edge samples rather than by one projector grid; the wide footprint
    kernel and receiver bias/normal offset only redistribute the soft edge values.
  - `build/build_mask4.log`, `build/build_nocf.log`, `build/build_mask2x.log` record the builds;
    the temporary scaling/`mask4`/`mask2x` code was reverted after measurement. Current New
    mode default is unchanged (near grid fix + shared baseline). Console diagnostics reset to
    off and shadow scale restored to 1.
- Next: separate natural animated-caster content (wind sway of trees/grass, which visibly
  changes map depth even standing) from cascade cull/slice churn during camera turns; test a
  same-pose standing vs walking capture (record an idle replay state at the walk spot) and
  inspect `WWHD_CULLLOG` on a short turn segment; decide whether the remaining artifact is
  moving-caster quantization (possible alpha-coverage/foliage-caster stabilization) or
  receiver-side edge sampling, rather than adding a resolution/blur change.

**Result (controlled same-pose idle vs walking + frame trace, 2027-01-02):**
- Recorded `walkpose` at the walking frame (cancel `outset_flicker2` at read 738, immediately
  `replay record walkpose`; Link pos `-200551.4,222.5,316407.5`, camera eye
  `-200198.0,337.5,316192.7`, splits `30/956/3272/14000`). Base6 walking frame pair
  (steps 86858/86859, Link pos `-200554.7..-200565.8,224.3..225.7,316409.7..316418.8`,
  camera eye `-200194.9,333.6..-200195.0`, same splits) matches it within ~3 units Link and
  ~4 units camera. Ground-only (world y <= 600, same filter):
  - Walking pair: map-neighbourhood-changed final flips 133, unchanged 44, total 177.
    116 of the 177 are within 200 world units of Link (Link's own moving shadow); far/mid
    (>200 from Link) flips = 61.
  - Idle at the same pose (pairs 0-1, 1-2, 2-3): map-neighbourhood-changed final flips
    32/23/11, unchanged 27/38/39, total 59/61/50. Distance-to-Link histogram: 0-200 has 1-2
    flips; >200 has 57-60 flips.
  - So tree/far shadow flips while walking (~59) equal idle (~57-60): they are the wind/Breath
    animated caster content, not camera translation. Camera translation mainly adds Link's
    own shadow sweep (116 flips).
- Deko frame trace (`WWHD_DK_TRACE_FRAMES=1400,1800,2200,2600,3000`, Outset gameplay) shows
  the actual render chain and which mask the main scene passes sample:
  - `F415B800 640x360` is written by the 2-draw mask prepass (samples scene depth + shadow
    map), copied to `F42C2000`, blurred back into `F415B800`, and **sampled by every main
    scene material pass** (`c0=F5807800` passes list `F415B800:640x360`). Its G channel is the
    visible shadow mask (`max` adjacent gradient 75/255; `F42C` 255, `F43B` 35, `F424` 18).
  - `F43B8000` (160x90 guest, 320x180 host with P1), `F43A8800` (temp), and `F4241800`
    (320x180 guest, 640x360 host) are written every frame but no traced main-scene pass
    samples them (the chain is not the visible main-scene shadow mask in this view). The
    earlier focus on `F424` as raw/final visible mask was wrong: `F415` (blurred primary in
    the light buffer) is the sampled mask; `F424` measurements are for the P1 chain.
- Static-map edge proof: for fixed ground point `W=(-200750.9,555.5,316933.6)` (layer 1,
  view depth 1220->1191) between the camonly pair, the aligned shadow map in a 7x7-texel
  neighborhood is unchanged (max diff within 33 LSB) and the receiver-caster depth margin
  is identical (`w-md = 0.01587` both frames), yet `F415` changes **47.2 -> 99.8** and the
  mask crosses the 0.5 shadow contour. This is pure screen-mask resampling of a static
  world shadow, not map content, normal offset, footprint kernel, receiver bias or crossfade
  (all separately ablated with no final-flip improvement).
- Full-resolution mask diagnostics:
  - Scaling all mask surfaces 2x (`mask2x`: primary 1280x720, chain 640/640/1280) cuts
    camera-turn primary flips per degree from ~336 / 3.97 deg = 84.7 to ~145-160 / 3.9 deg =
    37-41 (-55%) and final flips per degree from 118 to 65-78. With `nofootprint` it is
    ~70-72 flips/deg (same). So the screen mask grid is a real, quantified contributor.
  - Cost: scaling only the 640x360 sampled mask surfaces (F415/F42C, not the 160/320 chain)
    gives `bench rec 120` at Outset clean: baseline 33.33 ms (30.0 fps) vs 44.8 ms (22.3 fps)
    with the original footprint filter and 42.8 ms (23.4 fps) with `nofootprint` -> not
    viable at 30 fps. Full chain 2x was 52.9 ms (18.9 fps).
  - Perf numbers are stock-clock (CPU 1020, GPU 384, mem 1331 MHz), same clean state, two
    interleaved trials each. Console diagnostics reset off; temporary mask2x code reverted.
- Conclusion (complete mechanism):
  1. **Static/world-fixed shadow edges still crawl with camera movement** because the
     visible mask is evaluated on a 640x360 screen grid with a bounded PCF/footprint kernel
     (1.4-2.8 mask-pixel support) that leaks frequencies above the mask-grid Nyquist at
     grazing footprints; sampling a fixed world shadow at shifted subpixel grid phases
     moves the 50% contour by ~1 screen pixel. Full 1280 mask fixes a large part (-55%
     primary flips/degree) but costs ~-25% to -37% fps; blurring/wider kernels are the only
     cheaper band-limiters and are rejected as workarounds.
  2. **Tree shadow flicker is dominated by animated casters (wind sway)**, not by camera
     translation: at matched pose, standing still has 57-60 far ground flips/frame vs 61
     walking. The near shadow map changes 73,662 texels/frame while standing (canopy heights
     world y 1162-1491; depth+ 38,405/depth- 35,257, no appear/disappear), and the visible
     blurred mask turns that into soft edge contour changes. Middle layer also changes 442
     texels/frame standing; walking middle 1,030 texels/frame mostly appear/disappear at
     cascade slice/crop edges (camera-turn can have 5,061 appear / 795 disappear in L1).
  3. Walking additionally sweeps Link's own moving shadow (116/177 final flips at the
     sampled pose) — expected motion, not a shading defect.
- Practical fix options consistent with the proof (none free):
  - **NO GO (owner rule, 2027-01-02):** full-res visible mask (F415/F42C 1280x720 or larger),
    edge-only full-res refinement, or any mask-resolution / supersampling change is not a fix:
    it only makes the moving staircase smaller and hidden, it does not make it static. (It
    also failed the 30 fps gate.) Do not pursue this direction as a fix.
  - **NO GO (owner rule, 2027-01-02):** accepting a wider blur/band-limiting kernel, bigger PCF
    taps or temporal accumulation is the same kind of hide-workaround; it does not make the
    staircasing static.
  - **NO GO (owner rule, 2027-01-02):** hiding, freezing or suppressing animated casters to
    make the artifact disappear is not a fix either; the visible trees/shadows must stay.
  - The required direction is to make the staircase pattern **static** (no camera-dependent
    crawl at fixed world points) by fixing the evaluation/reconstruction that lets screen-grid
    phase move the visible edge.
- Console left on the clean build; no New-mode default change was made because no candidate
  passed both the visual-mechanism and 30 fps gates.

**Result (complete disable-wind diagnostic + wind-off isolation, 2027-01-02):**
- **"Disable wind" was incomplete and is now fixed for the diagnostic.** The port's sway hooks
  only covered grass/tree/flower slots and bush matrices; Outset's tall palms are J3D actors
  (`d_a_obj_lpalm`, `0236C8EC`/`0236C290`) that read `dKyw_get_wind_pow`/`dKyw_get_wind_vec`
  directly and drive trunk/leaf joint quaternions. The Dev option (still off by default, not
  saved) now also zeroes `g_env_light.mWind.mWindPower` (+0xA18 = `0x10476480`) and the
  `weatherWindLevelLow/Medium/High` guest constants (`0x1005014C/50/54`) inside the sway hook,
  and freezes the weather/sky sprite packets; together with the existing slot/matrix freezes
  this removes wind-driven motion from every system in the scene.
- **Wind-off proof (idle at `walkpose`, same camera/pose family):**
  - Near shadow map (L0) changed-texel count (>3 D16, step-2 probe analysis) drops from
    **132,759** (wind on, `probe_walkpose_idle.bin`) to **2,552** (wind off,
    `probe_windoff_settled2.bin`); middle L1 19,306 -> **22**, far L2 251 -> **1**.
  - The palm canopy map churn (`world y 1137..1546`, `F42C/F415` earlier 47-119k changes) is
    completely gone. Full-resolution near-map diff with wind off leaves 6,575 texels/frame:
    5,916 in one cluster at world `x -201613..-201533`, `z 316731..316781`, `y 343..480`
    (a non-wind local animated/rotating caster, not yet identified; Link is the
    `x≈-200533,z≈316374` cluster) plus small leftovers.
  - Visible mask `F415B800` sign flips still drop 176 -> **65** (mean abs 1.49 -> 0.72,
    >3 points 6,067 -> 3,224) at idle: wind sway was a real contributor to idle flips.
- **Wind is NOT the camera-motion / staircasing cause (matched wind-on vs wind-off camera turn,
  `probe_camonly_windon2.bin` vs `probe_camonly_windoff.bin`, identical eye/splits, 0.45 s
  stick turn):**
  - `F415B800` sign flips: wind on **238** (mapflips 48) vs wind off **225** (mapflips 49);
    layer flips `(2,2)/(1,1)/(0,0)` = 147/54/37 vs 138/50/37 — essentially unchanged.
  - Fixed-world-point classification of the wind-off turn (`probe_camonly_wo_basea.bin`,
    44,198 ground points, 3.97 deg turn, 298 F415 flips): **175 flips have zero shadow-map
    change at the receiver** ((2,2) 98, (1,1) 60, (0,0) 17: pure screen-mask/receiver
    resampling), **68 are far->middle cascade handoff** at the moving split2, 45 have a changed
    map at the receiver, 9 other. The mid/far map matrices keep fixed scale/orientation and
    only whole-texel translations; middle-map changes are off-screen
    appear/disappear/depth changes from camera-view culling as the view rotates.
  - Authoritative walking replay with wind off (`probe_walk_windoff2.bin`, read 741):
    full-resolution near map changes only **2,185** texels (>20 D16; add 792/rem 1,393),
    middle **88**, far tiny; visible F415 flips remain **293** per frame with layer pattern
    near 143 / middle 108 / far 38 (wind-on `probe_walk_base6` full-res near map 185,436).
- **Failed fix experiments (both reverted, clean build restored):**
  - Enabling the existing far-side-only middle/far crossfade (`kShadowFarCrossfadeBand`
    25%) in New mode: matched camera turn sign flips **356** vs **261** with
    `nocrossfade` (far-layer `(2,2)` 259 vs 127; handoff `(2,1)` 3 vs 61) — the 25%-of-split
    blend band changes visibility on many far pixels as the split drifts, so it removes the
    handoff seam but adds more flicker. Keep far crossfade off.
  - Full-resolution sampled mask in New mode (640x360 `F415/F42C` surfaces also 2x to
    1280x720) plus a cheaper aligned receiver rewrite (3 depth fetches instead of the 3x3
    neighborhood, since 1280x720 mask pixels align with 1280x720 depth texels):
    `bench rec 120` at `outset_flicker_clean`: stability **33.34/33.33 ms (30.0/30.0 fps)**
    vs New full-res mask **46.63/47.18 ms (21.4/21.2 fps)**. The full-res mask cuts fixed-point
    flips substantially (consistent with the earlier ~-55% result) but is far outside the
    30 fps gate even with the cheaper receiver; reverted.
- **Corrected conclusion:** authority replay `outset_flicker2` with wind truly disabled still
  shows the flicker/staircasing (idle 65, camera turn 225, walk 293 F415 flips); the earlier
  "tree shadow flicker is dominated by wind sway" entry only applies to the palm canopy's
  contribution to idle shadow-map churn. The remaining root cause is the screen-space shadow
  mask/receiver resampling on the fixed 640x360 grid plus the hard middle/far handoff (and a
  small remaining non-wind animated caster), not wind. Per the owner rule, resolution scaling
  / edge-only full-res refinement / blur / temporal accumulation are **NO GO** workarounds: a
  real fix must make the staircasing **static** (camera-phase-independent at fixed world
  points) and/or stabilize the cascade handoff, not make the moving staircase smaller.
