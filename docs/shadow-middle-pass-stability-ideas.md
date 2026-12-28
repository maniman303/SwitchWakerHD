# Middle-pass / crop stability: research, implementation and host-grid history

Status: **research, design and implementation record (updated 2026-12-28)**.
Stage 0/1 (stable full-slice crop geometry, rotation-invariant side, hold policy) and the later
stability set (diameter side, held light-space depth span, near mode-1 grid snap/extents,
coarse-layer box, fixed world-space bias) are implemented and console-verified under the Dev
tab's **Shadow stability improvements** and the Picture tab's **Consistent shadow detail**.
This page merges the former `shadow-middle-pass-plan.md` (crop-size analysis, host-texel
lattice, deadband history) into the stability design/implementation record.

Current reference: [shadow-system.md](shadow-system.md). Related:
[shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md) (untested
ideas + new directions),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (pipeline/mask/filter),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md) (grazing footprint/filter history),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md) and
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md) (near/middle
detail mismatch, tight crop, crossfade, bias),
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md) (receiver
center-depth/normal fix), [shadow-stabilization-plan.md](shadow-stabilization-plan.md)
(active stop-at-each-gate plan).

> **Test-scene rule:** a sea save with almost no shadow casters is not evidence about
> middle-pass shadow stability. Use **Outset village/beach** (trees, bushes, rocks, sloped
> ground, town silhouettes) for any console/Eden check or `shadowtrace` capture.

---

## 1. Executive summary

Earlier work established real facts (mode-2 crop origin quantization, orientation-dependent
footprint, minification aliasing, near/middle detail mismatch). The remaining middle-pass
instability is **not** explained by a single filter or the crop origin alone. The original
model had four false/untested assumptions:

1. **"The crop-side hold stops the map from resizing."** It only stopped *shrinking*; growth
   was immediate on every ladder step. The tight side was also camera-orientation dependent,
   so it grew repeatedly as the camera turned and as the camera-derived `far` split rose.
   Every growth re-rasterises the whole middle map at a new texel scale.
2. **"A square of `1.06 * maxExtent` centred anywhere covers the footprint."** False: it only
   covers if the centre is within `0.03 E`. The game centres on **clipped** caster bounds
   (`mWorkspace` after `aglShadowClipAffineBounds`) while the tight side came from unclipped
   `mCorners`.
3. **"The middle map is only minified."** At Default 1024 the texel is ~3-10 world units and
   is often **magnified** relative to a 960x540 mask pixel; the footprint filter bypassed at
   `smax <= 2`, leaving raw 2x2 PCF + dither + low-res mask chain.
4. **"Depth scale changes with yaw are secondary."** The orbit trace shows `cp[10]` depth
   span changing ±11-20% while turning in place even with the crop side held. The game's
   caster polygon offset is normalized depth, so its world reach breathes with the span.

Proposals S1-S6 were ordered by expected impact/cost:

- **S1 (zero GPU):** orientation-stable crop side and rare resizes (rotation-invariant side,
  coarse ladder + growth headroom, two-sided hysteresis).
- **S2 (zero GPU):** crop centre, side and depth from the **unclipped frustum slice**
  (`mCorners`), not scene caster bounds; verify coverage.
- **S3 (zero GPU):** constant world-space caster bias + held light-space depth range.
- **S4 (small shader cost, middle/far):** minimum filter footprint for magnified coarse layers.
- **S5 (small shader cost):** measure `mNoiseWidth` then normalize dither world radius.
- **S6 (secondary):** receiver-side stability and 60 fps split/cull alignment.

Later work added the **receiver center-depth/normal fix** (snapshot:
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md)) and the fixed
**box5** lookup kernel for thin moving casters (see [shadow-system.md](shadow-system.md)).

---

## 2. What is actually different about the middle cascade (verified in source)

