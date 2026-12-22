# Sun shadow detail mismatch and pop-in between the near and middle cascades

Status: **analysis and implementation record (2026-12-22)**. Console is offline, so nothing has
been deployed or A/B tested on hardware. This page works through the source, decompilation,
existing measurements and earlier attempts to find why rocks, bushes and other surfaces visibly
change shadow detail at the near/middle split, and evaluates implementation directions.

**Update:** the reviewed, reduced implementation (tight mode-2 crop side + windowed hold, and
near/middle mask crossfade) is behind one Picture-tab option, **Consistent shadow detail**
(`switchShadowUniform`, default on), recorded in
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md); host tests passed
and the NRO was rebuilt and deployed. The first console build exposed a crossfade split-lookup
bug (cascade 1 appeared absent because `uf_remappedPS[1].x` held the far split, not the
near/middle split); the fix is to use `min(uf_remappedPS[1..3].x)`, documented with the diagnosis
in section 6 of that file. Caster-bias normalization and dither normalization were deferred after
review (see the review section there for why).

Related pages:
[shadow-system.md](shadow-system.md) (current reference),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (original mask/shadow code review),
[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) (crop side, host-texel snap, crop hold),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md) (grazing footprints, filter limits),
[shadow-distance-plan.md](shadow-distance-plan.md) (removed layout research),
[shadow-multipass-rewrite.md](shadow-multipass-rewrite.md) (removed four-cascade implementation notes).

## 1. Executive summary

The near/middle detail jump is not one bug. It is the sum of several independent multipliers,
and the hard per-pixel cascade switch turns them into a visible pop instead of a smooth change:

1. **The two cascades have very different world-space texel sizes at their shared split.**
   Every cascade has 1024x1024 texels by default, but the middle cascade's projection is sized by
   the *far* end of its band, and the game's own split formula makes that far end about 3.3-3.4x
   farther than the near band's far end. Even with a perfect crop that is a ~3.4x linear
   (roughly 12-16x area) resolution jump at the split.
