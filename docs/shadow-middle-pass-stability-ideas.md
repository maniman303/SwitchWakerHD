# Middle-pass shadow stability: new directions after the near/middle work

Status: **research, design and implementation record (updated 2026-12-23)**. Stage 0/1
(stable full-slice crop geometry, rotation-invariant side, hold policy) is implemented and
console-checked; the next stability set (diameter side, held light-space depth span, near
mode-1 grid snap, coarse-layer minimum filter box) is implemented, console-deployed and
log-verified. The console trace `N` row measured `mNoiseWidth = 0`, so the dither is zero in
this build and S5 dither normalization was skipped. This page re-checks the middle cascade's
remaining "waving"/instability after the existing fixes (host-texel origin snap, tight crop
side + windowed hold, footprint filter, near/middle crossfade, and the in-progress near/middle
caster-bias scaling), lists the assumptions in the earlier root-cause model that do not hold,
proposes new, cheap fixes, and records what was implemented. The **Outset village/beach**
reference save is the test scene for all checks.

Related pages:
[shadow-system.md](shadow-system.md) (current reference),
[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) (crop/hold/grid history),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md) (grazing footprint/filter history),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md) and
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md) (near/middle
detail mismatch, tight crop, crossfade, bias deferral),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (original mask/shadow review).

> **Test-scene rule:** a sea save with almost no shadow casters is not evidence about middle-pass
> shadow stability. Use Outset village/beach (trees, bushes, rocks, sloped ground, town
> silhouettes) for any console/Eden check or `shadowtrace` capture.

---

## 1. Executive summary

The earlier work established several real facts (mode-2 crop origin quantization, the
orientation-dependent footprint, minification aliasing at large host maps, the near/middle detail
mismatch). But the remaining middle-pass instability is **not explained by a single missing
filter or by the crop origin alone**. The previous model contains four assumptions that are
either false or untested:

1. **"The crop-side hold stops the map from resizing."** It only stops *shrinking*; growth is
   immediate on every ladder step. The tight side is also camera-orientation dependent, so it
   grows repeatedly as the camera turns, and it grows on every step while the camera-derived
   `far` split rises. Every growth step re-rasterises the entire middle map at a new texel scale.
   This is still a direct, first-order cause of middle-pass boiling in motion.
2. **"A square of `1.06 * maxExtent` centred anywhere in the footprint covers the footprint."**
   False geometry: a square of side `1.06 E` centred at an offset `d` from the footprint centre
   only covers the full footprint if `d <= 0.03 E`. The game centres the crop on the **clipped**
   caster bounds (`mWorkspace` after `aglShadowClipAffineBounds`), while the port's tight side is
   computed from the **unclipped** frustum corners (`mCorners`). Scene-dependent caster bounds
   can therefore shift the crop centre and cut the slice edge; they also move the crop's depth
   range.
3. **"The middle map is only minified, so the footprint filter is the missing fix."** In the
   Default 1024 middle map the texel is ~3-10 world units and is often **magnified** relative to a
   960x540 mask pixel. The footprint filter deliberately bypasses at `smax <= 2` to keep near
   sharpness, so the middle/far layers still show the raw 2x2 PCF + dither + low-res mask chain on
   a coarse map. Filtering only the minified case cannot stabilize the magnified case.
4. **"Depth scale changes with yaw are secondary."** The captured orbit trace shows the middle
   cascade's `mCroppedProjection` depth scale/translation (`cp[10]`, `cp[11]`) changing by
   ~15-20 % while the camera turns in place, even with the crop side held constant. The game's
   caster polygon offset is in **normalized** depth, so its world-space reach breathes with that
   depth span; the current in-progress near-relative bias scaling equalises near/middle but
   inherits the near cascade's own per-frame variation rather than fixing a world-space bias.

The new proposals in section 4 are ordered by expected impact/cost:

- **S1 (zero GPU cost):** make the middle crop scale **orientation-stable** and change rarely
  (rotation-invariant side and/or coarse ladder + growth headroom), instead of growing every
  time the camera yaw/footprint or band crosses a 4.4 % ladder step.
- **S2 (zero GPU cost):** derive the crop centre, side and depth range from the **unclipped
  frustum slice** (`mCorners`), not from scene caster bounds, and verify coverage.
- **S3 (zero GPU cost):** make caster bias a **constant world-space offset** (reference span and
  texel, or hold/quantise the light-space z range) instead of normalized `3/80`.
- **S4 (small shader cost, middle/far only):** a **per-layer minimum filter footprint** for the
  magnified coarse layers; keep the near layer's single compare when `smax <= 2`.
- **S5 (small shader cost):** measure `mNoiseWidth` (`uf_remappedPS[19].x`), then normalise the
  dither's **world-space** radius per cascade so middle doesn't get a 3-4x wider penumbra.
- **S6 (secondary):** stabilise receiver reconstruction at silhouettes/graze and align the 60 fps
  interpolated splits with the cull job.

---

## 2. What is actually different about the middle cascade (verified in source)

These facts matter because most instability mechanisms are specific to cascade 1's combination
of mode-2 projection, crop, and coarse texels.

| Property | Cascade 0 (near) | Cascade 1 (middle) | Evidence |
|---|---|---|---|
| Projection mode | mode 1 (`fitProjection` + tight rectangle, no square crop) | mode 2 (`mCropEnabled`, square side `mWorkspace.mDiameter`) | `hd_layer_shadow.cpp:640-641`, `ShadowProjection.cpp:50-109` |
| Light view orientation | `GetProjectionWithView` (`applyWithReference`): up derived from the camera view's forward axis, so the map axes rotate with camera orientation | `GetProjectionWithAxis` (`applyWithUp`): fixed `sShadowProjectionAxis`; map axes are world-fixed while the sun direction is fixed | `ShadowPlaneUpdate.cpp:21-24`, `ShadowCameraOverride.cpp:93-145`, trace `M` rows |
| Crop side | no crop square; mode-1 fit recomputes bounds each pass | `mWorkspace.mDiameter` (3D far-plane diagonal of the camera frustum slice), replaced by `shadow_crop_tight_side()` (2D projected AABB max extent × 1.06) while Consistent shadow detail is on | `GeometryProjection.cpp:497-569`, `interp_fx.cpp:3553-3620` |
| Crop centre | projected workspace bounds centre | same, but the workspace was clipped to **caster input bounds** (`aglShadowClipAffineBounds`) before `configureProjection`; `mCorners` used by `crop_tight_side` are **not** clipped | `ShadowBoundsCollection.cpp:36-88`, `ShadowPlaneUpdate.cpp:26`, `GeometryProjection.cpp:133-162` |
| Depth bounds | from the same projected workspace | from the **clipped** workspace; `cp[10]=2/span`, `cp[11]` translation vary with camera yaw and caster bounds | trace `B` rows (`cp`), `ShadowProjection.cpp:90-106` |
| Origin snap | none | `quantizeDown(translate, hostMapPixels/2)` = whole host texels while scale is constant | `ShadowProjection.cpp:107-109`, `hook_027C8270` |
| Caster bias | one state for all cascades: `mFadeDistance=3`, `mDistance=80`, normalized depth | same registers; world reach scales with this cascade's depth span and texel | `hd_layer_shadow.cpp:719-722`, `deko/draw.cpp:3135-3152` |
| Map texel (Default 1024, normal band) | ~0.7-1 world unit | ~3-10 world units (mode-2 square ≈ 2.35 × far) | `shadow-near-middle-detail.md` §2.3 |

Consequences that the previous fixes did not remove:

- A constant `used` side and whole-texel origin snapping make the middle map grid world-fixed
  **only while `used` is constant**. Any change of `used` changes `scale = 2/used`; a 4.4 % ladder
  step moves texel centres by up to ~22 texels at the map edge (`0.044 * 512`), re-rasterising
  every caster and re-quantising thin foliage on a new grid. The footprint filter cannot remove a
  map-side re-rasterisation.
- The crop's light-space depth range is recomputed from the clipped workspace; camera yaw/pitch
  and caster bounds change it. The mask and map both use that depth mapping, so the geometry is
  consistent, but the **world-space caster bias** and D16 quantisation step change with it.