| Property | Cascade 0 (near) | Cascade 1 (middle) | Evidence |
|---|---|---|---|
| Projection mode | mode 1 (`fitProjection` + tight rectangle) | mode 2 (`mCropEnabled`, square side `mWorkspace.mDiameter`) | `hd_layer_shadow.cpp:640-641`, `ShadowProjection.cpp:50-109` |
| Light view orientation | `GetProjectionWithView` (`applyWithReference`): up from camera view forward, map axes rotate with camera | `GetProjectionWithAxis` (`applyWithUp`): fixed `sShadowProjectionAxis` | `ShadowPlaneUpdate.cpp:21-24`, `ShadowCameraOverride.cpp:93-145`, trace `M` rows |
| Crop side | no square; mode-1 fit recomputes bounds each pass | `mWorkspace.mDiameter` (3D far-plane diagonal); port uses rotation-invariant 3D diameter × 1.06 + hold | `GeometryProjection.cpp:497-569`, `interp_fx.cpp` `hook_027C8270` |
| Crop centre | projected workspace bounds centre | same, but game workspace clipped to caster bounds before `configureProjection`; port patches full-slice centre snapped to host grid | `ShadowBoundsCollection.cpp:36-88`, `ShadowPlaneUpdate.cpp:26` |
| Depth bounds | from projected workspace | game uses clipped workspace; port uses full-slice z bounds with held diameter span | `ShadowProjection.cpp:90-106` |
| Origin snap | none in game; port snaps to host texels | `quantizeDown(translate, hostMapPixels/2)` = whole host texels | `hook_027C8270` |
| Caster bias | one polygon offset for all cascades (`mFadeDistance=3`, `mDistance=80`, normalized depth) | world reach scales with depth span and texel; port normalizes to world reference | `hd_layer_shadow.cpp:719-722`, `deko/draw.cpp`, `shadow_bias.h` |
| Map texel (Default 1024, normal band) | ~0.7-1 world unit | ~3-10 world units (mode-2 square ≈ 2.35×far) | `shadow-near-middle-detail.md` §2.3 |

Consequences when `used` changed: a 4.4% ladder step moved texel centres up to ~22 texels at
the map edge, re-rasterising every caster; a new grid re-quantises thin foliage; depth span
changes breathe bias and D16 quantisation.

---

## 3. Remaining mechanisms, ranked (with evidence)

### M1. Crop-side growth re-rasterises the middle map (primary)

The old hold grew immediately (`if (need > held) held = ladder(need)`), while `need` varied with
camera yaw/pitch (±25-30% around the sun) and band changes. Traces (`session-2024.log`,
`off.log`, `final-run.log`) show repeated growth across ladder steps and reset on each band
change. Fixes: S1 rotation-invariant side + coarse ladder/headroom, S2 full-slice geometry.

### M2. Crop centre/depth from clipped caster bounds; tight-margin coverage gap

`collectProjectedBounds` clips `mWorkspace` to scene caster input bounds before
`configureProjection`; crop centre/depth were therefore content-dependent and could shift or
cut receivers. The 1.06 margin only guarantees coverage if the centre is near the slice
centre. Fix: S2 full-slice centre/side/z patched into `mCroppedProjection` before
`mSecondProjection` is composed.

### M3. Depth-range / caster-bias breathing in normalized depth

Trace orbit steps 4585-4845: `cp[10]` (2/span) changed ~±11% (`9270 -> 8073 -> 10062`) while
turning in place; normalized `3/80` world reach moved with it. Fix: S3 fixed world-space bias
reference + held depth span (both landed).

### M4. Magnified coarse map + filter bypass at `smax <= 2`

At Default middle (1024 over ~1400-3400 band), a texel is ~3-10 world units while a mask
pixel is ~1-3 world units; the middle map is often magnified. The footprint filter bypassed
and the game's 2x2 PCF + dither + mask chain produced staircase. Fix: S4 minimum coarse
support (implemented 3x3 box, then box5 near/middle).

### M5. Dither world-space radius unmeasured (closed by measurement)