2. **The two cascades use different projection modes.** Cascade 0 uses mode 1 (the tight
   bounding rectangle of the frustum slice on the light's two axes, no square crop). Cascades 1/2
   use mode 2 (a square whose side is the 3D corner-to-corner diagonal of the whole slice,
   `mWorkspace.mDiameter`), which wastes texels outside the slice's actual light-space footprint.
   This adds another ~1.1-1.5x linear loss on the middle side, and the mode 1 rectangle can be
   anisotropic (`cp[0] != cp[5]` in trace logs), so near vs middle not only differ in size but in
   sampling shape.
3. **The mask selects one cascade with a hard branch per pixel.** The decompiled sun mask counts
   which split thresholds the receiver crosses, takes `roundEven(count)` as the array layer, and
   branches to one of three matrices. There is no crossfade between the internal cascades and no
   interpolation of map samples. The split lines sweep across stationary rocks/bushes as the
   camera/boom/height changes (`middle` is camera-derived), so a single object is split into a
   sharp half and a coarse half, then flips wholesale.
4. **Caster depth bias is shared in normalized depth, not in world space.** The game sets one
   polygon offset for all three cascades (`mFadeDistance = 3`, `mDistance = 80`, turned by deko
   into `objects units = 3`, `slope = 80/16 = 5`). Normalized depth maps to a larger world
   distance in the middle cascade because its depth range is larger and its texel is coarser.
   Caster shadows therefore shift/grow/detach differently at the near/middle handoff, and
   self-shadowing/contact changes; rocks expose this as an outline/offset jump, foliage as a
   thicker/thinner or missing shadow.
5. **Thin foliage/bush casters lose coverage in the middle map.** The same caster lists are
   drawn in cascades 0 and 1, but a leaf or twig that is 1-2 near texels wide is sub-texel in
   the middle map. Alpha-tested cutouts vanish or merge, and hardware 2x2 PCF / bilinear
   filtering over the larger texels turns leafy patterns into blurry blobs. At the switch the
   shadow changes shape and softness; bushes pop more than solid rocks because their silhouette
   frequency is much higher than the middle map can represent.
6. **Blur/dither/filter response is not in the same units across cascades.** The game's mask
   dither offset is in normalized shadow UV; its world-space radius is proportional to the
   cascade's crop world extent, so the middle cascade's dither/penumbra is several times wider
   in world units than the near one. At 1024 maps the always-on footprint filter uses its
   single-compare bypass when the receiver footprint is below 2 host texels; the middle map is
   magnified near the split (roughly 1/3-1/2 of a texel per mask pixel at the seam in the
   normal layout), so it bypasses the filter too and shows raw 2-texel bilinear softening,
   while the near map is near or above 1 texel per mask pixel and stays sharp. The filter's
   tap support caps at 8/12 major taps (9/13 host texels) and does not fix the gap at extreme
   grazing footprints.
7. **Middle map crop size is recomputed every shadow pass.** Mode 2 uses
   `mWorkspace.mDiameter`, recomputed from the frustum slice of the current band. The old
   crop-side hold was removed with the non-default modes. When the camera boom/height changes
   `middle`/`far`, the middle map's world texel size and grid change, re-rasterising every caster
   and changing the detail level; this adds temporal boiling on top of the seam.
8. **60 fps split interpolation can disagree with the culling job.** `hook_027987BC` changes
   split distances for the drawn pass only when `split_blend_on()` and restores the game's exact
   values after the pass because the worker cull job (`027C93A8`, launched from child 10) reads
   them. On a blended pass the draw can use interpolated split thresholds while the cull job
   culled casters against the exact 30 Hz band. A caster just outside the exact band but inside
   the interpolated one (or vice versa) can be missing from the cascade map that the mask selects,
   producing a pop or vanishing shadow at the seam. This needs an A/B test with
   `WWHD_INTERP_SHADOW_SPLIT=0` once the console is online.

The dominant issue is (1)+(2)+(3), amplified by (4)-(6). Fixing only one of them reduces the
jump but does not unify detail; the promising directions are a combination of a
density-preserving crop/projection change, per-cascade bias/softness normalization, a mask
crossfade, and (if the GPU/CPU budget permits) a third world cascade. A selective higher
resolution for the middle layer is the most direct "add detail on medium" route, at a real
renderer complexity and fill cost.

---

## 2. What the current Default pipeline actually does

### 2.1 Ranges and split selection

`hdLayerShadow_c::calculateShadowRanges` (`decomp/wwhd_src/hd/hd_layer_shadow.cpp:455-571`,
tuning block at `0x101F8994`):

```
height          = camera->mHeight + camera->mHeightOffset - mHeightOffset(70)
heightAdj       = clamp(-height * mNormalHeightScale(2), -100, mMiddleMaximum(900))
baseMiddle      = |eye - target| * mNormalDistanceScale(2.5)
middle          = clamp(baseMiddle - 4 * heightAdj, mMiddleMinimum(300), mMiddleLimit(1000))
far             = middle + clamp((middle - 30) * (2500/1000), 500, 2500)
near            = 30
depth           = 14000 (sLayerShadowStageDepth)
```

Consequences:

- For normal gameplay `middle` is typically 300-1000 and `far` is roughly
  `3.5 * middle - 75` (e.g. `30 / 420 / 1395 / 14000` in the session logs; max
  `30 / 1000 / 3425 / 14000`). So `far / middle` is always about **3.3-3.4**.
- Cascade 0 covers `[near, middle]`; cascade 1 covers `[middle, far]`; cascade 2 covers
  `[far, depth]` and draws **models only** (`hdLayerShadow.cpp:748-785`). Cascades 0 and 1 draw
  identical model/world/effect lists; there is no cascade-specific shader or mesh LOD.
- Demo/event/special cameras override the ranges (hard-coded small ranges in
  `configureShadowDemoRange` and special branches). Those layouts also switch at fixed edges.

### 2.2 Projection modes: the near pass is not the same kind of map as the middle pass

`drawShadowPass` (`hd_layer_shadow.cpp:640-641`) assigns:

```
cascade 0: mode = mFirstMode ? 1 : 0     // retail mFirstMode is set -> mode 1
cascade 1/2: mode = mOtherMode ? 0 : 2   // retail 1 -> mode 0 (fit); port sets 0 -> mode 2
```

The port's `stabilize_far_cascades()` in `runtime/src/interp_fx.cpp:3447-3463` finds the
retail tuning block by its 18-float signature and sets `mOtherMode` (`base+0x4A`) to 0, so far
cascades use the texel-quantized cropped projection instead of the retail fit projection.

`agl::shadow::configureProjection` (`decomp/wwhd_src/agl/ShadowProjection.cpp:8-137`) does:

- **mode 0**: runs `fitProjection` (`ShadowProjectionFit.cpp`) to fit an oriented projection
  around the workspace bounds, then uses those bounds. Retail far cascades used this; it has no
  origin texel quantization and shimmers on the low-res far maps.
- **mode 1** (cascade 0): skips `fitProjection`, computes the projected bounds of the 8
  workspace corners in the light's view, and creates a correction that maps the **tight
  axis-aligned rectangle** `[minX,maxX] x [minY,maxY]` to `[-1,1]^2` (and depth bounds to
  `[-1,1]`). No square crop, no `quantizeDown` on the origin. The x and y scales can differ
  (`cp[0] != cp[5]`), so near texels are anisotropic in world space.
- **mode 2 with `mCropEnabled`** (cascades 1/2): takes
  `radius = mWorkspace.mDiameter / 2` and replaces the rectangle with a **square of side
  `mDiameter`** centered on the projected bounds center. `mWorkspace.mDiameter` is the largest
  corner-to-corner distance of the camera frustum slice (the 3-D diagonal of the 8 corners,
  `aglShadowPopulateWorkspace` / `GeometryProjection.cpp`). The origin translation is snapped
  with `geometry::quantizeDown(translate, dimensions->mWidth / 2)`. The port's
  `hook_027C8270` replaces `dimensions->mWidth/Height` (guest 1024) by
  `render::shadow_map_pixels()` around the call so the snap is a whole **host** texel at 0.5x/2x
  maps; at 1x it is a no-op.

The 8 workspace corners are a camera-frustum slab `[d0, d1]` transformed into the light's
orthographic space. For a vertical FOV 60 deg and 16:9 aspect, the frustum half extents at
depth `d` are `(1.026 d, 0.577 d)`, so the far-plane opposite-corner distance is about
`2.354 * d`. Thus for a band whose far edge is `d1`:

- mode 2 square side `S2 ≈ 2.354 * d1` (far plane dominates; the near/far mixed diagonal is
  smaller for normal bands).
- mode 1 rectangle max extent is bounded by the same 3D diagonal, and is usually noticeably
  smaller because it only uses the projection on the light's two axes; its short axis can be
  much shorter than its long axis, so its x/y scales differ (`cp[0] != cp[5]`; the
  Continuous+ trace's mode-1 cascade 0 shows the separate x/y scales, and a normal near band
  uses its own projected extents the same way), while cascade 1's mode-2 square is isotropic
  (`cp[0] == cp[5]`, 2/side).

### 2.3 Resolution arithmetic

For a 1024 host map (`Shadow maps = Original`), a band ending at `d1`:

- **near** (mode 1): world texels are `W1/N` and `H1/N` where `W1,H1 <= D(d0,d1) ≈ 2.354 d1`
  (often ~1.7-2.1 d1 for the projected footprint), and `N = 1024 * shadow_scale`.
- **middle** (mode 2): isotropic world texel is `S2/N ≈ 2.354*d1/N`.

At the near/middle split `d1 = middle`:

```
near texel_world   ~= (c1 * middle) / N          c1 ~ 1.7 .. 2.35
middle texel_world ~= (2.354 * far) / N
ratio middle/near  ~= (2.354/ c1) * (far/middle) ~= (1.0 .. 1.4) * 3.3 = 3.3 .. 4.7x linear
area ratio          ~= 11 .. 22x
```

For the typical log layout `middle=420, far=1395`, `N=1024`:

- middle: `2.354*1395/1024 ≈ 3.2` world units/texel;
- near: bounded above by `2.354*420/1024 ≈ 0.97` world units/texel, likely
  ~0.7-0.9 in the light-projected rectangle.

So **immediately on the middle side of the split an edge is about 3-4x blurrier/thicker in
world/angular units than the near side**, even before bias/dither differences. If the player
sets **Shadow maps = Fast** both get twice as coarse (ratio unchanged); **High** makes both finer
(ratio unchanged). This is why changing the map scale cannot unify detail, only move the
absolute quality.

### 2.4 The mask does a hard per-pixel switch

Decompiled mask shader (`build/mask_gl/239a8daca05e5fd9_ps.glsl`):

- lines 133/147/153 compare `-R2i.z` (receiver view depth) against the three threshold uniforms
  `uf_remappedPS[1..3].x` and sum the results;
- line 354 writes the layer index `roundEven(R0i.w)`;
- lines 216-326 branch to matrix block A (`uf[6..9]`), B (`uf[10..13]`) or C (`uf[14..17]`),
  according to the threshold count;
- the only blend is the game's two-bit penumbra dither weight `0.8/0.2` (lines 400-404) and a
  far-distance fade (`uf[18]`, lines 356-361, 404); there is **no blend between internal
  cascade matrices or maps**. `hdShadowEnvironmentParameters_l` has separate near/far fade
  ranges (`+0x1D4`: near fade width 200; far fade width `middle - near`, ≈390 at the normal
  layout and ≤970 at the max layout) at the outer boundaries of the whole shadow range, not
  at the near/middle boundary.

`mBlend = 0.45` is stored in `constructLayerShadow` (`hd_layer_shadow.cpp:199`) but no
cascade-blending code reads it in the decompiled layer; it must not be mistaken for an existing
crossfade.

Consequences:

- A rock/bush straddling the split is rendered in two different maps in one frame; the boundary
  is a visible line in the shadow. Because `middle` is camera-derived, the line moves over a
  stationary scene as Link walks, runs, or changes height; each pixel flips hard between the
  two renderings.
- The seam position is interpolated at 60 fps (`hook_027987BC`), so on a 60 fps mode the line
  can move sub-step as well.

### 2.5 Caster bias

`drawShadowPass` applies one polygon offset state for all cascades before drawing the whole
shadow surface (`hd_layer_shadow.cpp:719-722`):

```
resetShadowDepthBias(&bias);
setShadowDepthBias(&bias, layer->mFadeDistance);  // 3
setShadowDepthSlope(&bias, layer->mDistance);     // 80
applyShadowDepthBias(&bias);
```

Deko translates the Latte registers in `runtime/src/gfx/deko/draw.cpp:3134-3144`:
`units = PA_SU_POLY_OFFSET_FRONT_OFFSET` (3), `slope = PA_SU_POLY_OFFSET_FRONT_SCALE / 16`
(80/16 = 5); it passes `{units, 0, slope}` to `dkCmdBufSetDepthBias` and enables polygon offset
when the guest turns `OFFSET_FRONT_ENABLED` on.

The projection's depth scale is `scaleZ = 2 / depthSpan` (`configureProjection`, ray correction
rows), where `depthSpan` is the light-space depth extent of that cascade's slice. A normalized
depth offset therefore becomes approximately `offset_norm * depthSpan` world units along the
light, and the slope term scales with the cascade's projected depth gradient (which grows with
the coarser texel). The middle cascade has a larger `depthSpan` and ~3-4x coarser texels than
the near cascade, so the same `3/80` biases middle casters by a larger world distance. This
both shifts the shadow edge and changes contact/self-shadowing at the handoff — the historical
Low notes ([shadow-low-single-pass-gpu-research.md] 2 C) explicitly observed this effect:
the merged cascade's normalized bias was much larger in world space and suppressed near self-
shadowing. `mDepthBias = -0.2` and `mBiasParameters = (1.25, 1.75, 0.001, 0.0001)` are stored
in the environment; their consumer is not fully verified in the decompiled code and they must
not be assumed to compensate for the polygon offset (see shadow-system.md section 2).

### 2.6 Receiver normal offset, dither, filter

