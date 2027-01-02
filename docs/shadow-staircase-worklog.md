# Shadow staircase motion fix — agent worklog

Goal (user): freeze the shadow-edge staircasing in world space so it renders in the same place
on the shadow edge regardless of player/camera movement. New implementation is the default
Shadow mode; Current shadow stability / New / Off in Dev tab radio.

Rules: no `decomp/` or submodule edits; no screenshots; no infinite testing loops; avoid
crashing deploys (console restart needs manual intervention). Work in New mode only
(`render::shadow_motion_fix()`), keep Stability/Off paths unchanged.

## Done and deployed (2027-01-01)
- Stage 0 radio: `ShadowMode {kStability,kNew,kOff}`, default New; `shadow_stability()` =
  shared baseline (mode != Off); `shadow_motion_fix()` = mode == New. Saved
  `switchShadowMode`; legacy `switchShadowStability` 0->Off, 1->New. Dev radio + `shadowmode`
  debug command. `[shadow] mode ...` startup log and `[shadow-filter] ... mode ...`.
- Stage 1 LOD map completely removed (all modes), `kTransVersion` 84, LOD shader/header/sampler
  slot/UI/debug/env/tests/docs removed. Off unchanged; Stability loses LOD too.
- Verified: host `area_sample: ok`; NRO built/deployed; console log `[shadow] mode new
  (migrated from legacy switchShadowStability...)`; `[shadow-filter] ... mode new ... 36923
  bytes`; no LOD; 30 fps; stock clocks; no crash. Old NRO backup `build/switch-dk/wwhd.before-mode-lod.nro`.

## Stage A+B implemented and deployed (2027-01-01)
- `area_sample.h`: `rewrite_shadow_area(..., bool fixed_world=false)`; fixed coarse kernel emits
  `wwhdShadowKernelCoarse` with fixed 5-tap `wwhdShadowBox5` in map-texel space for middle/far
  (no smax/smin footprint branch, no eigen-axis wide rotation, no blend thresholds). Receiver
  bias radius fixed 2.0 (gradient still from screen derivatives).
- `shaders_dk.cpp`: passes `render::shadow_motion_fix()` as `fixed_world`; `[shadow-filter]`
  logs `kernel world-fixed|footprint`.
- `shadow_crop.h` + `interp_fx.cpp`: New mode anchor fixed once at world origin `(0,0)`
  (`shadow_crop_anchor_world`), never follows near-plane centre/side change; New mode frozen
  side/depth (`shadow_crop_apply_frozen` / `_depth_frozen`) grows only when slice no longer
  fits, never shrinks.
- `interp_fx.cpp`: New-mode split/fade freeze per surface/env with recapture bands (splits
  middle/far > +10%+10 or < -20%-10; fades >20%); pass-2 frozen split substitution in
  `hook_02736C10`; `[shadow-freeze]` logs on recapture. Stability/Off keep blend/live paths.
- Host tests: `area_sample: ok` (fixed kernel shape test), `shadow_crop: ok` (world anchor +
  frozen side/depth tests).
- Stage A deployed: boot log `[shadow] mode new ... baseline on, new fix on`, embedded shaders
  ok, stock clocks, no crash. Stage B/B2 built/deployed; title-screen log showed
  `[shadow-freeze] ... splits ...` and fades on scene entry, no crash. Shadowtrace enabled for
  user visual test.

## User visual test 1 (Stage B2)
- User: "nothing is improved. Staircasing still moves the same."
- Trace analysis (`build/shadowtrace_after_stageb.txt`, build/analyze_trace.py):
  - During walk: splits unique `30.0,1000.0,3425.0,14000.0`, fades unique
    `1400.0/0.0050,2455.0/0.0010` (frozen); crop side `8192` middle / `35733.758` far
    constant; depth same; `C` fullC moves continuously (window), side/usedDepth constant.
  - Link walked ~685 units in x/z over 2191 steps; window translation cp changes whole texels.
  - Log ring showed `[shadow-freeze]` recaptures at 10% band earlier during play (e.g.
    splits 485->539->627...); widened to 35% +50 / -35% -50 (fades 50%).
  - **Key bug found:** log showed only `[shadow-filter] ... mode off, kernel footprint` (from
    user toggling mode Off/New); the New `kernel world-fixed` variant was never logged. Root
    cause: Stage A changed the mask source rewrite without changing `keyFor`/`kTransVersion`
    after Stage 0, so the saved translation record (old glslHash + old DKSH in shadercache)
    was reused and the old footprint kernel was active. Fix: bump `kTransVersion` 84->85.
- Also widened split/fade recapture bands to avoid seam/scale churn during normal walking.