Mask dither offset is `0.01 * mNoiseWidth` in normalized shadow UV, so world radius scales
with crop side. The trace `N` row measured **`mNoiseWidth = 0`** on console (2026-12-23), so
dither offsets are zero and S5 was skipped. Dither is not a stability contributor in this
build.

### M6. Receiver reconstruction at silhouettes/grazing normals (secondary; fixed)

The mask originally reconstructed the receiver from a 2x2 gather corner + farthest depth;
at silhouettes and grazing angles this gave a screen-fixed error field. Fixed under
**Shadow stability improvements** by `rewrite_shadow_receiver` (3x3 `texelFetch` bilinear
center depth + rebuilt normal); details in
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).

### M7. 60 fps split/fade interpolation vs cull job (open)

`hook_027987BC` draws blended splits while worker cull job `027C93A8` culls against 30 Hz
splits; casters near a band edge can be missing for a pass. A/B with
`WWHD_INTERP_SHADOW_SPLIT=0`; fix by sharing drawn splits or culling the union of
before/after bands.

---

## 4. Ideas S1-S7 (design and verdicts)

### S1. Stop the middle map re-rasterising on camera orientation / slow band growth

Make `used` constant across yaw/pitch and small band changes. Two parts:

1. **Rotation-invariant side** instead of live tight AABB:
   - game `mWorkspace.mDiameter` (max corner-to-corner distance) is invariant under camera
     yaw/pitch for a fixed band; loses ~10-15% linear density vs tight;
   - yaw-invariant support bound (max over horizontal azimuth of slice width along each light
     axis from 8 corners) keeps some tight gain, independent of yaw; pitch still changes the
     slice tilt, so combine with hold/headroom;
   - do not use live tight side as shipped side if yaw churn remains.
2. **Coarse ladder + growth headroom + two-sided hysteresis:** e.g. 4-8 steps/octave,
   `held = ladder(need * headroom)` with headroom 1.10-1.25, grow only past held, keep shrink
   deadband/window. Trade coarser texels for zero resizes in a normal route. Do not reuse the
   old wide split hold.

**Implemented:** split=headroom policy now uses 8 steps/octave, headroom 1.25, shrink deadband
6 steps (~41%), window 45 steps, side need = slice 3D diameter × 1.06; depth headroom 1.5,
window 90 steps, need = `max(slice.depth, diameter)`.

### S2. Crop geometry from unclipped frustum slice

Project 8 `mWorkspace.mCorners` through `mTransform` and `mProjection` to get full-slice
x/y/z bounds; patch `mCroppedProjection` rows 0/1/2 to full-slice centre, held side and held
depth before `collectProjectedBounds` composes `mSecondProjection`; update
`mCropOriginX/Y`/`mCropSpanX/Y`; restore `mDiameter`. **Implemented** in
`hook_027C8270` + `gfx/shadow_crop.h` (`shadow_crop_slice_bounds`,
`shadow_crop_patch_projection`, anchor/snap). Verify cull uses same crop; both TV/GamePad
contexts handled per context.

### S3. World-space caster bias and stable depth range

- **Implemented:** `shadow_bias.h` per-slice atomics; constant term from fixed world-space
  reference (`kShadowBiasReferenceSpan = 790`) under stability (near-relative fallback when
  off); slope term geometry-derived (`nearPixels/1024`, middle side ratio ×
  `basePixels/1024`) because a fixed slope caused terrain-angle acne; far uses middle slice's
  normalized scale under consistent detail; receiver-plane bias supplies 2-LSB D16 floor.
- **Implemented:** light-space depth span held per context, centred on current full-slice z
  bounds with held span, patched into row 2.

### S4. Per-layer minimum filter footprint

Coarse layers get a minimum fixed box even when magnified (`smax <= boxLimit - 0.5`), blended
over one `smax` texel into the footprint kernel. **Implemented** as fixed 3x3 box for
middle/far, then extended by commit `250798f4` to `wwhdShadowBox5` (9-tap 5-texel tent) for
near/middle `smax <= 4` under stability; far still 3x3 box up to `smax <= 2.5`. Details in
[shadow-system.md](shadow-system.md) §4.