- **Normal offset** (`build/mask_gl/...`: lines 190-214): `20 * (1 - |N.L|)^9` world units
  along the reconstructed receiver normal. It is world-space and shared by every cascade, so it
  is not itself a near/middle difference; it can interact with the resolution/bias difference
  on rocks with rough/slanted normals and on thin foliage.
- **Dither** (same glsl lines 330-392): a screen-space hash gives offsets in `[-1,1]`; the
  offset is `0.01 * mNoiseWidth * dither` in **normalized shadow UV**, with the second compare
  using `1.5x` the offset. World-space penumbra width = `offsetUV * cascadeWorldExtent`, so the
  middle cascade's dither radius is proportional to its ~3-4x larger crop/world extent (if
  `mNoiseWidth` is the same). The actual retail `mNoiseWidth` / `uf[19].x` value has never
  been read back and is a documented open question (shadow-sampling-breakdown 8.6). Even if
  the absolute value turns out small, the near/middle ratio is ~3-4x.
- **Built-in footprint filter** (`runtime/src/gfx/area_sample.h`): rewrites both compare calls
  into `wwhdShadowWide`; at `smax <= 2` host texels it returns to one `texture(t, p)` call
  (the game's single 2x2 compare). At 1024 maps the middle cascade is magnified near the seam:
  e.g. at the normal layout a mask pixel at the seam covers ~`r * 2*tan(fov/2)/540` ≈
  `420*0.002138 ≈ 0.9` world units, while a middle texel is ~3.2 world units, so
  `smax ≈ 0.3` host texels -> **the filter bypasses to the game's single compare**. The same
  compare over a 3.2-unit texel produces a ~6.4-unit linear soft edge, while near (texel
  ≈0.8 units, `smax ≈ 1`) produces a ~1.6-unit edge. The difference is raw map magnification
  plus the hardware 2x2 PCF support, not the filter being enabled/disabled.
- At grazing/far footprints where `smax > 2`, the filter spreads up to 8 major taps (line,
  9-texel support) at 1024/512 maps or 12 major taps (13-texel support) at 2048+ maps, with
  up to 2 minor rows (strength 1.0/1.25). It helps band-limit aliasing but cannot recover
  detail missing from the middle map; above the cap the footprint is under-covered (the
  historical fallback is LOD/prefiltered visibility, not yet implemented).
- **Dither world width** and **map magnification** also mean the middle shadow edge is both
  blurrier and noisier at the seam than near; when the pixel flips to near, the shadow snaps
  sharp and its center shifts by the bias difference.

### 2.7 Map crop size is live

In mode 2, `mWorkspace.mDiameter` is recomputed from the current band each pass. The old
`shadow_fit.h` hold (tight footprint / deadband) was removed on 2026-12-22 together with the
non-default modes, leaving the game's per-frame side; **the reduced follow-up implementation
restores an always-on tight side + windowed hold for the mode-2 cascades** via
`runtime/src/gfx/shadow_crop.h` and `hook_027C8270` (see
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md)). Before that
change:

- the middle/actor map scale can change every time the camera changes the split band;
- every resize re-rasterises the entire map at a new world texel size and changes the grid;
- the middle map's texel size is not constant during a walk, adding "breathing" and extra
  shimmer to the detail jump. Historical measurements in shadow-middle-pass-plan show
  `[shadow-fit]` resize lines every 1.5 s / per turn with the old tight hold and the reason
  the deadband was added; the final removal left the game's live side again.

### 2.8 Port-specific 60 Hz culling mismatch (to test)

`runtime/src/interp_fx.cpp`:

- `hook_027987BC` (split hook) blends `surface.mpDistances` only when
  `g_in_shadow_pass && split_blend_on()` and records values to restore after `drawShadowPass`.
  The comment says the restoration exists because the next pass's culling cascade job
  (`027C93A8`) reads the array.
- `interp.cpp:1085-1133`: `shadow_cascades_launch` copies the step's exact camera view/projection
  into `mem::kFixShadowCam` on record / 40 fps blended record passes and `hook_027C93A8` points
  the worker's `r5/r6` at that copy. The cull job still chooses/reads cascade splits from the
  30 Hz range state, not from the interpolated values the drawn pass used.
- On a 60 fps blended logic pass (t < 1), receiver selection and the map projections use
  interpolated split distances/fades, while the cull job's cascade bands are the exact 30 Hz
  values. A caster near a cascade band edge can be culled from the interpolated map that the
  mask selects; its shadow then misses/pops at the seam. The exact-camera copy avoids the
  larger camera mismatch but does not copy interpolated splits.
- Similarly, if any caller restores the game's split values before the worker reads them, the
  cull and draw can disagree for one pass. Debug `WWHD_INTERP_SHADOW_SPLIT=0` disables the
  split blend and is the clean A/B for this cause. Log `[interp] shadow cascades: camera ...
  not taken from the exact camera` once if the exact camera path failed; that would be a
  separate cull-camera inconsistency.

This is not the main cause of the *static* detail difference, but it can be a large share of a
motion-dependent pop/flicker at the near/middle seam and is cheap to check first on the next
console session.

---

## 3. Root-cause list, evidence and confidence