## Stage C (near pass + cache invalidation, building now)
- User also reported the **near pass** has moving staircasing.
- Near cascade uses game mode 1 (`GetProjectionWithView` -> CameraOverride::applyWithReference
  with camera view as reference), so its light-view up vector and shadow-map grid rotate with
  the camera. In New mode `hook_027987BC` now patches surface view 0 `mMode` to 2 before
  `updateShadowSurface`; near then uses fixed sun-axis light view (world-fixed) through the
  existing mode-2 full-slice crop/hold/world-anchor path. `hook_027C8270` uses `nearPixels`
  (2048) as map width/snap for the near context (`nearCtx` tracked from surface views like
  far ctx).
- Fixed kernel now also applies to near: single center compare (sharp, no screen footprint
  branch) with fixed bias radius 1.0; coarse middle/far fixed box5 radius 2.0.
- Recapture bands widened: split middle/far 35% +50 / 65% -50; fades 50%.
- kTransVersion 85 for the Stage A source rewrite (translation cache record reuse had hidden
  the new kernel in the previous test; log only showed mode off kernel footprint).
- Host tests updated for near fixed kernel; rebuild/deploy next, confirm log line
  `[shadow-filter] ... mode new, kernel world-fixed`, then ask user visual retest.

## Reset (user instruction 2027-01-01)
- User rejected Stage D (5x5 blur too much, staircase still moves) and forbade alternative
  fixes; wants the exact root cause of the staircasing moving along the shadow edge, proven by
  instrumentation, not guessed.
- Cleaned New mode back to the shared stability baseline (radio stays, Stage 0/1 stay; Stages
  A-D experiments removed from runtime/tests; kTransVersion 87). Host tests pass.
- Spawned Muse Ember 1.1 Free subagent (session ses_d2cf40cdaffeu60BMSagOg3dJu) for an
  independent code-only root-cause/instrumentation report.
- Next: build numeric instrumentation (no screenshots) that retrieves the staircase movement
  from actual shadow rendering and identifies the responsible variable, then implement the
  exact fix in New mode.

## Raw-primary mask bypass: rejected (2027-01-01)
The earlier claim that the game's screen-space mask softening chain was the proven root cause was
wrong. The bypass (skip the mask Gaussian/shrink/enlarge draws and feed the raw primary mask to
materials in New mode) was deployed and player-tested: it removed blur, exposed more visible
staircasing, and did **not** stop the staircase motion. It was removed from the code; the Deko
mask chain is the game's chain again in every mode. The probe/state-ring/diagnostic infrastructure
is kept for the investigation.

## Actual root cause and fix (2027-01-02)
- Cascade 0 (near) uses the game's mode-1 projection (`GetProjectionWithView` ->
  `CameraOverride::applyWithReference` with the camera view as reference), so its light-view axes
  rotate with the camera orientation. Middle/far use the fixed sun-axis view (mode 2) and their
  matrices/content are world-stable under the stability baseline.
- Probe state-ring evidence at Outset (`build/rot_base.bin`, camera orbit, same camera view):
  near matrix rows rotate 23.72 deg between frames while middle/far rows stay fixed; a fixed
  world point's near-map texel coordinate moves by fractional texels (96.958, 18.470 px) because
  the near map is re-rasterised on a rotating grid. In `build/wf_walk.bin` / `build/out_walk.bin`
  Link walking changes the camera view direction by 1.27-2.35 deg per 8 steps and rotates the near
  grid too. This is the game's own near pass (why Cemu shows it as well). Fixed-world raw mask
  changes were largest in cascade 0 (`build/wf_walk.bin` L0 mean 7.84/255, max 255; `out_walk`
  L0 mean 8.54/255). The mask-chain bypass did not touch this map projection, so it could not
  stop the movement.
- New fix (`render::shadow_motion_fix()` only; Stability/Off unchanged):
  `hook_027987BC` sets cascade 0's matrix mode to 2 before `updateShadowSurface`, making
  `updateShadowView` use the fixed sun-axis light view (`GetProjectionWithAxis`). `hook_027C8270`
  tracks the near context and passes mode 1 to `configureProjection`, keeping the near tight
  rectangular fit instead of the coarser mode-2 full-slice square; the existing near extent hold,
  whole-texel translation snap and depth hold/snap then operate in fixed light space.
- Verification capture `build/nearfix_rot.bin` (same Outset orbit): near matrix row angles 0.0,
  world texel size unchanged (0.3539 x 0.5005), fixed world point near-map delta exact integer
  (29, -114) texels; near map content matches after that integer shift and D16 depth step
  (10,262/10,721 occupied samples within 3 LSB; remainder at caster edges/animated foliage).
  Stock clocks CPU 1020 / GPU 384 / memory 1331 MHz, no crash, New mode restored. Visual
  confirmation by the player pending.

## Evidence boundaries
- One build + one deploy + one bounded log check per stage; no repeated polling/screenshot loops.
- Player visual confirmation may be requested at stage boundaries (user allowed).
- Current console: 192.168.100.18:6543, forwarder reload works, last seen stage sea_T.