- The middle map is coarse and often magnified at the mask; the game's two compares and
  screen-fixed dither/blur are what define its edge. If `mNoiseWidth` is nonzero, the dither's
  world radius is proportional to the crop side and is ~3-4x the near cascade's.

---

## 3. Remaining mechanisms, ranked (with evidence)

### M1. Crop-side growth re-rasterises the middle map (primary, still active)

`runtime/src/gfx/shadow_crop.h:82-103`:

```cpp
const float ladder = shadow_crop_ladder(state.peak, params.stepsPerOctave); // 16 steps/octave = +4.4%/step
if (!valid(state.held)) state.held = ladder;
else if (need > state.held) state.held = ladder > need ? ladder : need; // immediate growth
else if (ladder < shrinkBelow) state.held = ladder;                    // shrink only >~41% below, after 45 steps
```

`need` is the tight footprint of the full frustum slice in light space. It is not stable:

- **Camera yaw/pitch:** turning the camera rotates the frustum slice in the light plane; the 2D
  AABB max extent varies by roughly ±25-30 % around the sun (documented in
  `shadow-middle-pass-plan.md` §8.5a and visible in `session-2024.log`: at constant
  `band far 3425`, the side grows `3024 -> 3158 -> 3298 -> ... -> 6316` over a sequence of turns).
- **Band far / camera height / boom:** `middle = clamp(2.5*|eye-target| - 4*heightAdjustment, 300, 1000)`,
  `far = middle + clamp(2.5*(middle-30), 500, 2500)`. `heightAdjustment` alone is 8:1 in camera
  height; walking over terrain changes `far` continuously. `off.log` shows the side growing on
  every step as `band far` goes `1510 -> 3404`; `final-run.log` shows the same during the
  small-to-normal band transition (`1431 -> 3425` in ~18 steps).
- **Hysteresis is one-sided.** A continuous increase of `need` crosses ladder steps repeatedly,
  each one a full map re-rasterisation. A continuous decrease is absorbed by the deadband, but
  the next increase still triggers growth. Over a session the held side ratchets up to the
  largest footprint seen for the current band, and any band change repeats the process.

The old "the hold removed the per-frame crop resize" conclusion came from segments where the
band was clamped or the camera orbit was at constant band and the side had already ratcheted to
its peak. It does not hold for normal traversal in Default, where the middle band is not clamped
for much of the play range.

### M2. Crop centre/depth from clipped caster bounds; tight-margin coverage gap

`collectProjectedBounds` (`ShadowBoundsCollection.cpp:36-88`) accumulates `mFirstBounds` (input
bounds gathered from the scene objects) into `mCombinedBounds`, clips `mWorkspace` to it with
`aglShadowClipAffineBounds`, then `configureProjection` projects the **clipped** workspace to get
`lowerX/upperX/lowerY/upperY/lowerZ/upperZ`. Therefore:

- the crop **centre** is the centre of the visible/culled caster bounds, not the frustum slice;
  when grass/actors/objects enter or leave, the window jumps (whole texels after quantisation, so
  the grid phase is preserved, but the window/content and depth range change);
- the crop **depth range** is caster-bounds dependent (also affects bias world reach and D16
  precision);
- the port's tight side is computed from the unclipped `mWorkspace.mCorners` (full frustum
  slice) with only a 3 % margin per side. If the clipped bounds centre is offset from the slice
  centre by more than 3 % of the slice extent, the square does not cover the whole slice. The
  earlier "centred anywhere inside the footprint still covers it" argument in
  `shadow-middle-pass-plan.md` §4 B is incorrect: a square of side `1.06 E` covers a footprint
  of width `E` only while its centre is within `0.03 E` of the footprint centre.

This is also why the tight crop can show casters/receivers clipped or missing at the map edge in
views where the visible caster bounds are one-sided (sky/ocean on one side, town on the other).

### M3. Depth-range / caster-bias breathing in normalized depth

Trace `shadowtrace-session.log`, orbit steps 4585-4845 (camera yaw `-47° -> +24° -> -16°`,
crop side held at `10623.71`, x/y scale constant):

```
step 4585 cp10=-0.000215729 cp11=-0.84088
step 4815 cp10=-0.000205855 cp11=-0.71324
step 4830 cp10=-0.000247742 cp11=-0.21932
step 4845 cp10=-0.00019876  cp11=-0.48927
```

`cp[10] = 2/depthSpan`: the depth span changes from ~9270 to ~8073 to ~10062 units (±11 %)
while turning in place. The caster polygon offset `3/80` is in normalized depth; its constant
term's world reach scales with `depthSpan` and its slope term with the projected texel. The
near-relative `shadow_bias.h` scaling (`units = near.span/middle.span`, `slope = near.texel/middle.texel`)
removes the near/middle *difference*, but both cascades' reference metrics still move with the
camera (near mode 1 axes rotate with the camera and its fit scales also change). A shadow edge
can therefore still shift/expand/contract slightly as the camera turns, especially on contact
shadows and grazing casters. It is smaller than M1/M4 but it is a real, cheap-to-remove term.

### M4. Magnified coarse map + filter bypass at `smax <= 2`

`area_sample.h` / `rewrite_shadow_area`: the helper returns the game's single 2x2 compare when
`smax <= 2` host texels. In Default's middle cascade (1024 map over ~1400-3400 band, mode-2
square ~2.35×far), a texel is ~3-10 world units, while a mask pixel at typical mid distance is
~1-3 world units. The middle map is therefore often **magnified**; the filter bypasses, and the
edge is the game's 2x2 PCF + dither + low-res mask chain applied to a coarse map. Widening a
global box was rejected for blurring near and still failing grazing views; the missing piece is
that **near and middle need different minimum support**, not one global box.

### M5. Dither world-space radius is unmeasured and cascade-scaled

Mask GLSL lines 385-392: offsets are `0.01 * uf_remappedPS[19].x * hash[-1,1]` in **normalized
shadow UV**. World radius = offsetUV × crop side, so middle's dither radius is ~3-4x near's at
the same `mNoiseWidth`, and it changes when the crop side changes. `mNoiseWidth` is a
`ShadowPrePass` parameter (default 0.0 in `ShadowPrePassConstruction.cpp:85`); its actual game
value has never been read back. If it is nonzero, this is a major middle-edge noise/waving
source; if it is zero, M5 drops out. Measuring it is a prerequisite for any dither change.

### M6. Receiver reconstruction at silhouettes and grazing normals (secondary)

The mask reconstructs the receiver from the farthest of the four gathered depths
(`PV1iz = max(...)`, mask GLSL lines 89-98). Pixels on a foreground object's edge take the
background depth and normal, so their normal offset/lookup jumps; the same 2x2 depth normal is
noisy on rough/grazing surfaces where `20*(1-|N.L|)^9` can reach 20 world units. This produces
edge halos/pops rather than the broad middle waving, but it is a real receiver-side instability
and the existing `shadow_edges` twin fix is not implemented in the deko/Switch path. Treat it as
a separate follow-up after M1-M5.

### M7. 60 fps split/fade interpolation vs cull job (separate, still untested)

`hook_027987BC` draws blended splits while `hook_027C93A8`'s worker culls against the 30 Hz
splits; casters near a band edge can be missing from the drawn map for a pass. This is a
band-edge pop/missing-caster issue, not the within-cascade wave, but it should be A/B'd with
`WWHD_INTERP_SHADOW_SPLIT=0` and fixed by sharing the drawn splits (or culling the union of
before/after bands).

---

## 4. New ideas (real fixes, good performance)

### S1. Stop the middle map from re-rasterising on camera orientation / slow band growth

**Goal:** make `used` constant across camera yaw/pitch and across small band changes, so the
mode-2 grid/scale only changes on a real layout change (stage change, cut, large zoom).

Two compatible parts:

1. **Rotation-invariant side instead of live tight AABB.** The tight side's yaw dependence is
   the conflict: `max(extentX, extentY)` of the projected footprint changes ±25-30 % as the
   camera turns, forcing the hold to ratchet upward. Options, from simplest to tightest:
   - **Game's `mWorkspace.mDiameter`** (max corner-to-corner distance of the slice): already
     computed by `aglShadowPopulateWorkspace`; invariant under camera yaw/pitch for a fixed band
     (depends only on FOV/aspect/near/far). This loses the tight crop's ~10-15 % linear density
     gain but removes yaw resizes entirely.
   - **Yaw-invariant support bound** for the current slice shape and sun direction: for each
     light-space axis `u`, the extent of the slice rotated by arbitrary yaw is
     `max over horizontal azimuth of width(slice, (u_h·sqrt(1-u_y^2), u_y))`, computable from
     the 8 slice corners. Take `max` of the two axes, times the coverage margin. This keeps some
     of the tight gain while being independent of camera yaw; pitch still changes the slice
     tilt, so combine with the hold/ladder below.
   - Keep the live tight side only as an optional diagnostic; do not use it as the shipped
     middle scale if yaw churn remains.
2. **Coarse ladder + growth headroom + two-sided hysteresis.** Even with an orientation-stable
   side, `far` changes with camera height/boom. Replace the 16-steps/octave immediate-growth
   policy with, e.g.:
   - `stepsPerOctave = 4..8` (19 % or 9 % per step),
   - `held = ladder(need * headroom)` with `headroom ≈ 1.10-1.25`,
   - grow only when `need > held` (the headroom means a 10-25 % band increase is absorbed with
     no resize),
   - keep the shrink deadband/window (shrink only after the peak stays below the held side for
     the window).
   Trade-off: up to `headroom` coarser texels (a 1.15 headroom is ~15 % linear / ~32 % area
   coarser) for a large reduction in resize events. Measure the actual band variation on the
   Outset walk and choose the smallest headroom that gives zero resizes during a normal route;
   if the band rarely exceeds a coarse step, a 4-step ladder with ~1.1 headroom is cheap.
   Do **not** reuse the old wide split hold: this changes only the crop's world scale, not the
   split distances/fades or the cascade layout.

**Performance:** CPU-only, a few floats per `configureProjection`; zero GPU/draw change.
**Risk:** density loss when headroom is active; coverage must never shrink below `need`
(keep the existing `if (held < need) held = need` guard). Verify no casters/receivers are cut
at the map edge, especially with S2's centre change.

### S2. Compute the crop geometry from the unclipped frustum slice, not clipped caster bounds

**Goal:** make the crop centre, side and depth range depend only on the camera slice (and held
scale), not on which casters are currently in the cull/bounds; fix the coverage argument.

In `hook_027C8270` the 8 `mWorkspace.mCorners` (world space), `mTransform` (light affine) and
`mProjection` are already read to compute the tight side. Project all 8 corners through the same
transform/projection to get the **full-slice** `[minX,maxX] [minY,maxY] [minZ,maxZ]`. The
`configureProjection` call currently computes the correction from the clipped workspace point
groups. After the original call (and before `collectProjectedBounds` composes
`mSecondProjection` at line 89), patch the correction rows in `mCroppedProjection`:

- rows 0/1: scale `2/side` (held side), translation from the full-slice centre (snapped to
  whole host texels with the same `quantizeDown` rule), so the crop is centred on the slice
  rather than on caster bounds;
- row 2: `scaleZ = 2/(zmax-zmin)` and `translateZ` from the full-slice z range (optionally held /
  quantised as in S3);
- update `mCropOriginX/Y`, `mCropSpanX/Y` for consistency with the patched matrix;
- restore `mDiameter` and any temporary workspace values after the call as today.

Caveats to verify before shipping:

- `collectProjectedBounds` composes `mSecondProjection = clipTexture * mCroppedProjection * mTransform`
  immediately after `configureProjection`; patching in the hook must happen before that line.
  `mSecondProjection` is what the mask/draw use (trace `M` rows).
- Culling planes (`buildPlanes` in `updateShadowView`/`refreshShadowPlanes`) are built from the
  camera view/projection and the shadow context; check whether the cull uses the clipped
  workspace bounds or the patched crop. If culling uses the clipped workspace, a cast-off caster
  is still fine (it is outside the visible caster bounds), but a receiver inside the slice must
  not be outside the patched crop.
- Centring on the full slice may require a slightly larger side than centring on clipped bounds
  in some views; that is the price of coverage stability. With `side = maxExtent * margin` around
  the full-slice centre, coverage is guaranteed by construction.

**Performance:** CPU-only, zero GPU. Also removes scene-content-driven centre/depth jumps (e.g.
grass/actors entering the bounds) and makes the coverage margin mathematically sound.

### S3. Make caster bias and depth mapping stable in world space

**Goal:** remove the residual breathing of shadow length/contact from normalized-depth bias and
changing light-space z spans.

Two parts:

1. **Constant world-space caster bias.** In `deko/draw.cpp` the shadow-target polygon offset
   already has a per-slice scale hook (`render::shadow_bias_scale`, `gfx/shadow_bias.h`). Instead
   of using the near cascade's current `span`/`texel` as the reference (which itself moves with
   camera orientation/band), define a fixed reference:
   - `unitsScale(slice) = span(slice) / referenceSpan`,
   - `slopeScale(slice) = texel(slice) / referenceTexel`,
   where `referenceSpan`/`referenceTexel` are constants (or the held values from S2) calibrated
   so the Default near/middle look matches the current game. Then every cascade has the same
   world-space bias at every camera angle and band, independent of `cp[10]`/`cp[0]` changes.
   Keep the scaling only for shadow-map draws (`is_shadow_target(depth)`), as today.
2. **Hold/quantise the light-space depth range** (optional, stronger): patch row 2 of
   `mCroppedProjection` to map a held/quantised `[zmin,zmax]` (full slice, from S2) to `[-1,1]`.
   This keeps D16 depth quantisation and bias world reach constant even across band/yaw changes;
   if the held range ever needs to grow, grow it with the same coarse-ladder/headroom policy as
   S1. The mask and map both use the same patched projection, so the geometry remains exact.

**Performance:** zero GPU; CPU a few floats. **Risk:** calibration of the world-space bias
against acne/peter-panning must be done on Outset (rocks/bushes/ground, near and middle), not
guessed. If S3.1 is enough, S3.2 can be deferred.

### S4. Per-layer minimum filter footprint for the magnified middle/far layers

**Goal:** stabilise the coarse map's magnified edge without blurring the near cascade.

Current `wwhdShadowKernel` branches on `smax <= 2` and returns one hardware compare for every
layer. Add a layer-aware minimum support:

- read the selected layer from `p.z` (already passed to the helper: `vec4(q, p.zw)`; `p.z` is
  the array layer);
- for layer 0: keep the current `smax <= 2` single-compare bypass (near stays sharp);
- for layers 1/2: use a small minimum support (e.g. 2-3 host texels) even when `smax <= 2`, via
  the same overlapping-tap line kernel (`taps` fixed centers with `d = clamp((Wmin-2)/(taps-1), 0, 1)`);
  for a 2-texel floor that is already the hardware 2x2 compare, so the real minimum should be
  ~3-4 host texels (e.g. 4 taps at spacing ~0.5-0.7 texel) to smooth the coarse staircase;
- make the transition continuous at `smax = 2` (the existing formula already is: `W = 2 + strength*(smax-2)`
  -> use `W = max(W, Wmin)` for layers 1/2, with a smooth or branch-free max);
- do not change the game's dither offsets or 0.8/0.2 weights; only the kernel support.