| # | Root cause | Where confirmed | Effect on rocks / bushes / all surfaces | Confidence |
|---:|---|---|---|---|
| 1 | Band-width texel density jump at the split (`far/middle` ~3.3-3.4 plus shared N maps) | decomp `calculateShadowRanges`; projection scale math | middle halves/rocks are 3-4x coarser immediately after the split; edges snap sharp/blurry and widen/narrow | **Certain, primary** |
| 2 | Mode 1 tight rectangle (near) vs mode 2 3D-diagonal square (middle), including anisotropy and mode-2 square waste | decomp `configureProjection`, `drawShadowPass`, workspace; trace `cp` | middle loses another ~10-50% linear vs tight footprint; near/middle sampling shapes differ; middle edges softer/blobbier | **Certain, primary** |
| 3 | Hard per-pixel threshold switch, no internal cascade crossfade; split line sweeps with camera | mask GLSL lines 133-354; `calculateShadowRanges`; fade ranges only outer | a rock spanning the split has a visible seam line; stationary objects pop as the seam crosses them; all receivers | **Certain, primary** |
| 4 | Single normalized caster polygon offset `3/80` across cascades -> world bias scales with depth range/texel | decomp bias setup; deko `draw.cpp:3134-3144`; Low notes | shadow edges shift/expand/contract at the seam; rocks show outline/contact jump, bushes thicken/thin or detach; self-shadowing changes | **High, source + historical observation; magnitude to measure** |
| 5 | Middle map can't resolve thin foliage/bush alpha-tested casters | same caster lists cascades 0/1; texel ratio 3-4x; filter/mask | leaves/branch silhouettes disappear/merge in middle, reappear in near; bush shadow shape pops; grass/trees/wood similarly | **High, primary for bushes** |
| 6 | Mask dither world radius scales with cascade world extent; middle is magnified at the seam; filter bypass at smax<=2 and capped at 8/12 taps | mask GLSL 330-392; area_sample filter; projection math | middle edge is several times wider/softer and noisier than near; at grazing angles middle/far hit filter cap and wave/alias; pop at switch | **High; absolute dither value unmeasured** |
| 7 | Mode-2 crop side recomputed per pass from band (no crop hold before the follow-up; **addressed by the 2026-12-22 tight crop + windowed hold**) | `hook_027C8270` current code; historical shadow_fit logs; `docs/shadow-near-middle-implementation.md` | middle detail "breathes"/boils while moving/turning; changes at the same time as split seam makes pop more noticeable | **Medium-high before fix; mitigated by tight crop/hold** |
| 8 | 60 fps split interpolation vs exact-split cull job mismatch | `interp_fx.cpp` split hook restore; `interp.cpp` cull exact camera; architecture | missing casters near moving cascade band edges -> shadow pop/vanishing at seam only at ≥60 fps/40 fps modes; A/B `WWHD_INTERP_SHADOW_SPLIT=0` | **Medium, port-specific; test required** |
| 9 | D16 depth precision / depth span differs by cascade | `is_shadow_map` format 5 -> D16; `ShadowMap` format/clear; projection depth scale | small depth comparison jitter/acne difference at seam; secondary to resolution/bias; quantify before changing format | **Low-medium; likely minor** |
| 10 | No cascade-specific caster LOD/cull difference for near/middle | `drawShadowCascade`: same lists for index 0/1; cascade 2 is models-only | rules out a common guess: near/middle differ by map, projection, bias, filtering, not by which casters are submitted (except cull edge mismatch #8) | **Certain (negative)** |
| 11 | Split motion + camera-derived `middle`/`far` | `calculateShadowRanges`; 60 fps split interpolation | not a resolution bug by itself, but it is the trigger that sweeps every discontinuity over every surface | **Certain, amplifier** |

Notes:

- `mCascadeScales`, `mBiasParameters`, `mDepthBias` are not the source of the main
  resolution difference; their consumers are not fully verified in the decompiled layer and
  the old docs' "lookup normal offset in texels" reading was a guess. The mask's normal offset
  is the explicit `20 * (1 - |N.L|)^9` world offset.
- `drawShadowCascade` draws the same model/world/effect lists in cascades 0 and 1, so the
  near/middle difference is not a different caster set or a different shader. Cascade 2 being
  models-only is a separate, later-handoff pop (far actors), not the near/middle rock/bush pop
  (though bushes/actors that cross `far` also pop at that handoff).
- Both TV and GamePad surfaces have their own `ShadowContext` per cascade (`mpViews` stride
  `0x5B4`), so any fix that changes projection/mode/bias must be applied per context, not only
  to the first one, and must not leak state across Surfaces.

---

## 4. Thought experiments: ways to unify detail

The options below are ordered by effort/risk, with a performance-quality assessment. Every
option is evaluated against the required minimum: 30 fps at 1280x720, stock 1020 MHz CPU and
384 MHz GPU profile, and no console verification is possible yet.

### 4.1 Free (same pass count, same draw count) options

#### A. Make the middle/far projection tight instead of a diagonal square

Two variants:

1. **Use mode 1 for cascades 1/2** (same projection kind as the near pass). The tight
   rectangle uses the actual projected `[minX,maxX] x [minY,maxY]` bounds, removing the 3D
   diagonal waste completely. For a typical footprint it saves roughly 10-40% linear on the
   long axis and much more on the short axis; the near/middle detail ratio drops by that same
   factor. Near/middle then use the same algorithm (no mode mismatch), though both remain
   anisotropic rectangles.
   - **Critical complication:** mode 1 has no built-in `quantizeDown` of the origin. Switching
     middle to mode 1 without adding host-texel origin quantization will re-introduce the
     walking-speed grid phase / edge crawl that the port's mode-2 host snap fixed. You would
     need to quantize the projection's clip-space x/y translation to `2 / shadow_map_pixels`
     in `hook_027C8270` (or after `configureProjection`) for *every* cascade, and ensure the
     cull job uses the same projection/slices. This is implementable in the existing hook, but
     must be validated against `mSecondProjection`/mask matrices and cull planes; the cull job
     calls the same context path so it should share it, but a 1-texel shift needs margin on
     cull bounds.
   - **Another complication:** mode 1's depth range is still tight; the caster bias normalized
     offset still needs per-cascade scaling (section 4.1 B).
   - **How to select mode 1 in the current runtime:** `drawShadowPass` overwrites
     `mpViews[i].mMode` from `sLayerShadowTuning` every shadow pass (`mFirstMode`/`mOtherMode`
     only produce mode 1 for index 0 and mode 0/2 for the rest). A runtime hook can override
     the mode of views 1/2 after that assignment and before `updateShadowSurface` consumes it
     (e.g. in `hook_027987BC` before the original call, using `mpViews + i * 0x5B4` and
     `mMode` at `+0x7C`), and the same policy must be visible to the worker cull job. Test with
     `shadowtrace` `M` rows to confirm modes change and `B` rows to confirm scales/origins.
2. **Keep mode 2, shrink only the square to the tight footprint side** (the old
   `shadow_fit_tight_side` idea: `max(extentX, extentY) * margin`, margin 1.06), plus the old
   windowed peak/deadband hold (12-step shrink deadband, 1.5 s window) so yaw rotation does not
   resize the crop. This preserves the game's quantized mode-2 origin snap, is much simpler and
   has tested math from the removed `shadow_fit.h`. It keeps a square (isotropic texels) and
   gives the documented roughly ~1.3x area gain (≈10-15% linear in typical traces; the old
   worst-case/log claims "about a third more texels per unit area"). It does **not** remove the
   mode difference by itself, only helps medium.
   - Margin 1.06 is needed because the mask dither and normal offset read slightly outside the
     crop; too small a side clips sampling at the screen edge and can show a lit/dark border.
   - A hold can widen the crop when the slice changes; that makes detail coarser for 1.5 s.
     Better long-term: derive a deterministic crop side from the band and quantize it, or keep
     the deadband but only apply it to mode 2 actor/middle with a UI-free fixed policy.
   - Old logs showed `[shadow-fit] crop side A -> B` lines every 1-2 s without a proper
     deadband; with the 12-step deadband, crop-side changes were nearly eliminated during
     yaw/walk. The current port has no hold, so even just re-adding a correct tight hold is a
     measurable stability gain.

**Verdict A:** the cheapest quality gain; do it first (with origin quantization and per-context
application). It reduces the density mismatch by maybe 1.2-1.5x linear, not enough alone to
remove a 3-4x jump, but strictly improves medium detail at zero GPU cost.

#### B. Normalize caster bias per cascade (constant world-space bias)

Use a per-cascade scale on the polygon offset registers (or adjust the bias state per
`drawShadowCascade` call) so the **world-space caster displacement** is the same in near and
middle. The intention is not to change overall shadow look but to remove the edge offset/shape
jump and self-shadow difference at the seam.

- Two directions to test:
  - **Match middle down to near's world bias** (reduce middle's normalized offset): preserves
    near contact shadows, improves middle shadow alignment, but may introduce acne/self-shadow
    on middle surfaces (near's small world bias may be too small for the middle depth/texel
    resolution; the Low experiment suggests coarse maps rely on larger normalized bias).
  - **Match near up to middle's world bias**: makes near cleaner/less self-shadowed (matching
    the coarse pass's cleaner look), but risks peter-panning/detached contact shadows in the
    near field. Because the player is close to near objects, this is more visible.
- A middle ground is a single target world bias calibrated by the far-edge/near-grazing tests
  and increased only if acne appears. Also consider scaling the **slope** term separately from
  the constant term: slope is what grows with texel size; constant affects depth range.
- Implementation points:
  - `hook_02737D54` (`drawShadowCascade`) is currently a pass-through weak hook; it receives
    `info` with `mIndex` at `info+0`. It could set a thread-local/current-cascade marker for
    deko, or call the guest bias setters with scaled values around the original call if the
    bias struct/API allows. `drawShadowPass` sets the bias once before `drawShadowSurface`;
    the bias remains active across all cascades, so changing it inside `drawShadowCascade`
    requires either issuing the bias change from the hook (guest state) or scaling in deko at
    draw time.
  - **Deko-side scaling** is attractive: `draw.cpp:3134-3144` already translates the polygon
    offset to `dkCmdBufSetDepthBias`. If the runtime hook records the current cascade index and
    the per-cascade bias scale for the shadow pass, deko can multiply `units`/`slope` only for
    shadow-map draws. This keeps guest memory untouched and avoids recompiling hooks; it needs
    a tiny host state handoff and a per-cascade scale from the projection depth spans. The
    scale must be per-context (TV/GamePad); deko draws are in submission order so the hook's
    current index is reliable if no parallel render threads interleave; use a thread-local or
    per-surface map keyed by shadow target if needed.
- **Verdict B:** high value for the shape/offset part of the pop, essentially free GPU. Needs
  empirical calibration and acne checks; pair with A.

#### C. Normalize receiver dither and filter softness across cascades