### S5. Dither world-radius normalization (closed)

Measure `mNoiseWidth` first. Measured **0** on console (`[shadow-trace] N noiseWidth=0`), so
no dither change shipped. Keep `N` trace row for future checks.

### S6. Receiver-side stability (partly implemented; twin path open)

- Mask receiver center-depth/normal fixed under stability (see pivot doc).
- Depth-aware mask-chain twins (`render::shadow_edges`/`shadow_rims` in `area_sample.h`) exist
  for Vulkan only, not wired to deko/Switch.
- Normal-offset clamp/removal was ablation-tested with little change at steep angles; do not
  remove blindly on rough rocks/bushes.

### S7. Align 60 fps split interpolation with the cull job

Same as M7; CPU-only; test `WWHD_INTERP_SHADOW_SPLIT=0` on Outset at 60/40 fps.

---

## 5. Why these are not repeats of failed attempts

| Earlier attempt | What was wrong/incomplete | New difference |
|---|---|---|
| Windowed peak hold + 12-step shrink deadband | Only held decreases; growth immediate; tight side yaw-dependent; centring used clipped bounds | S1 orientation-stable side + headroom; S2 full-slice geometry |
| Split hold (30/1000/3425/14000) | Widened middle band; every texel coarser; picture visibly worse on console | S1/S2 keep splits/fades/layout unchanged |
| Global wider filter box / adaptive loops | Blurred near, under-covered grazing, 1-texel loop destroyed fps | S4 only small floor on coarse/magnified pixels; fixed kernels later |
| Footprint filter as only fix | Bypassed at `smax <= 2`, the magnified middle regime; cannot fix map re-rasterisation | S1/S2 fix map; S4 covers magnified coarse; S5 only if dither nonzero |
| Host-texel origin snap as grid fix | Correct phase only while `used` constant; fractional guest/host ratio re-phased map | S1 keeps `used` stable; snap uses host map width |
| "Square `mDiameter` is problem, tight crop strictly better" | Tight side had ±25-30% yaw churn and 3% margin invalid if centre off | S1 stable diameter/support + headroom; S2 full-slice centre |
| "Depth scale changes secondary" | Trace showed ±11-20% span change in place; bias breathing | S3 fixed reference + held depth span |
| Wide split/layout experiments | Targeted wrong layer; widened far layout | Work targets cascade 1 map sampling |

---

## 6. Performance assessment

| Idea | GPU cost | CPU cost | Main risk |
|---|---|---|---|
| S1 stable side/ladder/headroom | none | few floats per pass | up to headroom coarser texels; coverage |
| S2 full-slice crop/patch | none | project 8 corners + patch matrix | matrix patch must precede `mSecondProjection`; cull planes; both contexts |
| S3 world bias / held z | none | few floats | bias calibration vs acne/peter-panning |
| S4 per-layer minimum filter | small mask shader cost on magnified coarse pixels | none | softer middle; measure with `perf_test.py` |
| S5 dither normalization | few ALU mask | none | only after measuring `mNoiseWidth` |
| S6 receiver / twins | shader work | none | scope creep |
| S7 split/cull alignment | none | small copy/union per pass | cull band correctness; A/B at 60 fps |

S1-S3/S7 are CPU-only; S4/S5 need stock-clock clock check and `perf_test.py` if kept.

---

## 7. Measurement and verification plan (Outset village/beach)

No sea/title saves for shadow evidence.

### 7.1 Offline/source checks

1. Re-read `shadow_crop.h`, `interp_fx.cpp`, `ShadowBoundsCollection.cpp`,
   `GeometryProjection.cpp` to confirm growth/hold policy and full-slice vs clipped bounds.