Cost: extra taps only on middle/far pixels whose footprint is currently below the floor; near
and all minified pixels keep their current path. On the Switch's Maxwell, a fixed 4-tap line
for layer 1/2 magnified pixels is a small fraction of the mask cost (the mask is one 960x540
draw); measure with `perf_test.py` on Outset and keep it off if it costs too much. This is a
real filter fix (it targets the coarse layer's reconstruction), not a global blur.

**Interaction with S1:** if S1 stabilises the scale, the coarse texel size is at least constant;
S4 then removes the remaining magnified-map shimmer.

### S5. Measure `mNoiseWidth` first, then normalise dither world radius

Before touching dither:

1. Read `ShadowPrePass` `mParameters.mNoiseWidth` (or `uf_remappedPS[19].x` at uniform upload
   / a temporary mask probe) on Outset. It is a single float and settles whether dither is a
   major contributor at all.
2. If nonzero, scale the dither UV offset per selected cascade so the **world-space** radius is
   the same in near and middle (e.g. multiply by `nearExtent / selectedExtent`, or inject
   `side_near / side_selected` as a uniform; the crossfade already reuses the same offsets, so
   apply the same world-scaled offsets to both cascades).
3. Keep the game's screen-space hash and two-compare 0.8/0.2 structure. Do not remove the
   penumbra; only stop it growing 3-4x in the middle cascade. Because the crop side is stable
   after S1/S2, the scale factor is stable too.

Cost: a few ALU per mask pixel, no extra texture reads. If `mNoiseWidth == 0`, skip S5.

### S6. Receiver-side stability (secondary, separate from M1-M5)

- **Silhouette depth choice:** replace the "farthest of the 4 gathered depths" receiver
  position with the pixel's own depth (or the nearest matching depth) and rebuild the normal
  with the existing edge-aware logic (`wwhdOwnNormal` in `area_sample.h` is already written for
  the twins; a single-pass variant could use the mask's own depth texel and neighbour rays).
  This removes the background-depth jump at object outlines that causes halo/pop on receiver
  edges. More shader work; do after the middle scale/sampling fixes.
- **Grazing normal offset:** clamp or slope-limit `20*(1-|N.L|)^9` only if Outset tests show
  rough-rock/bush instability remains; do not remove the game's offset blindly.

### S7. Align 60 fps split interpolation with the cull job

When `split_blend_on()` draws interpolated split distances, make the worker cull job
(`027C93A8`) use the same interpolated values for that pass (copy them into the fixed camera
slot alongside the exact view/projection, or cull with the union of the before/after band).
Zero GPU cost; prevents casters popping at the moving band edge at 60/40 fps. A/B with
`WWHD_INTERP_SHADOW_SPLIT=0` on Outset.

---

## 5. Why these are not repeats of the failed attempts

| Earlier attempt / assumption | What was actually wrong or incomplete | How the new idea differs |
|---|---|---|
| Hold the crop side (windowed peak, 12-step shrink deadband) | Only holds *decreases*; growth is immediate and the tight side is yaw-dependent, so the map still resizes on every ladder step during turns and band rises | S1 makes the side orientation-stable and/or uses growth headroom + a coarse ladder; S2 removes caster-bound-driven centre/depth changes |
| Split hold (fixed 30/1000/3425/14000 layout) | Widened the middle band, making every texel coarser; picture got worse | S1/S2 do not move splits/fades or widen the band; only stabilise the crop's world scale/centre |
| Global wider filter box / adaptive tap loops | Blurred near globally, under-covered grazing footprints, and the 1-texel loop destroyed frame rate | S4 only adds a small floor for layers 1/2 where the coarse map is magnified; near stays single-compare; no dynamic unbounded loop |
| Footprint filter as the only fix | Bypasses at `smax <= 2`, which is exactly the magnified middle regime; cannot fix map re-rasterisation | S1/S2 fix the map; S4 covers the magnified coarse layer; S5 normalises dither |
| Host-texel origin snap | Correct for grid phase, but only while `used` is constant; a scale change re-phases/re-quantises everything | S1 keeps `used` constant across yaw/small band changes |
| "Mode-2 square side `mDiameter` is the problem; tight crop is strictly better" | Tight crop trades ~10-15 % density for ±25-30 % orientation-dependent side churn and a 3 % coverage margin that can be invalid if the clipped-bounds centre is off-centre | S1 offers the rotation-invariant bound/game diameter and headroom; S2 fixes centre/coverage; the density trade is explicit and measurable |
| "Depth scale changes are secondary" | Trace shows ±11 % depth span change during a turn in place; normalized bias world reach moves with it; current bias scaling uses near's moving metrics as reference | S3 fixes bias in world units and optionally holds the depth range |
| Dither deferred as unmeasured | Still unmeasured; if nonzero it is a 3-4x world-width mismatch in middle | S5 measures first, then normalises only the world-space radius |
| Wide split/layout experiments and far-cascade changes | Targeted the wrong layer (near was already stable; far layout widened) | New work targets cascade 1's map scale/centre/depth and sampling at its actual coarse texel size |

---

## 6. Performance assessment

| Idea | GPU cost | CPU cost | Main risk |
|---|---|---|---|
| S1 stable side / coarse ladder / headroom | none | a few floats per shadow pass/configureProjection | up to headroom coarser middle texels; must never clip coverage |
| S2 full-slice crop centre/side/z | none | project 8 corners + patch matrix (already doing similar) | matrix patching must precede `mSecondProjection`; verify cull planes and both TV/GamePad contexts |
| S3 world-space bias / held z range | none | few floats | bias calibration against acne/peter-panning |
| S4 per-layer minimum filter | small mask shader cost on middle/far magnified pixels only | none | slightly softer middle shadows; measure with `perf_test.py` |
| S5 dither world-width normalisation | few ALU in mask | none | only after measuring `mNoiseWidth` |
| S6 receiver silhouette fix | shader work (more reads) | none | scope creep; do later |
| S7 split/cull alignment | none | small copy/union per pass | correctness of cull bands; A/B at 60 fps |

S1-S3 and S7 are the highest-value zero-GPU-cost changes and should be tried first on the
Outset reference save. S4/S5 need shader work and a `perf_test.py` run with stock clocks and
the 384 MHz GPU profile if they are kept.

---

## 7. Measurement and verification plan (Outset village/beach)

Do not use sea/title saves for shadow stability evidence.

### 7.1 Offline/source checks first

1. Confirm on the current build that `shadow_crop_apply` growth is still immediate and that the
   tight side is computed from `mCorners` while `configureProjection` centres/depths from the
   clipped workspace (re-read `shadow_crop.h`, `interp_fx.cpp:3553-3620`,
   `ShadowBoundsCollection.cpp`, `GeometryProjection.cpp`).
2. Add a temporary diagnostic (debug only, off by default) that logs for the middle context:
   `need`, `used`, `game`, `band far`, full-slice projected centre/extents vs clipped-workspace
   centre/extents, and the coverage offset `|center_clipped - center_full| / side`. Run it in
   Outset to quantify M1/M2.
3. Add a one-line measurement of `mNoiseWidth` / `uf_remappedPS[19].x` (uniform upload or mask
   probe) and read it once.

### 7.2 Decisive A/Bs on the console (Outset village/beach)

Use `shadowtrace` on with `mark` at the observation points; test both TV and GamePad surfaces if
possible.

1. **S1 diagnosis:** a debug-only build that pins the middle crop side to its first value
   (accept clipping as a diagnostic signal, not a ship candidate) while walking/turning in
   Outset. Prediction: if middle waving/boil is dominated by scale churn (M1), it drops sharply
   and the `[shadow-crop]` lines disappear; residual waves point to M3/M4/M5.
2. **S1 proper:** rotation-invariant side (game diameter or yaw-invariant bound) + coarse
   ladder/headroom; verify `[shadow-crop]` lines are absent during a normal Outset walk/turn
   (only on stage/camera cuts), no casters/receivers cut at map edges, and compare middle detail
   against the current tight crop.
3. **S2:** full-slice centre/side/depth patch; verify crop coverage at screen edges, no shadow
   clipping in one-sided views, and that crop centre/depth no longer change when actors/grass
   enter/leave the bounds.
4. **S3:** constant world-space bias + (optional) held z range; measure edge offset/contact
   shadows on rocks/bushes/ground near/middle, check for acne or peter-panning; compare with the
   in-progress near-relative scaling.
5. **S4:** per-layer filter floor on layers 1/2 only; A/B against current filter in Outset
   (rocks, bushes, sloped ground, distant trees), check near sharpness unchanged, and run
   `perf_test.py` with clocks verified.
6. **S5:** if `mNoiseWidth` is nonzero, normalise dither world radius; check penumbra look and
   edge stability.
7. **S7:** `WWHD_INTERP_SHADOW_SPLIT=0` A/B at 60/40 fps; check band-edge caster pops.

### 7.3 Acceptance criteria

- Middle shadows remain stable while walking, turning and changing camera height on Outset
  village/beach; `[shadow-crop]` resizes only on genuine layout changes.
- No shadow clipping/missing casters at map edges; both TV and GamePad contexts match.
- No acne/peter-panning regression from bias changes; near sharpness unchanged by S4.
- Performance unchanged for S1-S3/S7; S4/S5 measured with `perf_test.py` at stock clocks
  (CPU 1020 MHz, GPU 384 MHz profile) and not kept if they cost frame time.

---

## 8. Code pointers

- `runtime/src/gfx/shadow_crop.h` — tight side, ladder, window/peak/deadband (M1).
- `runtime/src/interp_fx.cpp` — `hook_027C8270` crop override/restore, `hook_027987BC` split
  blend, `hook_027FB678` fade blend, `update_shadow_bias_scales` (in-progress).
- `runtime/src/gfx/shadow_bias.h`, `runtime/src/gfx/deko/draw.cpp:3135-3152` — per-slice
  polygon-offset scaling.
- `runtime/src/gfx/area_sample.h` — footprint filter (`rewrite_shadow_area`, `wwhdShadowKernel`),
  crossfade, gather-ray/dither helpers.
- `runtime/src/gfx/deko/shaders_dk.cpp` — mask rewrite/config/key and `kTransVersion`.
- `runtime/src/shadow_trace.{h,cpp}` — `S/V/B/M` rows (`B` has `game/need/used/diamNow/cp`;
  add full-slice vs clipped-bounds fields for S2 diagnosis).
- Decomp reference: `decomp/wwhd_src/hd/hd_layer_shadow.cpp` (`calculateShadowRanges`,
  `drawShadowPass`, bias setup), `agl/ShadowProjection.cpp` (mode 2 crop/quantise),
  `agl/ShadowBoundsCollection.cpp` (workspace clipping), `agl/ShadowPlaneUpdate.cpp`
  (`updateShadowView`, mode selection), `agl/ShadowCameraOverride.cpp` (mode 1 vs mode 2 light
  axes), `agl/gx2/GeometryProjection.cpp` (`initializeGeometryFrustum`, `mDiameter`, workspace
  projection), `build/mask_gl/239a8daca05e5fd9_ps.glsl` (mask dither/compare/receiver math).

---

## 9. Recommended implementation plan (staged)

This plan keeps the existing near/middle work (crossfade, bias scaling) intact and builds the
middle-pass stability fix around it. **The working tree currently has uncommitted near/middle
changes (`shadow_bias.h`, crossfade, tight crop): coordinate with that work and do not overwrite
it.** Implement the stages in order; each stage has an explicit fallback if the Outset check does
not show the expected result.

### Stage 0 — Measure before changing the picture (short, offline + Outset)

Purpose: settle the two open numbers and make the first A/B decisive.

1. **Instrument the crop diagnostic** (debug-only fields in `shadow_trace` `B` row / one-time
   log; no player-facing option):
   - full-slice projected bounds/centre/extents/depth from `mWorkspace.mCorners` (8 corners,
     `mTransform`, `mProjection`);
   - clipped-workspace bounds/centre used by `configureProjection`;
   - offset `|center_clipped - center_full| / side` and whether the full slice fits inside the
     current crop;
   - `need`, `used`, `game`, band `far`, `cp[10]` depth span, and resize count per second.
2. **Measure `mNoiseWidth` / `uf_remappedPS[19].x`** once (temporary log at uniform pack or mask
   probe; remove before shipping). Record the value in the doc.
3. **Decisive freeze-scale A/B on Outset village/beach** (debug build, not a ship candidate):
   pin the middle crop side to its first value for the test and walk/turn through Outset with
   `shadowtrace mark`. Expected: if middle waving/boil drops sharply, M1 (scale churn) is the
   dominant remaining cause; residual waves indicate M3/M4/M5 and size the next stage.
4. **Check the coverage gap**: capture a view in Outset where the visible casters are one-sided
   (town on one side, sky/ocean on the other) and compare the full-slice projected bounds with
   the current crop. If the slice is clipped, S2 is a correctness fix as well as stability.
5. **Host tests**: keep `area_sample_test` and `shadow_crop_test` green; add tests for the new
   pure helpers before touching the hook.

Exit criteria: numbers recorded; freeze-scale result known; no visual conclusion drawn from
sea/title saves.

### Stage 1 — Stable crop side and full-slice crop geometry (S1 + S2, zero GPU cost)

This is the primary fix. Do S2's geometry first inside the hook, then switch the side policy
(S1) in the same or immediately following change.

1. **Pure helpers in `runtime/src/gfx/shadow_crop.h`**:
   - `shadow_crop_slice_bounds(corners, transform, projection, ...)`: project all 8 unclipped
     corners, return projected `min/max x/y/z`, centre, extents and depth span (homogeneous
     divide, finite checks; returns false on degenerate input).
   - `shadow_crop_stable_side(bounds, corners, transform, projection, margin)`:
     - first implementation: use the game's rotation-invariant `mWorkspace.mDiameter` (or the
       max corner-pair distance computed from `mCorners`) as the side basis; optionally add a
       rotation-invariant enclosing bound around the full-slice centre if tighter;
     - do not use the live light-axis AABB max extent for the shipped side (it is the source of
       the yaw ratchet);
     - return `side * margin` with the coverage margin applied around the **full-slice centre**.
   - Update `ShadowCropParams`/`shadow_crop_apply`:
     - coarse ladder (start with `stepsPerOctave = 4..8`, not 16);
     - growth headroom (`held = ladder(need * headroom)`, start `headroom = 1.10..1.15`);
     - keep the 45-step window and shrink deadband (tune `shrinkSteps` to the coarser ladder,
       e.g. 3-4 steps);
     - keep the hard guard `if (held < need) held = need` so coverage can never shrink below
       this frame's full-slice need.
   - Tests in `runtime/tools/shadow_crop_test.cpp`: rotation of the frustum slice does not change
     the side; a steady band increase of 10-20 % causes zero resizes with headroom; a real band
     jump grows immediately; coverage invariant holds for arbitrary slice centre; degenerate
     inputs fall back to the game value.
2. **`runtime/src/interp_fx.cpp` `hook_027C8270`**:
   - compute full-slice bounds from `mCorners` (the same data already read by
     `crop_tight_side`);
   - choose the held side with the new stable policy; write `ctx->mDiameter = use` for the
     original call and restore the game value afterwards as today;
   - after `f_027C8270_orig(c)` returns, patch `ctx + 0x284` (`mCroppedProjection`) rows 0/1/2
     from the full-slice centre/side/depth (keep the game's host-texel `quantizeDown` rule for
     the crop origin; use `scaleZ = 2/depthSpan` and the full-slice z translation);
   - update `mCropOriginX/Y`/`mCropSpanX/Y` (`ctx+0x5A4..0x5B0`) to match the patched crop so
     any reader stays consistent;
   - keep the host-dimension substitution and the `mDiameter` restore; do not change cascade 0
     (mode 1 early return).
   - **Ordering check before shipping:** `collectProjectedBounds` composes `mSecondProjection`
     from `mCroppedProjection` immediately after `configureProjection` returns
     (`ShadowBoundsCollection.cpp:88-90`), so the patch in the hook must happen before that
     composition (it does, since the hook wraps the call). Verify the cull job's
     `027C93A8` path sees the same matrix/policy for both TV and GamePad contexts.
3. **Diagnostics/AB**:
   - keep a temporary dev-only env (e.g. `WWHD_SHADOW_CROP_STABLE=0`) to compare old tight side
     vs new stable side on Outset; default the fix on for the test build; remove the env or leave
     it as a documented test-only switch (not a player setting) before release;
   - log `[shadow-crop]` only when `held` actually changes; expected in normal Outset walk/turn:
     none after entering the stage, only on stage/camera cuts.
4. **Fallback:** if the rotation-invariant side loses too much middle detail and worsens the
   near/middle seam, implement the yaw-invariant support bound from §4 S1 (max over yaw of the
   slice width along each light axis, computed from the 8 corners) instead of falling back to
   the live tight side. Do not re-enable immediate growth on a fine ladder.

Exit criteria: zero `[shadow-crop]` resizes during a normal Outset walk/turn; no clipped
casters/receivers at map edges; middle shadow stability improved in the freeze-scale A/B;
near/middle crossfade still works (shader untouched in this stage).

### Stage 2 — World-space caster bias and stable depth range (S3, zero GPU cost)

Do this after Stage 1 is verified and after coordinating with the in-progress
`shadow_bias.h` change.

1. **Hold/quantise the light-space depth range** for mode 2 using the full-slice z bounds from
   Stage 1 (same coarse ladder/headroom policy as the side). Patch row 2 of `mCroppedProjection`
   in `hook_027C8270` as part of the Stage 1 matrix patch if it is simple; otherwise add it
   here. Expected effect: `cp[10]`/`cp[11]` no longer move with camera yaw/caster bounds.
2. **Make the polygon-offset scale reference fixed**, not the near cascade's instantaneous
   metrics:
   - in `shadow_bias.h`/`update_shadow_bias_scales`, replace
     `units = near.span/middle.span`, `slope = near.texel/middle.texel` with
     `units = span(slice)/referenceSpan`, `slope = texel(slice)/referenceTexel`, where the
     reference is a fixed constant or the held values from Stage 1;
   - keep scaling only for shadow-map draws in `deko/draw.cpp`; keep the log line once.
3. **Calibrate on Outset village/beach**: compare shadow edge offset/contact shadows on rocks,
   bushes and sloped ground at near/middle; adjust the reference world bias only if acne or
   peter-panning appears. Do not guess the coefficient; use the existing near/middle seam and a
   known caster at a fixed camera pose.
4. **AB**: `WWHD_SHADOW_STABLE`/existing levers unchanged; temporary dev-only bias-scale disable
   for comparing against the old normalized `3/80` if needed.

Exit criteria: no visible edge breathing while orbiting in place; no acne/peter-panning
regression; both TV and GamePad contexts behave the same.

### Stage 3 — Middle/far sampling stability (S4, then S5 if measured nonzero)

Only start this after Stage 1/2 so the map grid/scale are stable first.

1. **S4 per-layer minimum filter footprint** (`runtime/src/gfx/area_sample.h`,
   `shaders_dk.cpp`):
   - in `wwhdShadowKernel`, inspect layer `p.z`; keep layer 0's `smax <= 2` single-compare
     bypass;
   - for layer 1 (middle; optionally layer 2) use a small minimum support (start 3 host texels,
     e.g. 4 overlapping taps) when `smax <= 2`; keep the existing continuous `W = 2 + strength*(smax-2)`
     above 2;
   - do not alter the game's dither offsets, layer, compare depth or 0.8/0.2 weights;
   - update `area_sample_test` generated-source assertions; bump `kTransVersion`; verify
     offline DKSH/UAM compile for 1024 and 2048.
   - A/B on Outset rocks/bushes/sloped ground/far trees: check middle edge smoothing and
     near sharpness; measure mask cost and run `perf_test.py` at stock clocks if kept.
2. **S5 dither world-width normalisation** only if Stage 0 measured `mNoiseWidth != 0`:
   - derive per-cascade world-per-UV from the selected shadow matrix rows (or add a verified
     unused uniform slot) and scale the UV dither so the world-space penumbra radius matches
     the near cascade;
   - apply the same offsets to both cascades in the crossfade; keep the hash and two-compare
     structure;
   - bump `kTransVersion`; host tests; Outset A/B; perf check.
3. **S7 cull/split alignment** (can be done independently, ideally before shipping 60/40 fps
   modes): when `split_blend_on()` draws interpolated splits, give the worker cull job the same
   interpolated values for that pass (copy into `mem::kFixShadowCam` slot or cull the union of
   before/after bands). Verify with `WWHD_INTERP_SHADOW_SPLIT=0` on Outset at 60/40 fps.

### Stage 4 — Receiver-side follow-up (S6, only if residual edge artifacts remain)

Do not start unless Stage 3 leaves visible silhouette/halo instability on Outset. Start with the
mask's farthest-of-4 depth choice and edge-aware normal; avoid changing the game's normal offset
exponent until a dedicated A/B shows grazing-rock/bush artifacts. Keep this separate from the
middle-pass map fixes so it can be reverted independently.

### Verification checklist (Outset village/beach reference)

- **No sea/title saves** for visual shadow evidence; use Outset village/beach and, for a
  controlled camera test, the same standing/rotation spot from `shadowtrace-session.log` if it is
  reachable from the reference save.
- **Both surfaces**: TV and GamePad shadow contexts (per-context crop/centre/depth/bias state).
- **Camera/player motions**: walk, run, turn in place, look down/up, change terrain height,
  cross near/middle and middle/far seams, stand still while casters sway.
- **Scenes**: rocks, bushes/foliage, grass/tree shadows, sloped ground, one-sided caster views
  (town vs sky/ocean), actors near the seam, 60/40 fps blended passes.
- **Logs**: `[shadow-filter]` line present; `[shadow-crop]` only on layout changes; no
  `[shadow-fit]`/removed-mode lines; `shadowtrace` `B`/`M` show stable middle scale/centre/depth
  except genuine cuts.
- **Performance**: S1-S3/S7 should be CPU-only and show no measurable change; S4/S5 require
  `perf_test.py` with stock clocks (CPU 1020 MHz, GPU 384 MHz profile) and the `[dk] clocks`
  line checked. Do not keep a shader change that costs frame time.
- **Rules**: no edits to `decomp/` or submodules; no screenshots; fresh-install player defaults
  unchanged; temporary diagnostic/A-B switches are test-only and off by default/removed before
  shipping.

### Recommended landing order (smallest reviewable changes)

1. **PR/change 1 — Stage 0 diagnostics + tests** (trace fields, `mNoiseWidth` measurement, host
   tests for the new pure crop helpers; no picture change).
2. **PR/change 2 — Stage 1 S2 geometry + S1 stable side/ladder/headroom** (one coherent change:
   crop side/centre/depth from the full slice; new hold policy; test on Outset).
3. **PR/change 3 — Stage 2 world-space bias + held depth range** (coordinate with the current
   `shadow_bias.h` work; zero GPU cost).
4. **PR/change 4 — Stage 3 S4 per-layer filter floor** (shader; perf-gated) and **S5** only if
   `mNoiseWidth` is nonzero.
5. **PR/change 5 — S7 split/cull alignment** (independent, low risk).
6. **PR/change 6 — S6 receiver follow-up** only if residual artifacts justify it.

This order tests the highest-impact, zero-GPU-cost causes (map scale/centre/depth/bias) before
adding any shader work, and keeps each change revertible and measurable on the agreed Outset
reference scene.

---

## 10. Implementation record

### Stage 0/1 (started 2026-12-22)

Implemented in the working tree (host tests and native NRO build passed; console/Outset
verification pending):

- `runtime/src/gfx/shadow_crop.h`:
  - `ShadowCropBounds` and `shadow_crop_slice_bounds()`: project the 8 unclipped frustum-slice
    corners (`mCorners`) through the light affine/projection, returning full-slice centre,
    near-plane centre, extents and depth.
  - `shadow_crop_stable_side()`: originally the max-over-yaw projected width times the 1.06
    coverage margin; **superseded 2026-12-23 by the rotation-invariant 3D slice diameter**
    (see the next stability set below). The old `shadow_crop_tight_side()` remains for
    diagnostics/tests.
  - `shadow_crop_update_anchor()` / `shadow_crop_snap_center()`: keep a world-fixed texel grid
    anchored at the slice's near-plane centre while the side is constant; on a side change keep
    the old grid boundary nearest the new near-plane centre (so the grid at the near/middle seam
    does not jump).
  - `shadow_crop_patch_projection()`: patch the cropped projection (`correction * mProjection`)
    to the full-slice centre, held side and depth.
  - `ShadowCropParams`: 8-step-per-octave ladder, growth headroom 1.25 (first use/shrink use the
    tight ladder), 6-step (~41%) shrink deadband, 45-step window. The old
    `shadow_crop_tight_side()` remains for diagnostics/tests.
- `runtime/src/interp_fx.cpp` (`hook_027C8270`):
  - reads the full-slice bounds/stable side; uses the new side/hold policy for mode-2 cropped
    cascades while **Consistent shadow detail** is on;
  - after `f_027C8270_orig` returns, patches `mCroppedProjection` rows 0/1/2 and
    `mCropOrigin*`/`mCropSpan*` to the full-slice crop before `collectProjectedBounds` composes
    `mSecondProjection`; restores `mDiameter` and guest dimensions as before;
  - records a `shadow_trace` `C` row with full-slice vs clipped-workspace centre/extents/depth
    and the raw coverage ratio; the `B` row now logs the patched crop matrix.
- `runtime/src/shadow_trace.{h,cpp}`: added `note_crop_bounds()` / `C` row.
- `runtime/tools/shadow_crop_test.cpp`: updated for the new ladder/headroom and added tests for
  slice bounds, rotation invariance, coverage (`stable >= tight`), projection patching, grid
  anchor/snap and non-orthographic fallback.

Checks run:

- `shadow_crop_test`: `shadow_crop: ok` (pinned zig C++20).
- `area_sample_test`: `area_sample: ok` (pinned zig C++20).
- Native pinned-toolchain NRO build: `built build\switch-dk\wwhd.nro` (exit 0).
- Console verification on Outset village (bench state `outset_village`, `shadowtrace on`):
  camera turn and walk at constant band gave zero `[shadow-crop]` lines and a constant held
  side; a 5 s run uphill changed band far from 1395 to ~3425 and caused 3 growth resizes
  (`4466.7 -> 5792.6 -> 7512.1 -> 9742.0`) instead of the earlier 9, with coverage ratio max
  0.85, no shader failures, 30 fps reported; `shadowtrace` turned off afterwards.
  Remaining: `mNoiseWidth` measurement, freeze-scale A/B, Stage 2+ (world-space bias / held
  depth range, per-layer filter floor, dither normalisation).

### Next stability set (started 2026-12-23; host tests + offline shader compile + NRO build + console log verification passed)

Trace review of `build/verify_move3.log` and `build/verify_final3.log` found three remaining
walking/running mechanisms beyond the Stage 1 crop:

1. The near cascade (mode-1 fit) translation `cp[3]/cp[7]` changed continuously while walking
   (about 0.7 host texel per logic step at the captured pace), so its world texel grid slid
   with the camera even at constant scale. The game's mode-1 fit has no `quantizeDown`; the
   earlier "near origin is static" note was wrong. Fixed by snapping the near fitted x/y
   translation to whole host map texels (`shadow_crop_snap_ortho_translation`), with a
   `1 + 2/N` side expansion so the nearest-texel snap cannot clip the fitted rectangle.
2. The middle mode-2 depth span (`cp[10]`, `2/span`) still changed with camera yaw/pitch at a
   constant held crop side (e.g. 1.4k..3.2k span while turning in place, and ~6% during the
   uphill run), and the near mode-1 depth span changed likewise. Fixed by holding the
   light-space depth span per context with the same ladder/headroom/deadband, centred on the
   current slice z bounds (never below the current slice depth), patched into
   `mCroppedProjection` row 2.
3. In side-lit face-on views the middle map is often magnified (`smax < 2` host texels per
   mask pixel, e.g. 0.68/0.13 in the captured run), so the footprint filter bypassed and the
   coarse middle layer used only the game's single 2x2 compare. Fixed in `wwhdShadowKernel`
   for coarse layers (`p.z > 0.5`): a minimum 3x3-host-texel box (four bilinear compares at
   +-0.5 texel), blended over one texel of `smax` into the existing footprint kernel; the
   near layer keeps its `smax <= 2` single compare. `kTransVersion` 23 -> 27 (24 was the
   removed dither-normalization experiment; 26 the crossfade range guard; 27 gates the coarse
   box on the new stability option).
4. The mask's dither offset is in normalized shadow UV and its amplitude is
   `0.01 * mNoiseWidth` of the map, so if nonzero its world-space radius would scale with the
   cascade crop side and be 3-4x wider in middle/far. The new trace `N` row measured
   **`mNoiseWidth = 0`** on the console (2026-12-23), so the dither offsets are zero and S5 was
   skipped rather than adding unused shader work. The `N` row remains for any future check.

### Why this set targets walking/running with shadows near a right angle to the camera

When the sun's shadow direction is close to a right angle to the camera's view (side-lit), a
caster's shadow edge runs roughly parallel to the screen's horizontal axis and its normal is
almost aligned with the view direction. The camera therefore sees the shadow edge **face-on**
rather than compressed/grazing, and translating the camera (walking/running) sweeps that edge
across the screen. Any world-grid phase slide, depth-range breathing, magnified-map
reconstruction error or screen-fixed dither noise then appears as the edge shifting, waving or
boiling at walking speed; the same terms are much less visible when the sun is in front of or
behind the camera because the edge is foreshortened and moves along itself. The traces
(`build/verify_move3.log`, `build/verify_final3.log`) show the corresponding state:

- During fixed-yaw walking the crop side and depth scale can be constant, yet the near
  cascade's fitted translation changed continuously (~0.7 host texel per logic step), so its
  world texel grid slid under the moving shadow edge; the mode-2 middle grid was held but the
  near pass had never been snapped (the earlier "near origin is static" note was wrong).
- Camera yaw/pitch changes at constant band changed the light-space depth span by up to ~2x
  (near 488..955, middle 1518..3171 while turning in place; ~6-12% during the uphill run),
  which breathes the normalized-depth bias and D16 quantisation even when the crop side is
  held.
- In the side-lit captured view the middle map was often magnified: at step 1200 the mask
  footprint was 0.68 / 0.13 host texels per pixel, and at step 1260 1.35 / 0.17, so the
  footprint filter took its `smax <= 2` single-compare bypass on the coarse middle layer.
- The game's dither offset is in normalized shadow UV, so if `mNoiseWidth` were nonzero its
  world radius would scale with the cascade crop side (3-4x wider in middle/far) and its
  screen-fixed hash would crawl over a moving edge. The trace `N` row measured
  **`mNoiseWidth = 0`** on the console, so this term is zero in practice and no dither change
  was shipped.

Each change maps to one of those terms: near translation snap removes the walking-speed grid
phase; the diameter side removes orientation-dependent side changes; the depth-span hold
stabilises bias/D16 quantisation; the coarse 3x3 box floor filters the magnified middle/far
reconstruction. The first three are CPU-only; the shader box adds taps only on magnified
middle/far pixels, so it still needs a stock-clock `perf_test.py` check once the console is
available.

Also changed the stable side to the slice's 3D diameter (times the 1.06 margin) rather than
the max-over-yaw projected width, making it invariant under camera pitch and roll as well as
yaw (within ~3% of the previous side). Added a `shadow_trace` `N` row that records
`ShadowPrePass::mNoiseWidth` (via the existing `hook_0278FF3C` pass-through); it measured `0`
on the console.

Files changed: `runtime/src/gfx/shadow_crop.h`, `runtime/src/interp_fx.cpp`,
`runtime/src/shadow_trace.{h,cpp}`, `runtime/src/gfx/area_sample.h`,
`runtime/src/gfx/deko/shaders_dk.cpp`, `runtime/tools/shadow_crop_test.cpp`,
`runtime/tools/area_sample_test.cpp`, `docs/shadow-system.md`,
`docs/shadow-middle-pass-stability-ideas.md` (this record). No edits to `decomp/` or
`mods/ZeldaWWHDMods/`.

Checks run:

- `shadow_crop_test`: `shadow_crop: ok` (pinned zig C++20; new tests for diameter side,
  depth-span hold/patch, near ortho translation snap/margin/fail-closed).
- `area_sample_test`: `area_sample: ok` (new coarse-box generated-source assertions).
- Rewritten real mask compiled offline with pinned `dksh_cache build`:
  - 1024: `compiled 1 / 1; failed: 0 in glsl_to_deko, 0 in uam`, 21,921-byte DKSH
  - 2048: `compiled 1 / 1; failed: 0 in glsl_to_deko, 0 in uam`, 26,529-byte DKSH
- Native pinned-toolchain NRO build: `built build\switch-dk\wwhd.nro` (exit 0).
- Console verification (Outset village bench state, `shadowtrace on`, camera turn + 5 s
  hold-B run; `build/verify_next2.log` and final `build/verify_next_final.log`):
  - `[shadow-filter] sun mask built-in footprint filter: 8 taps x 2 minor rows, 1.00x, map
    1024, 2 calls rewritten, crossfade 10%, coarse box on, 26775 bytes`; `[shadow-trace] N
    noiseWidth=0`; `0 failed` shaders.
  - Near mode-1 depth span held (`cp[10]` constant in the village, e.g. `-0.00195312` during
    walking), middle depth span held (constant while walking; resizes only on large turn/band
    changes), far depth span constant.
  - Near fit translation moved in whole-texel steps during walking (`cp3/cp7` differences
    were integer multiples of 1/512; the first test build had not applied the near snap
    because it checked mode 0 instead of the trace's mode 1, fixed before the final deploy).
  - Middle crop side held during walking, coverage ratio max 0.764, no shader failures.
  - Remaining: near fit **scale** still changes on camera yaw/band changes (not held); depth
    span resizes on large camera turns/band changes as designed; stock-clock `perf_test.py`
    for the coarse-box shader addition; visual confirmation of the side-lit walking/running
    result by the player. Still open: world-space bias reference calibration, S7 split/cull
    alignment, S6 receiver silhouettes.

### Shadow stability A/B dev option (2026-12-23)

A single Dev tab checkbox, **Shadow stability improvements** (`switchShadowStability`,
default **on**, behind **Show developer options**; debug server `shadowstability [0|1]`),
gates the changes from commits `79ad3cd` ("New shadow stability improvements") and
`df12cfd` ("Second shadow stability changes") together:

- the mode-2 full-slice crop geometry, side/depth-span holds and texel-grid anchor;
- the near mode-1 grid snap and depth-span hold;
- the coarse-layer minimum 3x3 box floor in the mask rewrite.

It does not gate the earlier crossfade/caster-bias scaling (`064b713`, still controlled by
**Consistent shadow detail**), the split range guard (`baf1aa3`), or the older always-on shadow
fixes (host map-texel origin snap, far-cascade mode-2 projection, footprint-aware filter,
60 fps split/fade interpolation). `Consistent shadow detail` remains required for the
crop/hold/near changes too, so turning either option off restores the live crop/filter (turning
the stability option off leaves the crossfade/bias on). Toggling applies from the next shadow
pass, logs
`[shadow] stability improvements on/off`, clears the held crop state, and invalidates shader
variants so the mask is re-translated with `coarse box on/off` (`wwhdCoarseBox` baked in the
mask source and variant key).

Console check (`build/verify_stability_toggle.log`): deployed build logged
`shadowstability on`, `[shadow-filter] ... coarse box on, 26775 bytes`, toggled off ->
`[shadow] stability improvements off`, `[shadow-filter] ... coarse box off, 26776 bytes`,
then on -> `[shadow] stability improvements on`; `0 failed` shaders. This gives the player one
switch to A/B the stability work against the previous shadow behavior for the near-shadow
staircasing report.

Files for the A/B option: `runtime/src/gfx/renderer.{h,cpp}`, `gfx/switch_renderer.h`,
`gfx/deko/backend.cpp`, `gfx/deko/shaders_dk.cpp`, `gfx/area_sample.h`, `interp_fx.cpp`,
`platform/settings_switch.{h,cpp}`, `platform/overlay_switch.cpp`,
`platform/debug_switch.cpp`, `runtime/tools/area_sample_test.cpp`, and the two shadow docs.
Checks: `shadow_crop: ok`, `area_sample: ok`, NRO built (`built build\switch-dk\wwhd.nro`),
deployed and toggle-tested on the console.

### Depth-span hold fix and rotation-invariant depth need (2026-12-25)

A console session log review found the depth-span hold still resizing during normal camera
movement. At the same `band far` (e.g. 3425) the middle context ping-ponged
`depth span 8933 -> 4466 -> 5792 -> 8192`: the old hold reset its peak every 45-step window
(so a window boundary at a low need shrank at once), shrank onto the **tight** ladder, and the
next yaw/band rise immediately grew it back. The light-axis z extent itself also changed ~2x
while turning in place at a fixed band (middle needs ~1421..3165 at band 1395 in a scripted
Outset rotation/walk).

Changes:

- `runtime/src/gfx/shadow_crop.h`: the hold now counts **consecutive** logic steps below the
  shrink deadband (no window-boundary reset), and a shrink lands on the headroom ladder so a
  small rebound does not regrow it. Depth spans use their own `depthHeadroom = 1.5` and
  `depthWindowSteps = 90` (3 s at 30 Hz); side holds keep 1.25 / 45.
- `ShadowCropBounds::diameter`: the projected slice's max corner-pair distance (computed in
  `shadow_crop_slice_bounds`), invariant under camera yaw/pitch/roll for a fixed band. Both the
  mode-2 cascades and the near mode-1 path now use `max(bounds.depth, bounds.diameter)` as the
  depth-span need, so the need no longer oscillates with orientation; the patch is still
  centred on the current slice z bounds and centred on the held span. The projected diameter is
  only ~1.1-1.5x the tight z extent, so D16 precision remains far below the cascade texel size
  (middle ~0.05 vs ~3.4 world units, far ~0.7 vs ~45).
- `runtime/tools/shadow_crop_test.cpp`: consecutive-low shrink, non-consecutive dips, headroom
  shrink target, the observed 4216/6152 oscillation, projected-diameter scaling and rotation
  invariance.
- These changes stay behind the existing Dev-tab **Shadow stability improvements** A/B
  (`switchShadowStability`; `shadowstability 0` disables the crop/hold work, together with
  **Consistent shadow detail** via `stability = shadow_uniform() && shadow_stability()` in
  `hook_027C8270`).
- Gate 1 follow-up (2026-12-25): the near mode-1 fitted x/y extents are held per-axis from the
  full-slice projected bounds (`shadow_crop_apply_x/y`, `shadow_crop_patch_projection_xy`) on
  the tight 1.0 headroom ladder, preserving the whole-texel translation snap and
  rotation-invariant depth hold. `shadow_crop`/`area_sample` host tests pass; NRO built and
  deployed (`crc32 ok`). Console scripted turn/walk: near/middle `cp0`/`cp5`/`cp10` each one
  unique value over 409 trace rows; `shadowstability 0` A/B restored live near fit (54/53/54
  unique) and logged `far crossfade off, coarse box off`; 0 failed shaders, stock clocks.
  Player visual check pending; far cascade `cp10` still varies by design (excluded from holds).

Checks (2026-12-25): `shadow_crop: ok`, `area_sample: ok`; native NRO built
(`built build\switch-dk\wwhd.nro`) and deployed (`crc32 ok`) to the console. A scripted Outset
village rotation/walk (bench state, right-stick turns, pitch and left-stick walk) produced 18
`[shadow-crop]` events before the fix (14 middle depth changes, including the ping-pong) and 5
after the bench load (one load-reset per context plus one middle resize when the band changed);
the middle held side stayed constant. A short `shadowtrace` after the run had 84 `B` rows with
`cp0`, `cp5`, `cp10` each one unique value per context, 0 failed shaders, and stock clocks
(CPU 1020 / GPU 384 / memory 1331 MHz). The fixed NRO is left on the console.