- **Dither**: the mask's `0.01 * mNoiseWidth` UV offset produces a world-space penumbra whose
  radius scales with the cascade crop width. To equalize the look, either:
  - scale the dither offset per selected cascade by `nearExtent / thisExtent` in the mask
    shader, or
  - inject a per-cascade noise width uniform and use the same uniform for all; or
  - accept it if `mNoiseWidth` is tiny after measurement.
  This requires rewriting the mask shader's dither section (before the two compare calls) so
  it selects a per-cascade scale. The mask has three thresholds; the cascade index is already
  computed as `R0i.w`/`R3i.z`, so deriving a scale from the selected matrix's row lengths or
  from three injected constants is straightforward. It must be folded into the same shader
  rewrite that already handles `rewrite_shadow_area`; the filter expects the two texture call
  shape, so order the rewrites carefully and bump `kTransVersion` / update the variant key and
  test.
- **Filter softness**: the filter's footprint-aware width is good for band-limiting, but when
  the middle map is magnified the hardware's fixed 2x2 compare gives a 2-middle-texel blur
  (~6 world units at the seam) while near gives a ~1.6-unit blur. There is no way to make
  middle sharper by filtering. To visually match, one can reduce near detail as in option E
  (depth-dependent blur floor) or raise middle resolution as in F. Do **not** blindly widen
  the middle filter: it makes the coarse pass blurrier and does not recover detail.
- **Normal offset** is already world-space and identical across cascades; leave it alone
  unless measurements show rough-normal artifacts. Do not replace it with a slope-term hack
  without testing acne on sloped rocks and thin foliage.

#### D. Mask crossfade at the internal near/middle split

This is the standard cascaded-shadow-map stabilization: instead of a hard branch at threshold
`middle`, compute a blend weight over a small world/depth band around each internal split and
sample both cascades' maps/matrices with the same screen-space dither offsets, mixing the two
shadow results.

- **What it fixes:** removes the hard discontinuity line and temporal pop when the split
  sweeps over a rock/bush; a pixel transitions smoothly from near detail to middle detail.
  It works on every receiving surface because the mask is screen-space and common to all
  materials. It does not require a new shadow pass or extra render target.
- **What it does not fix:** middle still has lower resolution; the transition band shows a
  gradual sharp→blur change rather than a snap. With different bias/dither/scale, the blend
  shows ghost double edges or a dark/light band unless bias (B) and dither (C) are normalized
  too. The blend band width must be chosen (e.g. 10-20% of the split distance or a fixed
  ~50-150 world-unit / few-percent depth band) to stay visually narrow; too wide doubles shadow
  cost in that band and shows two different casters.
- **Mask shader implementation:**
  - The current decompiled mask selects a matrix and layer from the threshold count and
    executes one pair of `texture(textureUnitPS1, vec4(...))` calls (two dithered compares).
  - A crossfade rewrite needs receiver depth `-R2i.z` (already in `R2i.z`), the split
    thresholds (`uf_remappedPS[1..3].x`), and weights for up to two adjacent matrices. For
    example, near the first split `t = clamp((depth - middle + halfBand) / band, 0, 1)`, sample
    cascade 0 and cascade 1 via their matrices/layers, blend the two weighted compare outputs
    (or blend the selected UV/weight inputs before filtering; sampling both maps with the same
    dither pattern is simpler). Handle the same at `far` if cascade 1/2 blend is also desired.
  - The **built-in filter integration is the main complication**: `rewrite_shadow_area`
    currently expects exactly two `texture(textureUnitPS1, vec4(...))` calls and replaces
    both with `wwhdShadowWide`. Crossfade requires extra calls (usually 2 or 4 more when both
    cascades are active). Options: (a) implement the crossfade *inside* the filter helper so
    it takes two matrix/layer inputs and weights, or (b) make `wwhdShadowWide` per-cascade and
    extend `rewrite_shadow_area` to accept 4 calls; (c) restrict blending to the transition
    band by branching to 2 single compares vs weighted; (d) pre-compute both UVs and call a
    new helper that does per-cascade filtering + blend. In all cases the generated source shape
    changes -> bump `kTransVersion`, update the mask variant key (map width plus any new
    constants), and expect a new DKSH compile/cache record on first use.
  - Branch divergence in the mask: keep the extra sampling inside `if (weight > 0)` / around
    the threshold band so the common (unblended) pixels keep the current cost. On Maxwell, a
    warp with a mix of band/non-band pixels may execute both paths; the band is narrow so the
    average overhead is small. Measure with perf_test when console is available.
- **Verdict D:** strongest low-cost *popin* fix (no extra passes), medium shader complexity and
  potential visual ghosting if not paired with B/C. Strong candidate for Phase 1/2.

### 4.2 Same number of layers, different split allocation (no new pass, no renderer change)

#### E1. Move the near/middle split outward to reduce the ratio (reduce detail on near)

The split `middle` controls cascade 0's extent (∝ middle) and the seam position; `far` controls
cascade 1's extent (∝ far). Changing the split hook to move `middle` closer to `far` reduces
`far/middle` but (crucially) mode 2's square side is dominated by the **far plane of the
middle band**, i.e. `far`, so moving `middle` barely increases middle detail. It mainly
coarsens the near map until the two texel sizes approach each other.

- Zero renderer/pass cost; one split math change in `hook_027987BC` (and fade ranges `027FB678`).
- Cost: near-field shadows become blurrier/noisier (near currently exploits 1024 texels over a
  small band); loses crisp bush/rock self-shadowing at the closest range, precisely the detail
  players notice. Also moves the seam; total world range `far` unchanged.
- **Verdict:** a cheap A/B to quantify how much of the complaint is "middle too blurry" vs
  "near too sharp"; not the recommended final answer for "most beautiful" because it lowers
  the best-looking part of the picture. If paired with 2x map scale (High) it could give a
  uniform medium-quality look at higher cost, but still no real detail gain.

#### E2. Render near at lower effective resolution / blur near by distance (reduce detail on near)

- Either make cascade 0 sample/render a lower-resolution map (e.g. half-resolution near layer,
  or use the mode-2 square for near to waste ~1.3-2x texels and remove anisotropy), or add a
  **depth-dependent minimum blur footprint** to the mask so near receivers far from the camera
  (approaching the seam) are progressively softened to the angular texel size of the next
  cascade while close near receivers stay sharp.
- The shader-based "angular detail floor" is interesting: at receiver depth r, desired blur
  world width ≈ `texel_middle` (constant per cascade) ≈ `f * 2.354 / N`; near loses detail
  only as it nears the seam, not up close. Implement by clamping the footprint used by
  `wwhdShadowWide` to at least a depth-scaled value, selecting wider taps even when `smax <= 2`;
  however this **increases tap cost** in near (more taps to fake blur) and deliberately throws
  away resolution. Using a lower-res near map is cheaper (fewer texels to fill) but requires
  per-cascade target sizing in deko (see F).
- **Verdict:** useful as a softness equalizer with crossfade; not "most beautiful" alone.
  Preserve close-up sharpness at minimum.

#### E3. Change `far` instead of `middle` (shrink world shadow range)

Not a detail unification fix: lowering `far` reduces the middle crop side and thus improves
middle texel density, at the cost of losing world shadows beyond the new far (cascade 2 is
models-only). Could be combined with a third world cascade or far-actor retention; noted to
show the trade. Do not silently regress world shadow range.

### 4.3 Add real detail to the middle cascade

#### F1. Raise the global `Shadow maps` scale (2x option)

- 2048^2 maps make both cascades 2x denser; the 3-4x ratio remains. It does not unify detail,
  only shifts both to a finer level; near gets less benefit visually because it is already
  near mask-pixel resolution. UI reports about 17-20% slower in the busiest views; memory
  ~25 MB for 3 D16 layers at 2048 (vs ~6 MB at 1024) plus 4x shadow fill and clear. Not a
  solution by itself, but can be part of a "High" player setting if the user chooses it.

#### F2. Selective higher resolution for the middle cascade (per-layer resolution)

This is the direct "add detail on medium" option without adding a pass or increasing draw
count.

- Goal: near 1x (or slightly lower), middle 2x (maybe 2.5x), far actor 0.5-1x. For the
  normal layout, middle 2x lowers the seam ratio from ~3.5-4x to ~1.7-2x; combined with a
  tight crop (A) and bias normalization (B), the seam is close.