2. Add debug-only diagnostic (off by default) logging `need`, `used`, `game`, band far,
   full-slice vs clipped centre/extents and coverage offset `|centre_clipped - centre_full| /
   side`; run in Outset to quantify M1/M2.
3. Measure `mNoiseWidth` / `uf_remappedPS[19].x` once (done: 0).

### 7.2 Decisive A/Bs on console (Outset village/beach)

Use `shadowtrace` on with `mark` at observation points; test TV and GamePad surfaces if possible.

1. **S1 diagnosis:** debug-only freeze middle crop side to first value (accept clipping as
   diagnostic) while walking/turning. Prediction: if M1 dominates, middle boil drops sharply
   and `[shadow-crop]` lines disappear; residual points to M3/M4/M5.
2. **S1 proper:** rotation-invariant side (diameter/support bound) + coarse ladder/headroom;
   verify no `[shadow-crop]` during normal walk/turn, no clipped casters/receivers, compare
   middle detail.
3. **S2:** full-slice centre/side/depth patch; verify coverage at edges and no centre/depth
   jumps when actors/grass enter bounds.
4. **S3:** constant world-space bias + held z; check edge offset/contact on rocks/bushes/ground
   and acne/peter-panning.
5. **S4:** per-layer filter floor; A/B in Outset; check near sharpness unchanged; run
   `perf_test.py` with clocks verified.
6. **S5:** only if `mNoiseWidth != 0`; check penumbra look/stability.
7. **S7:** `WWHD_INTERP_SHADOW_SPLIT=0` at 60/40 fps; check band-edge caster pops.

### 7.3 Acceptance criteria

- Middle shadows stable while walking/turning/changing camera height on Outset; `[shadow-crop]`
  only on genuine layout changes.
- No shadow clipping/missing casters at map edges; TV and GamePad match.
- No acne/peter-panning regression; near sharpness unchanged by S4.
- Performance unchanged for S1-S3/S7; S4/S5 measured at stock clocks.

---

## 8. Code pointers

- `runtime/src/gfx/shadow_crop.h` — slice bounds/diameter/stable side, ladder/hold/headroom,
  projection patch, near mode-1 extent hold and ortho translation snap.
- `runtime/src/interp_fx.cpp` — `hook_027C8270` crop patch/holds, `hook_027987BC` split
  blend, `hook_027FB678` fade blend, `update_shadow_bias_scales`.
- `runtime/src/gfx/shadow_bias.h`, `runtime/src/gfx/deko/draw.cpp` — per-slice polygon-offset
  scaling.
- `runtime/src/gfx/area_sample.h` — footprint filter, crossfade, receiver rewrite,
  `wwhdShadowBox5`; `runtime/src/gfx/deko/shaders_dk.cpp` — mask config/key/`kTransVersion`.
- `runtime/src/shadow_trace.{h,cpp}` — `S/V/B/M/C/N` trace rows.
- Decomp reference: `hd_layer_shadow.cpp`, `agl/ShadowProjection.cpp`,
  `ShadowBoundsCollection.cpp`, `ShadowPlaneUpdate.cpp`, `ShadowCameraOverride.cpp`,
  `GeometryProjection.cpp`.
- Addresses/offsets: [shadow-system.md](shadow-system.md) §6.

---

## 9. Implementation record

### Stage 0/1 (started 2026-12-22)

Implemented: `shadow_crop.h` `ShadowCropBounds`/`shadow_crop_slice_bounds`,
`shadow_crop_stable_side` (originally max-over-yaw width × 1.06, superseded by 3D slice
diameter), `shadow_crop_update_anchor`/`shadow_crop_snap_center`,
`shadow_crop_patch_projection`; hook `027C8270` full-slice patch/rows 0-2 and trace `C` row;
`shadow_crop_test.cpp` updates. Checks: `shadow_crop: ok`, `area_sample: ok`, native NRO
built, console Outset verification (camera turn/walk at constant band: zero `[shadow-crop]`
lines, constant held side; 5 s uphill changed band far 1395->~3425 and caused 3 growth resizes
`4466.7 -> 5792.6 -> 7512.1 -> 9742.0`, coverage max 0.85, 30 fps reported). Remaining:
`mNoiseWidth` measurement, freeze-scale A/B, Stage 2+.