- **Approaches:**
  1. **Single larger array with quadrants (recommended research prototype).** Allocate the
     host shadow map as `2048x2048x3` (8.4 MB/layer, 25 MB total) but render near/far layers
     into a 1024x1024 quadrant (`viewport/scissor` scaled) while middle uses the full 2048.
     The mask shader samples near/far with UV scaled by 0.5 into the quadrant and middle with
     full UV; per-cascade filter config uses each layer's effective texel width. This preserves
     the guest's 3-layer array and all cascade matrices; only the host target scaling, clear
     region, viewport, and mask sampling/filter need per-layer awareness. The clear could be
     restricted to used quadrants for near/far to avoid paying full 4x clear, or accept a
     one-time/full clear if cheap; measure. Memory +19 MB vs Default; GPU shadow fill rises
     only for middle (~+1/3 of shadow raster work at 4x, plus clear), not the full 4x of the
     High option. CPU draw submission unchanged, so this is likely much cheaper than adding a
     cascade/pass and lets 30 fps stay realistic in CPU-bound views. It is a substantial deko
     + mask shader change and affects the `shadow_map_pixels` global/filter key (must become
     per-cascade texel/work key), `shadow_trace` mapPx, `is_shadow_map`/resize, viewport/scissor
     in `draw.cpp`, and the built-in filter helper.
  2. **Separate host textures per cascade / atlas.** More flexible (near 1x, middle 2x, far
     actor 0.5x) but requires replacing the guest `sampler2DArrayShadow` with separate
     samplers or an atlas in a rewritten mask, and changing how deko binds the shadow array as
     a render target per layer. Larger renderer change; maybe later.
  3. **Metaprogramming the guest surface size?** The guest physically renders 1024x1024x3; deko
     can imitate per-layer resolution only in the host renderer/shader as above. You cannot
     get different resolution from the guest API alone.
- **Complications:** mask filter currently assumes one `render::shadow_map_pixels()` for all
  calls; with per-layer resolution the shader key includes layer/config and the filter's
  baked texel literal differs per layer (compile 2 variants or pass per-layer constants in
  shader). The mask's `texture(textureUnitPS1, ...)` uses a single array sampler; quadrant UV
  scaling is a shader rewrite (same place as filter/crossfade) and must keep the game's dither
  in UV (which is scale-dependent: scaling UV for a layer changes world dither radius; account
  for it in C). Viewport/scissor: `draw.cpp` scales guest 1024 clip space to host target; for
  a quadrant, set viewport to the quadrant for near/far layers and adjust mask matrices/UV so
  the crop covers the same world; shadow culling is independent of host resolution. Clear:
  guest clears whole target before drawing; clearing full 2048 array is ~4x current clear
  cost; a custom deko clear only the quadrants used by near/far could avoid that, at the cost
  of more renderer code. Watch image pool memory (25 MB) on Switch's tight budget; compare
  against 3x1024 6 MB.
- **Verdict F2:** likely the best quality/performance *if* the deko complexity is accepted
  and the fill cost fits the 30 fps budget; implement after A/B/D to see whether a smaller
  seam ratio plus crossfade already satisfies the player. It does not solve caster-bias/dither
  differences alone.

#### F3. Increase shadow detail using alpha-test/coverage preservation for foliage

Independent of map resolution: in the middle/far cascades, downsampled alpha-tested leaves
lose coverage. Techniques: bias the alpha test threshold slightly lower for shadow casters in
coarse cascades (conservative coverage; thicker/complete foliage shadows), or use a separate
alpha-test LOD or conservative rasterization. This reduces bushes vanishing/merging in
middle, but changes shadow shapes and thickness; needs careful A/B across all foliage. It
cannot fix rocks and is not a substitute for resolution/unification; worth a targeted
follow-up if bushes still pop after the structural fixes.

### 4.4 More cascades / reallocating the existing three layers

Remember: there are already **three layers and three matrices** in the engine. The third layer
is currently the far actor-only cascade `[far, 14000]`. That is the key resource for adding a
world pass without extending the engine.

#### G1. Reclaim cascade 2 as a third world+actor cascade (three world cascades, no far actor pass)

- Change `drawShadowCascade` so cascade 2 draws the world/extra/opaque/translucent/effect/last
  lists too (`sLayerShadowDrawExtraCascades` at `GD(0x101F89DC)` can be set to 1, or hook
  `02737D54` / set the flag around `drawShadowSurface`). Set splits to three world bands
  `[30, s1, s2, far]`, with cascade 2 covering `[s2, far]` rather than `[far, 14000]`.
  The depth/split array has exactly four values `[near, middle, far, depth]`: use
  `depth = far` and override `mpDistances`/fade parameters in `hook_027987BC` and
  `hook_027FB678`/mask uniforms to fade shadows out at the new `far` (instead of 14000).
  For three world bands `[30, s1]`, `[s1, s2]`, `[s2, far]`, the cascade world extents are
  proportional to `s1`, `s2`, and `far`; equal adjacent detail ratios `r` require
  `s2 = r * s1` and `far = r * s2 = r^2 * s1`, so `r = sqrt(far / s1)` and `s2 = sqrt(s1 * far)`.
  Keeping the current near end (`s1 = middle`, e.g. 420 at `far = 1395`) gives
  `s2 = sqrt(420 * 1395) ≈ 765` and `r = sqrt(1395 / 420) ≈ 1.82`: the near band/detail is
  unchanged, the middle band becomes much finer (extent 765 instead of 1395), and the far
  world band keeps the old middle texel size; seam ratios drop from ~3.4x to ~1.8x. If a
  larger `s1` is chosen, near detail drops and the two seam ratios fall further toward 1
  (at the cost of moving the first split outward). Near/middle/far detail is unified across
  the whole world range to a factor ~1.8, and the split lines sweep with a much smaller jump
  (combine with D crossfade).
- **Cost:** cascade 2 currently draws only the model list; making it world+actors adds world
  casters to one more pass. Total shadow draw count rises (roughly by the world-share of one
  cascade, on top of current 3 passes; measure exact per-scene, likely ~20-40% more shadow
  draws), GPU shadow fill + one layer unchanged map size; culling job already has 3 contexts
  so no extra guest cascade/view extension is needed. CPU draw submission is a significant
  cost per the port's 30fps profiles, so this may cost more than a shader-side fix and needs
  `perf_test.py` measurement.