### Next stability set (started 2026-12-23)

Trace review of `verify_move3.log`/`verify_final3.log` found:

1. Near mode-1 translation `cp[3]/cp[7]` changed continuously while walking (~0.7 host
   texel/step); fixed by snapping fitted x/y translation to whole host texels
   (`shadow_crop_snap_ortho_translation`, side expansion `1+2/N`).
2. Middle/near depth span changed with camera yaw/pitch at constant side (e.g. 1.4k..3.2k in
   place, ~6% uphill); fixed by holding depth span per context.
3. Side-lit face-on views had magnified middle map (`smax < 2`, e.g. 0.68/0.13); fixed by
   coarse-layer 3x3 box floor under stability (`kTransVersion` 23 -> 27 for gate).
4. Dither world radius would be 3-4x wider in middle/far if nonzero; trace `N` row measured
   **mNoiseWidth = 0**; S5 skipped.

"Side-lit face-on walking/running" rationale: when sun shadow direction is near a right angle
to camera view, shadow edge runs roughly parallel to screen horizontal and its normal is
aligned with view direction; camera sees edge face-on; translating camera sweeps edge across
screen, making grid phase/bias/reconstruction/dither noise visible at walking speed. Same
terms are less visible when sun is in front/behind. Trace evidence: walking changed near fit
translation ~0.7 texel/step; depth span changed up to ~2x turning; middle magnified at
`0.68/0.13` and `1.35/0.17` at steps 1200/1260; `mNoiseWidth=0`.

Also changed side from yaw-invariant projected width to 3D slice diameter (invariant under
yaw/pitch/roll, within ~3% of previous side). Files: `shadow_crop.h`, `interp_fx.cpp`,
`shadow_trace.{h,cpp}`, `area_sample.h`, `shaders_dk.cpp`, tests, docs. Checks:
`shadow_crop: ok`, `area_sample: ok`; offline DKSH compile at 1024/2048: 0 failures; NRO
built. Console (Outset, `verify_next2.log`, `verify_next_final.log`):
`[shadow-filter] ... 8 taps x 2 minor rows, 1.00x, map 1024, 2 calls rewritten, crossfade 10%,
coarse box on, 26775 bytes`; `N noiseWidth=0`; near/middle depth spans held; near fit
translation moved in whole-texel steps; middle side held, coverage max 0.764; 0 failed
shaders; remaining near fit scale (fixed later), stock-clock perf, visual confirmation.

### Shadow stability A/B dev option (2026-12-23)

Single Dev-tab checkbox **Shadow stability improvements** (`switchShadowStability`, default on,
behind **Show developer options**, debug `shadowstability [0|1]`) gates the `79ad3cd`/`df12cfd`
work together: mode-2 full-slice crop geometry, side/depth holds and grid anchor; near mode-1
grid snap/depth hold; coarse-layer minimum 3x3 box. Does not gate earlier crossfade/bias
scaling (Consistent shadow detail), split range guard, or older always-on fixes (host map
origin snap, far-cascade mode-2 projection, footprint filter, 60 fps split/fade interp).
Toggling logs `[shadow] stability improvements on/off`, clears crop state, invalidates shader
variants (`coarse box on/off`). Console `verify_stability_toggle.log`: deployed, toggled off/on,
`0 failed` shaders. Files: `renderer.{h,cpp}`, `switch_renderer.h`, `deko/backend.cpp`,
`shaders_dk.cpp`, `area_sample.h`, `interp_fx.cpp`, settings/overlay/debug, tests, docs.

### Depth-span hold fix and rotation-invariant depth need (2026-12-25)