- **Trade-off:** distant actor shadows beyond the old `far` disappear (cascade 2 no longer
  models-only over `[far, 14000]`). How visible this is depends on the game; world shadows
  currently end at `far` too (world casters aren't drawn in cascade 2), so only far *actor*
  shadows over distant scenery/water are lost. If the player values far actor shadows, this is
  a regression; a fourth layer/pass keeps them.
- **Implementation complexity:** moderate. Existing hooks `027987BC`/`027FB678`/`02736C10`
  already intercept splits/fades and can override values for all 3 cascades; need force
  cascade 2 lists on (`sLayerShadowDrawExtraCascades` or hook), set `mpDistances[3]`/far fade
  and mask uniforms consistently, ensure cull job uses same split array, and update
  shadow trace/diagnostics. No mask shader rewrite is needed (still 3 matrices/layers and
  the existing hard selection; crossfade D can still be added on top). This is the lowest-
  engineering "new pass" option because the guest engine already has 3 cascades.
- **Verdict G1:** strong candidate for Phase 2 if perf allows; solves density ratio across
  all surfaces with no renderer shader/target complexity, at the cost of extra world draw
  submission and loss of far actor shadows. Test with `shadowtrace` and perf runs.

#### G2. Full four cascades (three world + separate far actor) — resurrect simplified old code

Use the existing game's engine but extend to 4 cascades, as the removed Continuous+ code did:
4 guest shadow views/splits/layers, mask shader selecting four matrices, cascade 3 models-only
far actors `[worldFar, 14000]`. The prior implementation and logs are in
[shadow-multipass-rewrite.md](shadow-multipass-rewrite.md) and the deleted source in git
history (`05fae7d^`), including the four-branch mask rewrite and 4-layer hooks
`02736390`, `027984FC`, `0278FF3C`, `02737D54`.

- **Quality:** can split `[30, far]` into three world bands with ratio ~2 and keep far actors.
  With a dense split and tight projection, the near/middle seam becomes ~1.5-2x, which combined
  with crossfade/bias normalization is visually smooth. Best "complete" solution.
- **Cost:** one extra shadow pass/layer; extra shadow draws (cascade 3 models only is similar
  to current cascade 2; extra world pass is the cost); 4-layer 1024 map ~8 MB (small); mask
  shader four-branch rewrite + DKSH compile/cache invalidation; guest hooks/retranslate; more
  state (extra view/projection/cull context per TV/GamePad) and history of far-fade/cull bugs
  noted in multipass doc. CPU draw submission is the likely bottleneck at 30 fps, so measure.
- **Risk:** the prior four-cascade mode was removed by the owner along with shadow options;
  reintroducing it as a fixed default is a bigger regression surface and requires
  re-translating `build/gen` with the hooks (console offline currently; can prep locally).
  Keep the old code as reference, simplify to one layout only (no per-mode branches, no
  user option), and re-test all prior issues (far fade, cull exact camera, 4-layer map key,
  mask filter integration, GamePad context).
- **Verdict G2:** the cleanest final architecture if performance holds; high effort/risk;
  only after G1/F2/crossfade measurements show remaining pop is unacceptable.

#### G3. Merge near+middle into one world cascade (old Continuous idea, fixed)

If eliminating the near/middle seam entirely is worth a large map/fill cost, use one world
cascade `[30, far]` plus far actor cascade. That was the removed Continuous mode with 3.5x
maps; its texel density is uniform across the whole world band, so there is **no near/middle
seam at all** and no near/middle detail mismatch. It needs ~3584^2x3 D16 (~77 MB) at Original
shadow maps, or 4.5x for the extended band (~127 MB), and substantially more shadow fill;
previous docs recorded cost and the user removed the mode. It does not match the current
"Default-only" minimal design and is not recommended unless quality dominates performance
completely. Mentioned because it is the only way to make the seam mathematically absent
without multiple passes.

### 4.5 More aggressive or secondary ideas (evaluated and mostly rejected)

| Idea | Why it might help | Why it is not preferred / risks |
|---|---|---|
| Fixed cascade regions (e.g. 1250 / 5000 / 20000 like BlueWake) with whole-texel snapping | Removes per-frame crop resize and jitter; static layout | Still fixed 1024 map per band gives ~4x density ratio between near/middle; fixed regions lose HD's camera-adaptive reach; still needs crossfade/unification; keep only as fallback stability measure |
| Global fixed wider PCF box / higher filter strength | Recognizable smoothing of binary flips | Blurs near and middle equally in host texels/world mismatch; does not recover resolution; old tests showed global boxes made close shadows too soft and still left grazing/edge waves; adaptive tap loops wrecked frame rate; do not repeat |
| Lower whole map resolution or 0.25x far map to free budget | Frees memory/fill | Makes detail difference worse unless near also reduced; not a unification |
| Shadow-map LOD / mip chain / prefiltered visibility | Could soften far/grazing, handle extreme footprints | Not a near/middle density fix; average depth is not coverage; `sampler2DArrayShadow`/compare sampler has no mip/aniso path in deko today; large renderer change; future B item from far-edge doc |
| Temporal reprojection / history accumulation of shadow map | Could raise effective resolution over frames | Moving casters/link movement/camera cuts cause ghosting; game already uses 30/60 fps interpolation; not worth complexity |
| Dither removal or normal-offset removal | Simplifies mask | Dither is the game's penumbra; normal offset is game look; earlier dither experiments changed look without fixing boil; measure `mNoiseWidth` first and instead normalize dither amplitude per cascade |
| BlueWake finite-far receiver reconstruction / slope bias | Real original-code improvements | Separate receiver-side accuracy issues; useful later for rough rocks/self-shadow; does not equalize map texel density; don't conflate with seam pop |
| Alpha-only shadow PS / caster instancing | Performance, not quality | Could pay for F2/G1/G2 by reducing draw overhead, but orthogonal; no effect on detail mismatch |
| Split hold (fixed global layout) | Stops crop resizing | Historical test: widens fixed map over larger slice, visibly worse shadows, removed; do not re-add a *wide* hold. A tight-side/deterministic crop hold (A2) is different and safe |
| Mode 0 fit projection for far cascades with host-side origin quantization | Uses retail fit orientation, avoids mode 2 square waste and maybe better density | FitProjection is complex and its projection axes/orientation differ; quantizing its origin and proving cull/mask consistency is more work than mode1 + quantization; keep as research only |

---

## 5. Recommended phased plan (documentation/experiments; no code yet)

### Phase 0 — Measure before changing the picture (offline prep, console later)

1. On console (when online) capture `shadowtrace` `S`/`B`/`M` rows in a scene with the rock/bush
   pop; compute for each cascade:
   - projected world extent from `mCroppedProjection` x/y/z scales (`cp[0]`, `cp[5]`,
     `cp[10]`) and host map pixels;
   - world/texel and angular texel size at receiver depth; near/middle ratio;
   - `crop side` changes over time (`B` `diamNow`/`used`/`game`), number of resize events;
   - expected caster depth bias from depth span (`2/scaleZ`) and current 3/80 registers.
   `shadow_trace.cpp` currently logs `B` rows with `cp`, `mapPx`, crop/diameter; a small derived
   log line (`texel_world_x/y`, `texel_angle` at split) can be added later as debug-only.
2. A/B `WWHD_INTERP_SHADOW_SPLIT=0` at 60 fps and `WWHD_SHADOW_STABLE=0` to separate the
   cull-interpolation mismatch and far-cascade projection effects from the core near/middle
   detail switch. Check for the exact-camera warning log.
3. Confirm whether `Shadow maps` 0.5x/1x/2x changes the *perception* (ratio should stay
   constant; if pop becomes proportionally better/worse, note the absolute resolution role).
4. Use player observation (no agent screenshots) at a fixed rock/bush/ground test view to mark
   the near/middle seam, especially a large rock spanning the split, and note whether the
   pop is softness (resolution/dither/filter), position/size (bias), disappearance of leaves
   (thin-caster coverage), or only when moving at 60 fps (cull mismatch).

### Phase 1 — Low-risk, same-pass fixes

1. **A + B (projection/crop + bias normalization)**: start with A1/A2 (choose mode1 with host
   origin quantization if feasible; otherwise mode2 tight footprint + deadband hold), then
   normalize caster polygon offset per cascade. Zero extra draw passes; small debug/test work.
   Expected: middle detail +15-40% linear, seam bias/shape jump mostly removed.
2. **C (dither/softness normalization)**: measure actual `mNoiseWidth`/`uf[19].x` first; scale
   dither per cascade so world penumbra doesn't grow 3-4x; optionally add depth-aware filter
   floor only if near softness mismatch remains after A/B/C. Evaluate near sharpness carefully.
3. **D (mask crossfade)**: add a narrow depth crossfade at the internal near/middle threshold
   (and optionally far boundary) to remove the hard line and temporal pop. Integrate the
   existing footprint filter with the extra samples and bump `kTransVersion`. This is the key
   "pop-in" correction if full resolution unification is not yet done.
4. Keep the `mBlend`/fade behavior outer-only; do not confuse outer fade with internal
   crossfade.

### Phase 2 — Real medium detail gain / new world pass

Choose based on Phase 1 visual result and console perf:

- **If GPU fill headroom exists but CPU draw cost is tight:** F2 selective middle 2x in a 2048
  array quadrant (plus A/B/C/D). Adds middle resolution (ratio ~1.7-2x) with no extra draw
  counts; more renderer work (per-layer target/UV/filter/clear/keys).
- **If CPU draw headroom exists and far actor shadows are expendable:** G1 reclaim cascade 2 as
  the third world+actor cascade (equal-ratio splits `[30,s1,s2,far]`, `sLayerShadowDrawExtraCascades`
  or equivalent). Reuses existing 3-layer engine and masks; no new map layer; extra world
  draw submission; far actors beyond `far` lost.
- **If neither is enough / far actors must stay:** G2 full 4-cascade (3 world + far actor),
  simplified from the removed Continuous implementation, with only one fixed layout and A/B/C/D
  applied. Measure 30 fps and `[dk] clocks` with `perf_test.py compare-to` before restoring.

### Phase 3 — Verification and safeguards

- Check both TV and GamePad contexts (split/crop/bias per context; no state leak).
- Check 60 fps and 30 fps modes; interpolated splits/fades have to be matched by cull job
  (fix the Phase 0-8 mismatch conservatively if present: e.g., cull with the union of previous
  and current split bands or share the drawn pass's interpolated splits with the worker, or
  disable split blend if it cannot be made safe).
- Maintain corner/coverage margins: tight crops need margin for receiver normal offset/dither;
  a missing caster at the screen edge is worse than a slightly larger crop.
- Test scene list: close rocks with hard sloped silhouettes, large rocks spanning the split,
  bushes/foliage with alpha-test cutouts, grass/tree leaves (moving wind), NPCs/actors near the
  seam, water/rock walls at grazing camera angles, camera pitch/yaw rotation in place, moving
  Link forward/back across the seam, fast run/walk, 60 fps blended passes.
- Check no acne/peter-panning after bias normalization, no ghost double edges after crossfade,
  no dark/light seam band, no edge clipping at 1.06 margin, no new shader translation failures
  (offline DKSH/UAM compile + console first-use compile), no DSK cache/`kTransVersion` mismatch.
- Performance: `[dk] clocks` stock CPU 1020/GPU 384; compare render thread CPU and GPU shadow
  pass/clear times via `perf_test.py` once console online; keep 30 fps at 1280x720. Any new test
  switch goes in Dev/[dev] off by default (player defaults unchanged).
- Document exact chosen implementation in `shadow-system.md` and update old research pages; do
  not resurrect removed user-facing options — these are internal Default-quality fixes.

## 6. Open measurements that decide between options

These cannot be answered offline from source alone and should be logged when console returns:

1. Actual `mNoiseWidth` / mask `uf_remappedPS[19].x` value in gameplay (determines whether dither
   is a 0.1-texel noise or a multi-screen-pixel penumbra and how much C matters).
2. Actual `mCroppedProjection` x/y/z scales for cascade 0 and cascade 1 at the same frame in a
   Default scene (the exact density ratio; trace logs so far were Continuous/Continuous+).
3. World-space displacement produced by the 3/80 caster bias per cascade (measure edge offset
   on a known static caster or compute from `scaleZ` + physical polygon offset units; confirm
   with `WWHD_SHADOW_STABLE`/A-B renders or numeric frame comparison).
4. How much of the reported motion pop is at 60 fps only (`WWHD_INTERP_SHADOW_SPLIT=0` A/B).
5. Cost of one extra shadow pass (world draw submission vs GPU fill) and of selective 2x
   middle map on the target handheld 384 MHz profile; use `perf_test.py` and clocks line.
6. Whether the actual `mUse16Unorm`/D16 depth precision or `mDepthBias`/environment fields add
   a visible second-order edge shift; likely small, but measure before ignoring.
7. How much the game's non-Default special/demo camera ranges switch; any solution must not
   break `calculateShadowRanges` special branches or the 8-way/fade paths.

## 7. Files and addresses used in this analysis

Decompilation (read-only, never edited):

- `decomp/wwhd_src/hd/hd_layer_shadow.cpp` — `constructLayerShadow`, `calculateShadowRanges`,
  `drawShadowPass`, `drawShadowCascade`, bias setup, matrix/distribution/fade copies, `sLayerShadowTuning` signature.
- `decomp/wwhd_src/include/hd/hd_layer_shadow.h` — structs/offsets: `hdShadowTuning_c`,
  `hdShadowSurface_l` (`+0x254` count, `+0x264` distances, `+0x2C0` views), `hdShadowView_l`
  (`+0x7C` mode, `+0x2C4` shadow matrix), environment (`+0x74` matrices, `+0x174`
  distances, `+0x1D4` fades), `hdShadowCamera_l` (`+0x258` eye, `+0x264` target, `+0x280`
  height, `+0x7CC` height offset).
- `decomp/wwhd_src/agl/ShadowProjection.cpp` — `configureProjection` modes 0/1/2, square crop,
  `quantizeDown`.
- `decomp/wwhd_src/agl/ShadowProjectionFit.cpp` — retail mode-0 fit projection.
- `decomp/wwhd_src/agl/ShadowBoundsCollection.cpp` — `collectProjectedBounds`, dimensions 1024,
  `mSecondProjection` composition.
- `decomp/wwhd_src/agl/ShadowPlaneUpdate.cpp`, `ShadowPlanes.cpp`, `ShadowGeometry.cpp` —
  frustum slice corners/workspace, `mDiameter`, planes.
- `decomp/wwhd_src/agl/ShadowView.cpp` — frustum corner construction.
- `decomp/wwhd_src/agl/ShadowUniformUpdate.cpp` — mask uniform layout: matrices, distances,
  far fade, noise, colors.
- `decomp/wwhd_src/agl/ShadowPrePass.cpp`, `ShadowPrePassConstruction.cpp`,
  `ShadowRenderPass.cpp`, `ShadowFrameConstruction.cpp`, `ShadowMipPass.cpp`,
  `ShadowFrameSetup.cpp`, `ShadowMap.cpp`, `ShadowViewport.cpp` — mask parameters/defaults,
  blur/mip chain, depth texture D16/D24, clear, sampler.
- `decomp/wwhd_src/agl/ShadowGeometry.cpp` / `gx2/GeometryProjection.cpp` — workspace diameter math.
- `decomp/wwhd_src/agl/ShadowCameraOverride.cpp` — orientation used by light camera.
- `build/mask_gl/239a8daca05e5fd9_ps.glsl` — actual mask shader: gather rays, normal offset,
  threshold selection, dither, two compare calls, far fade.

Port source:

- `runtime/src/interp_fx.cpp` — `stabilize_far_cascades` (`02736C10`), split/fade interpolation
  (`027987BC`, `027FB678`), `hook_027C8270` host map-texel snap, `g_in_shadow_pass`,
  weak stubs `02737D54`/`027C9AFC`/`027F1088`/removed cascade hooks.
- `runtime/src/interp.cpp:1085-1133` — exact camera copy / shadow cascade cull worker.
- `runtime/src/fog_pin.cpp:64-75,137-145` — shadow pass fog handling.
- `runtime/src/gfx/area_sample.h` — built-in footprint filter, `shadow_filter_config`,
  `wwhdShadowWide`; `runtime/tools/area_sample_test.cpp`.
- `runtime/src/gfx/deko/shaders_dk.cpp:105,1358-1460,1533-1539` — mask key includes map
  width (`size == 2112`), filter log, `kTransVersion = 13` (12 before the crossfade), variant invalidation.
- `runtime/src/gfx/deko/surfaces.cpp:767-810,943,1007-1039,2065-2070` — map scale/`is_shadow_map`,
  resizing, clear log/pass marks.
- `runtime/src/gfx/deko/draw.cpp:337-368,2639-2660,2990,3117-3145,3336-3338` — depth-only
  shadow draws, batch memo comments, polygon offset to deko depth bias, pass profiles.
- `runtime/src/gfx/renderer.{h,cpp}` — `shadow_map_pixels` / `set_shadow_map_pixels`.
- `runtime/src/shadow_trace.{h,cpp}` — `S/V/B/M` trace rows.
- `runtime/src/platform/debug_switch.cpp:450-474,607-608` — `shadowscale`, `shadowtrace`.
- `runtime/src/gfx/deko/formats.cpp`, `descriptors.cpp` — Z16/D16 and compare sampler mapping.
- `docs/shadow-system.md`, `docs/shadow-sampling-breakdown.md`, `docs/shadow-middle-pass-plan.md`,
  `docs/shadow-far-edge-waves.md`, `docs/shadow-distance-plan.md`,
  `docs/shadow-multipass-rewrite.md` — prior measurements, removed modes and four-cascade notes.
- Evidence artifacts: `build/shadowtrace-session.log` (Continuous+ 3015-step trace, projection
  matrices/crop values), `build/deployed-filter.log` (Default filter line),
  `build/split-fix.log`, `build/fix-far-latest.log`.