At fixed band far (3435/3425) middle context ping-ponged `depth span 8933 -> 4466 -> 5792 ->
8192`: old hold reset peak every 45-step window, shrank to tight ladder, then yaw/band rise
grew it back. Light-axis z extent itself changed ~2x while turning in place at fixed band
(middle needs ~1421..3165 at band 1395 in scripted Outset rotation/walk).

Changes: hold counts **consecutive** logic steps below shrink deadband (no window-boundary
reset), shrink lands on headroom ladder; depth uses `depthHeadroom=1.5`, `depthWindowSteps=90`,
side keeps 1.25 / 45; `ShadowCropBounds::diameter` = projected slice max corner-pair distance,
used as both mode-2 and near depth need `max(depth, diameter)` (invariant under yaw/pitch/roll;
D16 step remains far below cascade texel sizes). Tests in `shadow_crop_test.cpp` (consecutive
low, non-consecutive dips, headroom shrink, observed 4216/6152 oscillation, rotation
invariance). Gated by **Shadow stability improvements** (and uniform for near/middle via
`stability = shadow_uniform() && shadow_stability()`).

Gate 1 follow-up (2026-12-25): near mode-1 fitted x/y extents held per-axis from full-slice
projected bounds (`shadow_crop_apply_x/y`, `shadow_crop_patch_projection_xy`) on tight 1.0
headroom ladder, preserving snap and depth hold. Checks: tests pass; NRO built/deployed. Console
scripted turn/walk: near/middle `cp0`/`cp5`/`cp10` each one unique value over 409 rows;
`shadowstability 0` restored live near fit (54/53/54 unique) and logged `far crossfade off,
coarse box off`; 0 failed shaders, stock clocks. Far `cp10` still varied by design then (later
fixed). Player visual check pending.

Post-fix Outset scripted rotation/walk: `[shadow-crop]` events 18 before (14 middle depth
changes incl. ping-pong) -> 5 after load (load resets per context + one middle resize on band
change); 84-row `B` trace `cp0`/`cp5`/`cp10` one unique value per context; 0 failed shaders;
stock clocks (CPU 1020 / GPU 384 / memory 1331 MHz). `shadow clear 2048x2048` ~0.8-0.9 ms;
`shadow 2048x2048` ~1.8-2.8 ms.

---

## 10. Consolidated crop/hold and host-texel lattice history (from former `shadow-middle-pass-plan.md`)

> Historical record (2026-12-03..2026-12-22). All Shadow details modes, Shadow filtering,
> Shadow fit and Shadow passes described there were removed; current system is Default-only
> plus Shadow maps. See [shadow-system.md](shadow-system.md).

### 10.1 The middle-pass boil model

Before the 2026-12-22/23 fixes the user reported middle-pass boiling in motion, inside
cascade 1, not at a seam. Cascade 0 near was measured static (origin `-3288.294` constant,
scale `0.000291578763`, drift 0.0 ppm); cascades 1/2 mode 2 stepped origin by whole texels but
scale drifted ~0.9-4.3e6 ppm (up to ~1.9x/s) because the crop side came from the camera band.

Band formula (`calculateShadowRanges`): `middle = clamp(2.5*|eye-target| - 4*heightAdjustment,
300, 1000)`, `far = middle + clamp(2.5*(middle-30), 500, 2500)`, `near=30`, `depth=14000`,
`heightAdjustment = clamp(-2*height, -100, 900)`, `height = mHeight + mHeightOffset - 70`.
Boom moves `middle` 2.5 per unit; height moves it 8 per unit. Mode-2 square side is the far
plane diagonal `2*far*tan(fovy/2)*sqrt(1+aspect^2)`, proportional to `far`; world/texel
follows the camera. A frozen map grid makes thin casters flip binary on/off as camera moves.
The old hold/quantize and tight-side proposals were A/B'd; fixes A/B/C were implemented then
superseded by the full-slice stable-crop work above.

### 10.2 Host-texel origin lattice (2026-12-22 finding)

Root cause of walking-speed waves: mode-2 origin `quantizeDown` used guest
`dimensions->mWidth/2 = 512` steps; with host map `N_host = 1024 * modeFactor * playerScale`,
one snap step is `N_host/1024` host texels. Fractional ratios re-phase the world grid whenever
the crop centre steps:

| Mode | factor | maps 0.5x | maps 1x | maps 2x |
|---|---:|---:|---:|---:|
| Default | 1.0 | 512 (0.5 bad) | 1024 (1, ok) | 2048 (2, ok) |
| Continuous | 3.5 | 1792 (1.75 bad) | 3584 (3.5 bad) | 4096 (4, ok) |
| Continuous+ | 4.5 | 2304 (2.25 bad) | 4608 (4.5 bad) | 4608 (4.5 bad cap) |
| Detailed | 4.0 | 2048 (2, ok) | 4096 (4, ok) | 4096 (4, ok) |

Fix (implemented, always-on for scaled maps): `hook_027C8270` temporarily substitutes
`render::shadow_map_pixels()` into `ProjectionDimensions_l` before calling original, restores
guest values after; logs `[shadow-fit] map quantize 1024 x 1024 -> N px (host shadow map texel
grid)`; at 1024 no-op. Verified on console: `[shadow-fit] map quantize 1024 x 1024 -> 4608 px`
line; near shadows improved a lot, far shadows in same pass still waved.

### 10.3 Other candidates checked (secondary)

1. Sun direction recomputed from camera-relative sun positions: world coords up to ~-200000
   lose at most ~1 f32 ULP (~2e-7 rad), far below a texel; constant tiny bias, not the walking
   re-grid.
2. Crop depth range / normalized caster offset: band/depth-driven drift, not the x/y lattice;
   addressed later by held depth span + fixed world bias.
3. Mask matrix / receiver cancellation f32 error ~1e-6 UV (~0.01 texel at 4096), too small.
4. Caster animation/sway/dither: ruled out (freezing sway unchanged; dither measured 0 later).
5. Origin quantization window: whole-texel steps at integer ratios preserve world-anchored
   raster; fractional ratios needed the host snap fix.

### 10.4 Tight crop side deadband (2026-12-21 console finding)

Continuous+ session had 61 `[shadow-fit] crop side A -> B` lines; game diagonal constant
10351.7 at band far 4395, but tight side varied ~7804..10265 (±30%) as camera turned around
sun. Old `shrinkSteps=2` (8.3% deadband) shrank after 1.5 s and regrew immediately, moving
texel centres up to ~90 texels at map edge on a 4% side change; near much better, far waves.
Fix: `shrinkSteps` 2 -> 12 (deadband factor `2^(-12/16)=0.594`, ~41%), window 45 steps, growth
immediate; observed yaw oscillation `7804..10265` caused 0 resizes after settling; real drop to
4000 shrinks after window. Later superseded by 3D diameter side + headroom 1.25.

### 10.5 Old fixes/pitfalls worth keeping

- Fixed per-cascade regions (BlueWake 1250/5000/20000) were rejected: cascade 2 models-only
  means pinning band loses world shadows beyond pinned far; pinning large spreads map and made
  picture worse.
- Snapping cascade 0 origin was unnecessary before receiver fix; near pass needed lookup
  fix and later receiver-fix + extent hold.
- Fixed global lookup boxes / footprint-scaled sparse kernels rejected (see
  [shadow-far-edge-waves.md](shadow-far-edge-waves.md)).
- `invalidate_shader_variants()` needed when map scale/mode changes because mask bakes map
  width/config into variant key and draw memo held old `Shader*`.
- 60 fps split blend changes crop size every displayed frame (twice the 30 fps rate); not the
  cause, but part of resize rate.
- Host snap in `hook_027C8270` is deko-only; Vulkan/Metal/GL need their own
  `shadow_map_pixels` exposure before relying on it.
