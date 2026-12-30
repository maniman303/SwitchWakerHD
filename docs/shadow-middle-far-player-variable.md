# Middle/far shadow staircase: player-position analysis (combined report)

Status: **combined code-only analysis (2026-12-30; console not available).** This file contains **Part I** (the main analysis) and **Part II** (the independent Muse Ember 1.1 analysis) in one place. No source code, tests, `decomp/` or submodules were changed.

Scope: the sun shadow's middle and far cascades in the current Default system; the staircasing on shadow edges slides along the edge when the player moves/walks/runs, while a stationary staircase would be acceptable. Source basis: `runtime/src`, `runtime/src/gfx`, and the read-only reference decompilation in `decomp/wwhd_src`. The current approved design/sequence is in [shadow-staircase-motion-fix-plan.md](shadow-staircase-motion-fix-plan.md); the two parts here record the supporting analyses (and any earlier hypotheses they contain are superseded where the plan differs).

---

# Part I — Main analysis

Status: **analysis report, code-only (console not available; no runtime measurements taken here)**.
Date: 2026-12-30. Scope: the sun shadow's **middle and far** cascades in the current Default system
(stability on + consistent shadow detail on + P1 on; see [shadow-system.md](shadow-system.md)),
focused on the player's observation that the *staircasing on shadow edges slides along the edge*
when the player moves/walks/runs, while a staircase that stays put would be acceptable.

This report was written from the source in `runtime/src`, `runtime/src/gfx`, and the read-only
reference decompilation in `decomp/wwhd_src`. It does not edit `decomp/` or any submodule.

---

## 0. Executive summary

There is not one variable but a short chain of player-coupled state. The one the task asks for —
**the variable that changes with player movement and determines where the staircase sits along a
world-space shadow edge** — is the **shadow-map window's texel origin / shift counter**, i.e. the
pair

```
k = (k_x, k_y)   and   k_z      (per cascade ShadowContext)
```

which counts how many whole shadow-map texels the cascade's mode-2 crop window has slid relative
to the world-fixed light-grid origin (`shadow_crop_snap_center`,
`shadow_crop_snap_depth_translation` in `runtime/src/gfx/shadow_crop.h`). Every frame the player
moves, the crop centre (computed from the camera frustum slice, `mWorkspace.mCorners`, in
`hook_027C8270`, `runtime/src/interp_fx.cpp`) moves, and its snap makes `k` change by whole-texel
steps. The D16 map and the receiver lookup share the same matrix, so the 1-texel D16 grid itself
is world-stable **while `side` and `depth_span` are held** — but the counter is still the moving
variable that every **window-relative derived grid** and every **consumer of the crop matrix**
depends on. In the current Default build that produces a concrete, middle/far-only bug:

1. **The half-resolution min-depth LOD map is phase-locked to the moving window, not to the
   world.** `shadow_lod_fsh.glsl` builds each LOD texel from `gl_FragCoord.xy * 2` (window texel
   indices 2j, 2j+1), and the mask samples it at window UV. When `k` changes by one full-res
   texel, the 2×2 world-texel grouping of the LOD map slides by **one full-res texel (half an LOD
   texel) in world space** — parity `k & 1` flips. Every middle/far shadow edge that uses the LOD
   path (`smax > 4`) therefore has its blocky min-depth staircase shift along the edge every time
   the player moves the crop window by one texel. This is the only middle/far map-derived grid in
   the current build whose world phase depends on `k`; it is also exactly the same parity bug that
   made the removed P3 moment map wobble (`docs/shadow-p3-issues-research.md` §Issue 1.1).
   The LOD map is middle/far only, matching the reported symptom's cascade scope.

2. **`side`, `depth_span` and the grid anchor are themselves driven by the player through the
   cascade split distances.** `need = slice.stable = 1.06 * diameter(frustum slice corners)`
   (`read_crop_slice` / `shadow_crop_stable_side`), and the slice's near/far distances are the
   game's split distances, which depend on the camera: `middle = clamp(2.5*|eye-target| -
   4*heightAdjustment, 300, 1000)`, `far = middle + clamp(2.5*(middle-30), 500, 2500)`, with
   `heightAdj = clamp(-2*(mHeight+mHeightOffset-70), -100, 900)`
   (`calculateShadowRanges`, `decomp/wwhd_src/hd/hd_layer_shadow.cpp:452-572`). When a split
   changes enough to cross a ladder step, the held side/depth changes (changing the shadow-map
   texel size and depth step for the whole cascade) and `shadow_crop_update_anchor` moves the grid
   origin to the slice's current near-plane centre, re-phasing the grid relative to the world.
   Even without a ladder change, the split thresholds move the middle/far seam through the world,
   swapping receivers between two different texel grids/filters.

3. **On the receiver side, the shadow value at a fixed world point is still a function of the
   camera** even while the map is world-fixed: the 640×360 mask grid moves over the world; the
   filter kernel is chosen by screen-space footprint `dFdx/dFdy` (`smax`/`smin` in
   `area_sample.h`) with box5 ↔ eigen-axis wide kernel ↔ half-res LOD switch and receiver-plane
   bias (`wwhdReceiverBias`) derived from screen derivatives; and the lookup point itself includes
   the game's `20*(1-|N·L|)^9` normal offset from a view-space depth-neighbourhood normal
   (`rewrite_shadow_receiver`). These change the contour continuously with camera position/angle.

Freezing only the map-side window counter fixes the LOD parity slide (Quick Win, §5.1) and makes
the D16 map grid genuinely world-stable; freezing side/depth/anchor (Quick Win 2, §5.2) removes
the split-driven scale/phase jumps; making the receiver/filter world-fixed (§5.3) removes the
remaining view-dependent crawling of the filtered contour; and a world-aligned cached prefiltered
visibility field (§5.4, uses Switch RAM) is the robust way to turn the remaining staircase into a
fixed world-space shape. §4 gives the exact counter formulas.

---

## 1. The pipeline, and exactly which step determines the staircase's location

The visible shadow is produced in two places, and a "staircase along an edge" can be quantized in
either or both:

### 1.1 Map side (middle/far): mode-2 cropped orthographic projection

Per cascade context (`ShadowContext`, stride `0x5B4`, one per cascade per surface):

1. **Cascade split distances** from the game camera
   (`hd_layer_shadow.cpp::calculateShadowRanges`, addresses in `shadow-system.md` §6):
   ```
   height = mHeight + mHeightOffset - 70
   heightAdjustment = clamp(-2*height, -100, 900)
   middle = clamp(2.5*|eye-target| - 4*heightAdjustment, 300, 1000)
   far    = middle + clamp(2.5*(middle - 30), 500, 2500)
   near   = 30, depth = 14000
   ```
   `|eye-target|` is the camera boom length (camera eye to target) and `mHeight` is camera height.
   Both are camera/player state. `drawShadowPass` writes these to `mSurface.mpDistances`
   (`+0x264`) and `mShadowEnvironmentParameters_l::mDistances/fade` (`+0x174/+0x1D4`).
2. **Frustum slice corners** (`mWorkspace.mCorners`, `ctx+0xAC`, 8 × float3) are the 8 world-space
   corners of the camera frustum between two consecutive splits. They are populated from the
   camera view/projection and the split distances (`aglShadowPopulateWorkspace`, external
   `027D85E8`, called from `updateShadowView`). They translate and rotate with the camera and
   shrink/grow when the splits move.
3. **Base light view/projection** (`mTransform` `ctx+0x134`, `mProjection` `ctx+0x164`):
   middle/far use `aglShadowGetProjectionWithAxis` → `CameraOverride::applyWithUp`
   (`decomp/wwhd_src/agl/ShadowCameraOverride.cpp:123-145`) with the fixed light axis
   (`sShadowProjectionAxis`). The view matrix is world-fixed (look-at from a fixed default
   position along the sun direction; the sun direction is a world vector), and `mProjection` is the
   fixed scale `(1,1,-1)` override projection. So the map's world→light coordinates are
   world-fixed *provided the sun direction itself is fixed* (§2.6).
4. **`configureProjection`** (`decomp/wwhd_src/agl/ShadowProjection.cpp:8-119`, hooked at
   `027C8270` in `runtime/src/interp_fx.cpp:3630-3890`):
   - projects the 8 slice corners through `mTransform` and `mProjection` into clip space
     (`shadow_crop_slice_bounds` in `shadow_crop.h:75-121`), giving full-slice
     `center_x/y`, `min/max_z`, `diameter`;
   - **side**: for middle/near-shape slices the port holds `side` on an 8-step/octave ladder from
     `need = 1.06 * diameter` (`shadow_crop_stable_side`, `shadow_crop_apply`,
     `shadow_crop.h:161-167, 327-376`); growth uses 1.25 headroom, shrink needs need < 59.4% for
     45 consecutive logic steps. Far uses the same hold under the stability switch
     (`interp_fx.cpp:3820-3850`).
   - **depth span**: held separately from `need_depth = max(slice.depth, slice.diameter)` (= the
     diameter for a frustum box, since any axis extent ≤ the 3D diameter) with 1.5 headroom and a
     90-step window (`shadow_crop_apply_depth`).
   - **world-fixed host-texel grid anchor/snap**: on first use
     `anchor_x/y = b.near_center_x/y` (the slice's near-plane centre in projected light coords);
     on a side change `shadow_crop_update_anchor` moves the anchor to the old grid point nearest
     the *current* near-plane centre (`shadow_crop.h:184-203`); then
     `shadow_crop_snap_center` snaps the crop centre to
     `anchor + round((center - anchor)/spacing)*spacing`, spacing = `side / basePixels`
     (`shadow_crop.h:207-220`);
   - **depth translation snap**: `shadow_crop_patch_projection` snaps the z-row translation to
     whole D16 steps, `kShadowDepthStep = 2/65535` clip-z (`shadow_crop.h:226-265`);
   - the patched `mCroppedProjection` (`ctx+0x284`) becomes
     `mSecondProjection = mCroppedProjection * mTransform` then
     `* clipTextureTransform` in `collectProjectedBounds`
     (`decomp/wwhd_src/agl/ShadowBoundsCollection.cpp:88-90`), stored in
     `hdShadowView_l::mShadowMatrix` (`+0x2C4`, same memory as `mSecondProjection`). That 4×4 is
     what rasterises the casters **and** what `ShadowPrePass::updateUniforms` multiplies into the
     mask's `uf_remappedPS[6..17]` (`ShadowUniformUpdate.cpp:47-49`).
5. **Casters** are drawn with that projection into the D16 layer (middle/far at `basePixels`,
   e.g. 1024 at Original, in the lower-left sub-rect of the 2048 allocation; viewport/scissor
   scaled by `render::shadow_layer_scale`, `runtime/src/gfx/deko/draw.cpp:2726`).
6. **Mask lookup** (`PS 2112 / 44D3BF00`, rewritten by `area_sample.h`): reconstructs the receiver
   in view space from scene depth + view rays, projects it through `combined[i] = shadowMatrix *
   convertedView` (`ShadowUniformUpdate.cpp:48-49`), so the receiver's UV/depth use the same
   matrix as the rasteriser. This consistency is what makes a whole-texel window shift invisible
   on the D16 grid: both the casters and the receiver move by the same integer texel.

### 1.2 Derived map-side grid: half-resolution min-depth LOD (middle/far only)

`switchShadowLod` (default on) builds a 2-layer Z16 image at `basePixels/2` each frame before the
mask draw (`runtime/src/gfx/deko/backend.cpp:1395-1575`,
`runtime/src/gfx/deko/shaders/shadow_lod_fsh.glsl`):

```glsl
ivec2 base = ivec2(gl_FragCoord.xy) * 2;
gl_FragDepth = min(min(d00,d10), min(d01,d11));   // texels base..base+1 of the window
```

The mask uses it for middle/far when the screen-space footprint `smax > 4` full-res texels
(`area_sample.h` `wwhdShadowKernel` LOD branch, `backend.cpp:1516-1575`, binding in
`draw.cpp:672-676`, trigger `draw.cpp:2867-2868`). Its UV is the window's effective UV:
`lp = p.xy / wwhdCoarseUvRatio`, `texels = 512`. **Its grid is indexed relative to the current
crop window origin, so its block grouping is a function of the window-shift counter `k` (parity
`k & 1`).**

### 1.3 Mask side (receiver + filter)

At 640×360 (`P1` raises the two small downsample levels to 640×360/320×180):

- receiver world/view position reconstructed from scene depth (`rewrite_shadow_receiver` under
  stability: 8 `texelFetch` 3×3, bilinear centre depth at mask UV, rebuilt normal from +u/+v
  one-texel samples);
- game's normal-offset lookup shift `PV0ix = 20*(1-|N·L|)^9` along the reconstructed normal;
- cascade selection by view depth against the three split thresholds (hard branch; near/middle
  10% crossfade; far crossfade off);
- shadow lookup `wwhdShadowWide` → `wwhdShadowKernel` (`area_sample.h:964-1403`):
  `dx/dy = dFdx/dFdy(baseUv) * texels` (screen-space footprint, per 2×2 quad), SVD gives
  `smax/smin` and the major eigenvector `axis`; branch:
  - `p.z > 0.5` (middle/far) → `wwhdShadowKernelCoarse`; else near kernel;
  - near/middle (`box5`): fixed 5-tap cross at `smax <= 4`, smooth-blended over 4..5 to the
    eigen-axis wide kernel;
  - far: fixed 4-tap `wwhdShadowBox` for `smax <= boxLimit-0.5` (~2.17 at 1024), blended over
    ~2.17..3.17 to the eigen-axis wide kernel;
  - middle/far `smax > 4`: switch to the half-res LOD kernel (different texel grid);
  - wide kernel: `taps` centers along the *rotating* footprint eigen-axis, spacing
    `clamp((2+strength*(s-2)-2)/(taps-1),0,1)`, width depends on `smax/smin`;
  - receiver-plane bias `wwhdReceiverBias(dx,dy,dwdx,dwdy,radius)` subtracts from `p.w`
    (radius follows branch and footprint; clamped `<= 0.005` of depth);
- mask chain: game's 3-tap screen Gaussian + half/quarter blur/downsample chain (P1), then lit
  materials sample the mask.

---

## 2. The player-movement variable(s), precisely

### 2.1 Primary: the map-window shift counter `(k_x, k_y, k_z)`

For each middle/far context let the frozen world grid be anchored in projected light coordinates
at `(anchor_x, anchor_y)` with spacing `s = side / basePixels` (x and y identical for mode 2) and
the frozen depth step `h = 2/65535` clip-z anchored at `tz0`. Define the raw (unsnapped) values
read from the full-slice bounds in `hook_027C8270`:

```
cx_raw  = slice.bounds.center_x        (projected light coord, moves with camera/player)
cy_raw  = slice.bounds.center_y
tz_raw  = -(slice.bounds.max_z + slice.bounds.min_z) / span   (before snap)
```

Then the code effectively computes

```
k_x = round((cx_raw - anchor_x) / (side/basePixels))
k_y = round((cy_raw - anchor_y) / (side/basePixels))
k_z = round((tz_raw - tz0) / (2/65535))

center_x_used = anchor_x + k_x * (side/basePixels)          (shadow_crop_snap_center)
center_y_used = anchor_y + k_y * (side/basePixels)
tz_used       = tz0 + k_z * (2/65535)                        (shadow_crop_snap_depth_translation)
```

`k_x, k_y, k_z` are integers. They are not stored explicitly today: `shadow_crop_snap_center`
recomputes `round(...)` from the current centre and the stored anchor, and the raw depth
translation is snapped directly. But they *are* the exact whole-texel / whole-LSB shifts of the
map window relative to the world-fixed grid, and they are what changes with player movement.
The window's viewport/receiver UV shifts by `(k_x, k_y, k_z)`, while the map content and receiver
both shift by the same amount, so:

- On the **full-resolution D16 grid**, `uv(world)` and `depth(world)` are invariant under `k`
  as long as `side`, `depth_span`, `anchor` and the light basis do not change. This is why the
  trace checks in the earlier docs found the x/y/depth values "stable" once snapped: the
  *fractional phase* cancels.
- On every **window-relative derived grid**, the phase does *not* cancel. The min-depth LOD map's
  2×2 blocks are window texels `(2j, 2j+1)`, i.e. world texels with index relative to the frozen
  grid `(k_x + 2j, k_x + 2j + 1)`. When `k_x` changes by 1:
  - the block boundaries in world move by exactly **one full-res texel** (= half an LOD texel);
  - which pairs of full-res texels are min-combined changes everywhere (parity `k_x & 1` flips,
    the same alternating set/subset problem described in `docs/shadow-p3-issues-research.md` §1);
  - the mask's LOD sampling coordinate `(g - k)/2` also moves by half an LOD texel, so the
    bilinear weights of the compare sampler change with the same parity.
  The result at a fixed world point toggles between two different min-depth staircases every time
  the crop window slides by one texel — and the window slides whenever the player walks far
  enough to move `cx_raw` past half a texel (middle texel ≈ 1–2 world units at normal Outset
  camera ranges), i.e. many times per second while walking or running.
- The discarded P3 moment map had the identical defect (`docs/shadow-p3-issues-research.md` §1.1:
  "the parity of the crop origin decides which D16 texels are sampled... when the parity flips the
  moment map's sampled texel set changes abruptly instead of shifting smoothly"). P3 was removed,
  but the **LOD min-depth map that replaced it as the default still has the same window-parity
  dependence** in its 2×2 block grouping. That is an unaddressed bug in the current Default
  system.
- `k_z` has the same property for any derived depth grouping (the D16 map itself and the compare
  are invariant under a whole-LSB translation because both caster depth and receiver depth use the
  same `tz`; the LOD min-depth map is also rebuilt with the same D16 values, so a `k_z` step alone
  does not change the relative min/compare if the D16 grid is aligned — but if a future cached map
  is quantized to D16 steps, `k_z` is the counter to use).

### 2.2 Why the grid anchor itself moves with the player

In `shadow_crop_update_anchor` (`shadow_crop.h:184-203`):

```cpp
if (!anchor_valid) { anchor_x = b.near_center_x; anchor_y = b.near_center_y; }
else if (anchor_side != side) {
    float old_sx = anchor_side / snap_w;
    anchor_x += round((b.near_center_x - anchor_x) / old_sx) * old_sx;
    ...
}
```

`anchor_side != side` happens on a ladder growth/shrink. `b.near_center_x` moves with the camera;
so on every side change the grid anchor is translated by an integer number of *old* texels
towards the player's current near-plane centre. The new grid spacing is a *different* (non-integer
ratio, 2^(1/8) ladder) spacing, so the new grid's world phase is not preserved: the origin is
snapped to an old-grid point, then a new lattice grows from it. This is a deliberate anti-drift
choice for coverage, but it means **each side change re-phases every shadow edge staircase in that
cascade**, and the amount depends on where the player happens to be.

### 2.3 The split distances make `side`, `depth_span` and selection player-dependent

The slice corners, hence `need = 1.06*diameter` and `depth_need`, are derived from the split
distances, which are functions of `|eye-target|` (camera boom) and `heightAdjustment` (camera
height): `middle = clamp(2.5*|eye-target| - 4*heightAdj, 300, 1000)`, `far` derived from
`middle`. While the camera is on flat ground and the boom is constant, `need` is constant and the
held side/depth are stable. But:

- camera boom changes (terrain/walls, auto-camera, cutscene/event camera, manual zoom) scale the
  frustum slice and `diameter`; a change past the ladder step changes `side` (and the matching
  texel size) for the cascade, changing the spacing of the texel staircase along every edge;
- camera height (`mHeight`) changes when walking on slopes/stairs and directly changes
  `heightAdjustment` → `middle` → slice shape → `need`;
- `side` growth uses 1.25 headroom and shrink needs a 45-step low window; a breathing camera
  parameter can grow the side once and later shrink it, so the texel scale changes in discrete
  events during a walk;
- the split thresholds themselves are the mask's cascade selection thresholds. As the camera
  moves, the middle/far seam sweeps across the world: receivers along a wall change from middle
  (≈2 unit texels, box5 kernel) to far (≈5 unit texels, 4-tap box / LOD) and back. Along an edge
  that crosses the seam, the visible staircase therefore changes size/shape/location as the seam
  passes. (The near/middle crossfade band also sweeps; far crossfade is disabled.)
- existing traces in the docs (`shadow-middle-pass-stability-ideas.md` §10.3/§10.4) confirm the
  x/y/depth of all cascades were stable **during those specific walks at constant band**; they do
  not cover a walk where boom/height crosses a ladder step or where the seam moves across the
  view. The `[shadow-crop]` logs in `interp_fx.cpp:3890-3896` exist precisely to show these
  events; a walk that logs them is re-phasing the grid.

### 2.4 Mask-side: the screen-space sampling lattice and footprint kernel

Even if the map grid and all derived grids were frozen, the shadow **value** at a fixed world
point is still not a pure function of world position in the current build:

1. **Moving screen lattice.** The mask is evaluated at one receiver per 640×360 pixel. The world
   positions of those pixels depend on the camera view matrix and depth; as the player walks, the
   lattice slides over the world, so a world-space staircase is re-sampled at moving phases. The
   big map-texel staircase itself is world-fixed, but the screen-space aliasing of the edge (and
   the mask blur/downsample chain, which averages screen neighbours in a screen-fixed pattern)
   changes with the camera. This is the "screen-space mask grid" mechanism already identified in
   `docs/shadow-system-rewrite.md` §1.1 and `docs/shadow-flat-surface-shimmer-ideas.md` §2.3.
2. **View-dependent kernel.** `smax/smin/axis` come from `dFdx/dFdy(baseUv)` (2×2 screen
   derivatives) and drive:
   - which branch is used (fixed box5 vs wide eigen-axis kernel vs blend bands; far fixed box vs
     wide; LOD switch at `smax > 4`);
   - the wide kernel's tap count spacing, width and rotation (`axis` is the footprint eigenvector);
   - `wwhdReceiverBias`'s depth offset via `dx,dy,dwdx,dwdy`, which moves the compare depth `p.w`
     (i.e. moves the shadow contour relative to the texel grid).
   Every one of these makes the filtered value at a fixed world point change as the camera angle,
   distance or pitch changes. At grazing/low-camera views (the player already noted camera pitch
   is the dominant variable) middle/far pixels cross the box5/box/wide/LOD thresholds and the
   rotating wide kernel and LOD map take over.
3. **Receiver normal/offset.** The receiver normal is rebuilt from view-space depth differences
   over screen-neighbour texels (`rewrite_shadow_receiver`); its finite-difference error/quantum
   changes with camera angle/distance, and the game's `20*(1-|N·L|)^9` shift moves the lookup
   point by up to 20 world units (~4–10 middle/far texels at Original). `normaloff` ablation looked
   neutral in the earlier tests, so treat this as a secondary contributor, not the main driver,
   but it is another camera-dependent term in the lookup point.

### 2.5 What is *not* moving (verified in code)

- The fractional world→texture phase of the D16 `mShadowMatrix`: `center` is snapped to the
  anchor lattice and the same matrix is used for rasterisation and receiver (`interp_fx.cpp:
  3758-3796`, `ShadowBoundsCollection.cpp:88-90`, `ShadowUniformUpdate.cpp:47-49`); and the depth
  translation is snapped to `2/65535` (`shadow_crop.h:226-232`).
- The light view matrix for middle/far: `applyWithUp` builds a look-at from the fixed default
  origin along the fixed sun axis (`ShadowCameraOverride.cpp:123-145`); the room-light branch
  normalizes a fixed room-light direction. (Outdoor sun direction is derived each draw as
  `normalize(mSunPos2 - camera->mPosition)`; see §2.6 for the one caveat.)
- The host map width (`shadow_map_pixels/base/near`) changes only on a player settings change,
  not with movement.
- The receiver dither: `mNoiseWidth` measured 0 on console; the two compare UVs coincide and the
  rewrite reuses the first result (`area_sample.h` crossfade/duplicate path).

### 2.6 One caveat to verify: sun direction computed from a camera-anchored sun position

In `d_kankyo_3.cpp` `EnvLight::setLightPosHD` (02557834), the sun position is deliberately
camera-relative:

```
mSunPos2 = camera->mEye + (x, -y, z)      (r = 80000, x/y/z from time of day; day/night)
mSunPos2 = camera->mEye - (x, y, z)      (night / alternate)
```

and `SetBaseLight` (02557CF4) copies `mSunPos2` into `mBaseLightInfluence.mPos`. That struct
overlays the shadow light fields (`hdShadowLight_l`: `mDirection` at `+0x14` =
`mBaseLightInfluence.mPos`; `mPosition` at `+0xB20` = `mSunPos2`). `getShadowDirection`
(`hd_layer_shadow.cpp:350-375`, `02557614` is the room-light predicate) does:

- room-light branch (`useShadowLightDirection` true): uses `mBaseLightInfluence.mPos` (room light
  position, fixed direction) with `y > 0`;
- outdoor branch (false): `normalize(mSunPos2 - camera->mPosition)` where `camera->mPosition` is
  the same camera eye at `+0xDC` that `setLightPosHD` used (the kankyo Camera view has `mEye` at
  `+0xDC`). If both reads are from the same pass's camera object, the eye cancels and the
  direction is the constant sun vector `(x, -y, z)`.
- **Caveat:** the port's 60 fps interpolation writes a *blended* camera into the camera object at
  draw time (`camera_draw`), while `mSunPos2` is recomputed by the kankyo process's draw
  (`interp_kankyo.cpp`); if the kankyo draw and the shadow-layer draw ever read different camera
  state (pass order, exact pre-run camera copy for shadows/culling, or a held pass where the
  kankyo state is put back), the direction becomes `normalize(sunVector + (eye_kankyo -
  eye_shadow))`. The magnitude is small (`|Δeye|/80000` rad; ~0.006° for 10 units) but it rotates
  the entire middle/far light matrix and every map grid by that amount when the player moves, so
  it is worth one trace line (log `normalize(mSunPos2 - camera->mPosition)` per pass while
  walking) before ruling it out. If it does vary, freezing it is trivial: cache the pure direction
  at time-of-day update (`sunDir = normalize(sunVector)`) instead of re-deriving from two moving
  positions; or use a frozen reference eye `eye0` and subtract the eye delta counter
  (`mPosition_read = cameraPos - (eye_now - eye0)`).

---

## 3. What else is affected by these variables

### 3.1 Consumers of the crop window/derived matrices (`mCroppedProjection` → `mSecondProjection` / `mShadowMatrix`)

| Consumer | Where | Effect of the window shift/side/anchor change |
|---|---|---|
| Caster rasterisation (all middle/far shadow draws) | `drawShadowCascade` / `configureShadowBuffer` with `view->mProjectionMatrix`/`mViewMatrix`; viewport/scissor via `shadow_layer_scale` (`draw.cpp:2726`) | Whole-texel window shift cancels with the lookup on D16; side/depth changes change every caster's texel footprint/quantisation; anchor change re-phases the grid |
| Cascade cull job / cull planes | `configureCascadeSetupRange` → `updateShadowView` (`027C93A8`; hook in `interp_fx.cpp`), planes from `mCroppedAffine/mCroppedProjection` (`ShadowPlanes.cpp`, `ShadowPlaneUpdate.cpp:74-78`) | Crop side/window determines the planes/slice accepted casters; held larger side can include more casters (perf); window shift moves the accepted world box |
| Mask receiver projection, all cascades | `ShadowPrePass::updateUniforms` (`ShadowUniformUpdate.cpp:29-64`) writes `combined[3] = matrices[i] * convertedView` to `uf_remappedPS[6..17]`; `ShadowPrePass::primary` (`ShadowShaderSetup.cpp`) | Same matrix as map for primary lookup; near/middle crossfade alternate projection uses `uf[10..13]` (middle matrix) so its window/phase follows middle's; far fade uses distances only |
| Mask filter footprint and bias | `area_sample.h` derives `dx/dy = dFdx/dFdy(baseUv)*texels`, so `smax/smin/axis`, branch/LOD switch, and `wwhdReceiverBias` radius all derive from the matrix scale + camera; the matrix translation cancels in derivatives | Side/depth changes change footprint scale and bias radius; window shifts change base UV but not derivatives (except float noise) |
| Shadow LOD min-depth map | `shadow_lod_frame` (`backend.cpp:1516-1575`), `shadow_lod_fsh.glsl`, sampled by `wwhdShadowKernelCoarseLod` (`area_sample.h:1362-1378`) | **Its 2×2 block parity is the window counter `k & 1`** (bug §2.1); side/depth changes change its world texel size; it has no world anchor of its own |
| Caster bias scaling | `update_shadow_bias_scales` (`interp_fx.cpp:3900-4000`) reads `cp[0],cp[5],cp[10]` (scale only, not translation) from each context | Side/depth changes change `near.texel/middle.texel` and world span → bias scales; window translation does not affect it |
| Shadow map allocation/clear/scale | `surfaces.cpp:794-840`, `draw.cpp` clear path | Player scale changes recreate/resize image; movement itself no-op |
| Materials/environment shadow parameters | `hdShadowEnvironmentParameters_l::mMatrices/mDistances/mFadeParameters` (`hd_layer_shadow.cpp:655-718`); `environment->mMatrices[i]` copies `mShadowMatrix` | Used by lit materials for shadow lookup/softness; all suffer the same window/side changes |
| Trace/debug | `shadow_trace.cpp` `B`/`C`/`M` rows print projection/crop/matrix; `cropO/cropS` (`ctx+0x5A4..0x5B0`) | Good place to expose `k_x,k_y,k_z` and `k & 1` |

### 3.2 Consumers of the split distances (other than crop need)

- `mSurface.mpDistances` (`+0x264`) read by `updateShadowSurface` (`027987BC`; hook blends on 60
  fps passes) and written into `mShadowEnvironmentParameters_l::mDistances`. Used by:
  - mask cascade selection thresholds `uf_remappedPS[1..3].x` (hard branch + near/middle
    crossfade band `min` threshold ±10%);
  - cascade fade ranges (`environment->mFadeParameters`, `uploadShadowEnvironment` `027FB678`);
  - cascade cull slice ranges (`configureCascadeSetupRange` uses nearSplit/farSplit for each
    unit);
  - `calculateShadowRanges` `range.mNearRange/mFarRange/mScale` and the dynamic farStart/farEnd.
- `updateShadowBiasScales` uses slice metrics (not splits directly).
- `shadow_crop_*` uses splits indirectly through slice corners/diameter/depth.
- `WWHD_INTERP_SHADOW_SPLIT`/`hook_027987BC`/`hook_027FB678`: 60 fps blended passes interpolate
  split/fade values between logic steps (restoring game values after the pass for the cull job).

---

## 4. How to "freeze" the variable and calculate the counter

The design principle: **separate the world-fixed lattice from the moving window.** The lattice
(origin, spacing, depth step, anchor) must be frozen and cached per context; the moving window is
tracked only as integer counters. Everything that indexes a derived grid or a cache uses the
counters so it stays world-aligned. Freezing must cover (a) the window counter/LOD parity, (b)
side/depth/anchor, (c) the receiver-side filter/bias/normal, and (d) optionally the splits.

### 4.1 Counter variable definition (store in the per-context state)

Extend `render::ShadowCropState` (already per `ShadowContext` in `g_crop_state`, cheap RAM) or
add a parallel `ShadowGridState` per context:

```cpp
struct ShadowGridState {
    bool valid = false;
    // frozen world lattice (in the base light-projection's clip-x/y coordinate space)
    float origin_x = 0, origin_y = 0;   // never moved after set for the epoch
    float tz_origin = 0;                // frozen depth translation on the D16 lattice
    uint32_t epoch = 0;                 // reset only on stage/FOV/resolution/camera-mode change
    // integer counts of whole texels / D16 steps the window has slid from the frozen origin
    int64_t kx = 0, ky = 0, kz = 0;
    // cached copies of the snapped values actually written to the projection
    float center_x = 0, center_y = 0, tz = 0;
};
```

Per frame, from the raw slice bounds (no anchor move!):

```
spacing = side / basePixels                     (same lattice for x/y in mode 2)
kx = llround((slice.bounds.center_x - origin_x) / spacing)
ky = llround((slice.bounds.center_y - origin_y) / spacing)
center_x = origin_x + kx * spacing              // snapped world-lattice point
center_y = origin_y + ky * spacing

kz = llround((tz_raw - tz_origin) / (2.0/65535.0))
tz = tz_origin + kz * (2.0/65535.0)
```

- `kx, ky, kz` **are** the "counter variables": the exact integer displacement of the map window
  from the frozen world origin. They are cheap to cache and can be logged/used by any derived map.
- `origin_x/y` must be initialized once (first valid frame of the epoch) to the current snapped
  centre (or to a world-fixed point such as 0 in light view) and **never** be updated by
  `shadow_crop_update_anchor`; delete the anchor drift. If a side/depth change is unavoidable,
  keep the old origin for the new lattice: choose the new origin as a world point whose old-grid
  index is an integer multiple of the new spacing where possible, and record the shift as a
  counter delta so the *world* phase of the new lattice is derived from the old anchor rather
  than from the moving near-plane centre.
- For a derived half-res grid (LOD), the world-fixed block index is
  `block_x = window_block_x + floor((kx + parity)/2)` etc.; simplest is to make `kx`/`ky` always
  even on the middle/far lattices (snap centre to a 2-texel grid, or apply the parity correction
  in the fill shader + mask UV, §4.2). Then `kx & 1 == 0` always and the LOD image's 2×2 blocks
  are permanently world-aligned.
- If the window is ever kept physically fixed (a world-anchored cache, §4.4), address it as
  `world_texel = window_texel + k`; the counter is the conversion between the cache's window
  coordinates and its frozen world coordinates.

### 4.2 Quick Win 1 — fix the LOD map's window-parity slide

Two equivalent ways; the first is the smallest change and needs no shader change:

1. **Snap the middle/far crop centre to a 2-texel grid.** In `hook_027C8270`, pass `2*basePixels`
   (or snap the computed spacing `side/basePixels` to `2*spacing` and keep the lattice origin on
   an even texel) into `shadow_crop_snap_center` (or add a `snap_step = 2` variant of
   `shadow_crop_snap_center`). Then `kx, ky` are always even; the LOD fill's `2*gl_FragCoord`
   blocks always group the same world texel pairs. Add 2 texels of coverage margin (the 1.06
   margin already has plenty; check `cover` in the trace). Near cascade has no LOD map; keep
   1-texel snap there.
2. **Or pass the parity to the LOD fill and shift the LOD sample UV.** In `shadow_lod_frame`
   (`backend.cpp:1516-1575`) add a small UBO/parameter with `parity = k & 1` (per layer); in
   `shadow_lod_fsh.glsl` fetch `base = ivec2(gl_FragCoord.xy) * 2 + parity` (with clamp/edge
   handling at the 1-texel border); and in the mask's LOD branch subtract
   `parity * (0.5 / lodSize)` from the LOD UV (or rotate the effective UV mapping) so a world
   point still maps to the centre of its world-fixed block. Needs a shader variant parameter and
   `kTransVersion` bump if you pass the parity through the mask; the fill-only fix plus a
   half-LOD-texel mask offset can be done with a small kernel rewrite parameter.
   (Equivalent formulation: build the LOD image at `size = basePixels/2 + 1` and make its origin
   world-fixed, with the fill sampling from the window offset `k` — this is effectively §4.4's
   world-anchored cache for the LOD level.)

Also note: the LOD path is entered only when `smax > 4`, and `smax` itself is a screen-space
footprint (camera-dependent). If the freeze in §4.3 is applied, the LOD switch is removed or fixed
per cascade; the parity fix remains required whenever a half-res/hierarchical derived map is used.

### 4.3 Quick Win 2 — freeze the lattice side/depth/anchor per camera epoch

In `hook_027C8270` / `shadow_crop.h`:

- Define an **epoch** that resets the frozen lattice: stage load, internal resolution change,
  player Shadow maps setting change, FOV/camera-mode change (demo/event/special camera), or a
  large camera-mode transition — not per-step camera boom/height.
- On the first middle/far call of an epoch, choose `side` and `depth_span` from the **maximum
  slice need** for that camera mode (or the current need with generous headroom, e.g. compute
  the worst-case diameter for the default split range `[300,1000]`/max far; using the fixed
  known ranges and FOV) and store them; never call the ladder growth/shrink on per-step split
  changes. The window may still slide (whole texels via `kx/ky/kz`) to cover the current slice;
  coverage is checked by `cover` in the trace; if the window would clip the slice, grow the
  *epoch* side (rare) rather than per-step.
- With Switch's RAM: keep a larger fixed side (e.g. the Original allocation is already 2048² for
  the near layer; middle/far could use a fixed 2048 coverage map or a fixed larger side on the
  same 1024 texture) so the frozen side still has fine texels; the cost is shadow-map fill
  bandwidth (shadow draws ~66% of draws), so measure with `perf_test.py` at stock clocks. The
  cheap version (freeze current ladder value per epoch, no resolution increase) costs zero GPU.
- Remove the anchor movement from `shadow_crop_update_anchor`; keep `origin_x/y` fixed for the
  whole epoch and compute `kx,ky` as in §4.1. If side/depth must change at an epoch change,
  reset origin from a world-fixed point (e.g. 0 in light view) and store an epoch counter so the
  transition is explicit and logged, not hidden in near-plane-centre rounding.
- This removes the split-driven scale/phase jumps from `side`, `depth_span` and anchor; the
  split thresholds still move the cascade seam (see §4.5 for that).

### 4.4 Freeze the receiver field (mask rewrite) — make the shadow value a function of world pos

The goal from the user's own invariant: *for a fixed world receiver position, the filtered
shadow value must be identical regardless of camera position/angle (apart from ordinary screen
resampling).* Concretely in `area_sample.h` / `shaders_dk.cpp` (mask variant, bump
`kTransVersion`, host tests):

1. **Fixed per-cascade kernel.** Use only world-texel-space fixed taps for middle/far:
   - e.g. middle: `wwhdShadowBox5` (fixed 5-tap cross at ±1 texel) for all pixels; far:
     `wwhdShadowBox` / fixed 3×3 texel box (or a fixed 5-tap cross on the LOD map if a hierarchy
     is kept).
   - Remove the `smax`-driven branch to the wide eigen-axis kernel, the box↔wide blends, the
     rotating eigenvector, and the `smax > 4` LOD switch (or at minimum choose the tier from a
     **world-space** constant per cascade/window, never from screen derivatives). If a wide kernel
     is needed for extrema, use a fixed world-texel pattern whose offsets never depend on camera
     (e.g. a fixed 3×3 or 5×5 grid of ±1 texel steps, bounded tap budget).
   - With fixed offsets and a world-fixed map, `value(P)` is a fixed function of world position
     `P` (including its fractional texel phase, which is fixed by the world-locked D16 grid).
2. **World-stable receiver-plane bias.** Replace `wwhdReceiverBias(dx,dy,dwdx,dwdy,...)` (screen
   derivatives) with either (a) a fixed per-cascade/per-attempt constant bias plus the existing
   2-LSB D16 floor, or (b) a bias derived from world-space receiver geometry (receiver plane
   normal from world/texel differences, shadow-depth gradient from matrix rows times world
   derivatives) that does not depend on the screen grid. If a footprint-dependent radius is kept,
     quantise it to a few levels with hysteresis/fixed per cascade so the compare depth doesn't
     breathe every frame.
3. **Stabilise the receiver lookup point.** The normal offset uses the view-space depth
   neighbourhood normal. Either keep the game's normal offset but quantise/snap the resulting
   lookup position to the world-fixed shadow texel grid (or use a world-stable plane-fit normal
   with world-space differences), or clamp the offset when its variation would cross a texel.
   Remember the ablation (`normaloff`) says removing it globally is not safe; the goal is to stop
   the *jitter*, not necessarily the average offset.
4. **Accept the fixed staircase; remove the moving one.** Once the map, LOD parity, bias, normal
   and kernel selection are world-fixed, the remaining staircase is the map's own texel
   staircase and stays attached to the world edge. The 640×360 mask grid still resamples it (that
   is ordinary screen aliasing, mostly hidden by P1 + the game blur); it no longer *changes shape
   along the edge* as the camera moves. If that residual is still visible, a world-aligned cached
   prefiltered visibility field (§4.5) is the clean way to smooth it without view-dependent
   kernels.

### 4.5 Optional / with Switch RAM: world-aligned prefiltered visibility cache

If a wider filter is needed at grazing angles without view-dependent kernels:

- Build a world-aligned hierarchy from the D16 middle/far layers **on the frozen world grid**:
  e.g. min (and optionally max) depth over 2×2, 4×4, … blocks with the block origin tied to
  `origin_x/y` (not the window), or a fixed-radius blurred visibility/coverage map. Store it in a
  renderer-owned image (like `g_lodImage`, §`backend.cpp:1395+`), sized to `basePixels/2` etc.
  Allocate per-layer views/caches once; Switch's extra RAM comfortably holds 1–4 MiB per layer
  plus the cached grid state.
- Because the shadow map window slides by whole texels relative to the frozen origin, index the
  cache with the counter: `world_block = window_block + floor((k + offset)/2)` (or keep the cache
  in a fixed world-anchored window and apply `k` when reading/writing). With the cached grid
  origin aligned to the frozen origin, the filtered field at a world point is fixed even as `k`
  changes; only the window's visible subset slides.
- Sample it with a **fixed** hardware LOD/mip (or fixed compare taps), not with screen-footprint
  `textureGrad` LODs. This avoids the P3/VSM failure modes (no decimating point-sampled map, no
  parity flip, no footprint-dependent variance/visibility).

### 4.6 Cascade split handling

- Keep `middle`/`far` determined by the game, but **do not let them resize the map lattice**:
  with §4.3 the lattice is frozen per epoch; the window and split selection move.
- To stop the seam sweeping a stationary shadow edge, the options in increasing cost are:
  1. a small deadband/hysteresis on the split values (the far/near ranges still cover receivers;
     the seam moves less often);
  2. a fixed split layout per camera mode (stage/event cameras may override; find a layout that
     still covers the visible range without widening enough to coarsen the maps — the earlier
     "hold split 30/1000/3425" attempt was rejected because the default layout is much wider
     than the live Outset layout; a per-stage/mode frozen layout would need to use tight values);
  3. a real seam blend (near/middle crossfade already exists; far crossfade was disabled because
     maps did not share content/crop/bias; after the world-fixed grid and far alignment it could
     be revisited, but it introduces two lookups near the band).
- Whatever split handling is chosen, the map lattice and window counters stay frozen as above.

### 4.7 If the sun-direction drift (§2.6) is confirmed

- Cache the pure sun direction when time-of-day changes:
  `sunDir = normalize(mSunPos2 - eye_at_update)` computed once per logic step (or directly
  `normalize(x, y, z)` from `setLightPosHD`), store it in a stable shadow field and have
  `getShadowDirection` return it; never subtract a *different* frame's camera position from
  `mSunPos2`. If using the eye-anchored form, keep the reference eye `eye0` and the counter
  `dEye = eye_now - eye0`; use `mSunPos2 - (camera->mPosition - dEye)` so the cancellation is
  exact across passes/cameras. This is a two-line fix once a trace confirms it varies.

---

## 5. Verification plan (no console available here)

Because the console is unavailable, the report is code-level; the following are the checks to run
when a console/build is available, in order, with Dev-gated A/B switches (per `AGENTS.md`: every
A/B option needs a Dev tab switch; no player-facing options; no screenshots — logs/traces/
counters/player confirmation only):

1. **Instrument the counter and LOD parity.** Extend `shadow_trace.cpp` `B`/`C` rows with
   `kx,ky,kz`, `kx&1`, `side`, `depth_span`, `anchor_x/y`, `origin_x/y`, `parity`, plus log once
   per change. Walk a route on Outset village/beach; expected today: `kx/ky` change every few
   steps, parity alternates, LOD path pixels (`smax>4`) are present in far.
2. **A/B 1 (LOD parity).** Apply only §4.2 (2-texel snap or fill+UV parity correction) behind a
   Dev switch; player walks/runs and checks whether the middle/far staircase still slides along
   edges. Also A/B `shadowlod 0` to confirm the LOD path is the moving part (note: without LOD,
   the wide eigen-axis kernel takes over and may show its own movement — compare both).
3. **A/B 2 (frozen lattice).** Apply §4.3 behind a Dev switch: log `[shadow-crop]` should show no
   side/depth events during normal walks (only epoch changes); `cover` should stay valid. Check
   the seam and contact look (frozen side may be coarser if you pick max need; compare fixed
   current-ladder vs max-need).
4. **A/B 3 (fixed world kernel).** Apply §4.4 behind the same stability switch / a new Dev switch:
   compare fixed box5/box (no footprint branch/LOD switch) vs current; player checks walking and
   camera pitch/turn on flat and grazing ground. Monitor perf at stock clocks (tap counts may
   drop or stay; LOD fill may become unnecessary if LOD is removed).
5. **Unit tests** (`runtime/tools/shadow_crop_test.cpp`, `area_sample_test.cpp`):
   - counter invariant: for a sequence of moving slice centres, `center_used = origin + k*spacing`
     with fixed `origin`, `spacing`, and `k` integer; window shift invariance of world→texel
     fractional phase;
   - 2-texel snap / LOD parity: world-fixed 2×2 block membership under `k -> k+1`;
   - anchor never changes during a simulated walk except epoch resets;
   - generated mask source assertions for the fixed-kernel variant (`kTransVersion` bump, offline
     DKSH/UAM compile, `0 failed` shaders);
   - `shadow_crop` and `area_sample` host tests pass before build/deploy.
6. **Perf and clocks:** any map-side change that widens the held side or adds a fill pass must be
   measured by `tools/switch/perf_test.py` at stock clocks (CPU 1020 / GPU 384 / mem 1331); check
   `[dk] clocks`; never call a difference inside the interval a gain/loss. Report verdict lines
   as printed.

---

## 6. Explicit answers to the task's questions

**What is the variable that changes with player movement and is responsible for where the
staircasing sits along shadow edges?**
The cascade's **cropped-projection window shift**, i.e. the whole map-texel displacement of the
mode-2 crop window relative to the frozen world grid—`k_x, k_y` and depth `k_z` in §2.1 (derived
from the camera frustum slice centre `mWorkspace.mCorners` in `hook_027C8270`). On the current
Default build its clearest staircase-location effect is the **min-depth LOD map's 2×2 block
parity `k & 1`** (middle/far only, `shadow_lod_fsh.glsl` + mask LOD branch), which slides the
LOD-filtered staircase by one full-res texel along the edge every time the window moves a texel.
Intermittently, `side`/`depth_span`/anchor also change with the player through the split-derived
slice diameter (`need`), and the split thresholds sweep the middle/far seam. Continuously, the
mask's screen-space footprint (`smax/smin` from `dFdx/dFdy`) drives the kernel branch/rotation,
LOD switch, receiver bias and screen lattice, making the filtered value at a fixed world point
camera-dependent.

**What else is affected by it?**
Everything downstream of `mCroppedProjection`/`mSecondProjection`/`mShadowMatrix`: caster
rasterisation, cascade culling planes/slices, mask receiver UV/depth for all cascades, near/middle
crossfade alternate projection, mask derivatives/footprint/bias radius, the LOD map, bias scale
metrics, material/environment shadow parameters and the trace. Split distances additionally drive
cascade selection, fade ranges and slice ranges. See the tables in §3.

**How to freeze it and calculate a counter?**
Freeze the lattice (origin, spacing, depth step, anchor) per context and epoch, and store the
window displacement only as integer counters
(`kx=round((cx-origin_x)/spacing)`, `ky=...`, `kz=round((tz-tz_origin)/(2/65535))`; snapped
center/tz = origin + counter*step). Keep `origin` permanently fixed; make the counter even
(2-texel snap) or pass `k&1` to the LOD fill and shift the LOD sample UV; keep `side`/`depth`
frozen per camera epoch using the max need (optionally larger fixed maps with Switch RAM);
replace the screen-footprint kernel/bias with fixed world-texel kernels/world-stable bias;
optionally build a world-aligned cached prefiltered visibility field indexed by the counter.
§4 has the formulas and code touch points; §5 the verification.

**Note on the earlier failed attempts:** the earlier work fixed the *fractional* phase of the
D16 grid (origin and depth translation snaps), which is correct and should stay; it does not fix
(a) the *derived* half-res grid's parity relative to the moving window counter (the LOD map), (b)
the anchor drift/ladder scale changes driven by split distances, or (c) the mask-side
screen-footprint filter/bias/normal dependence. Those are the remaining links between player
position and staircasing location.

---

## 7. File and address index

| Item | Location |
|---|---|
| `shadow_crop_slice_bounds`, `stable_side`, `update_anchor`, `snap_center`, `snap_depth_translation`, `patch_projection`, `apply*` | `runtime/src/gfx/shadow_crop.h` (esp. 75-121, 161-167, 184-220, 226-265, 342-395) |
| `hook_027C8270` (read slice, hold, anchor, snap, patch, far coverage, trace) | `runtime/src/interp_fx.cpp:3524-3896` |
| `read_crop_slice` / `patch_crop_projection` | `runtime/src/interp_fx.cpp:3588-3627` |
| `hook_027987BC` (split interp/fade; `note_shadow_surface_contexts`) | `runtime/src/interp_fx.cpp:4042+` |
| `update_shadow_bias_scales` | `runtime/src/interp_fx.cpp:3900-4000` |
| `ShadowCropState` / params / tests | `runtime/src/gfx/shadow_crop.h`, `runtime/tools/shadow_crop_test.cpp` |
| Mask rewrite / kernels / receiver / LOD branch | `runtime/src/gfx/area_sample.h:735-1403`, `runtime/src/gfx/deko/shaders_dk.cpp:1383-1545` |
| Min-depth LOD fill image/pass, binding, trigger | `runtime/src/gfx/deko/backend.cpp:1395-1575`, `runtime/src/gfx/deko/draw.cpp:672-676, 2867-2868`, `runtime/src/gfx/deko/shaders/shadow_lod_fsh.glsl`, `dk_shadow_lod.h` |
| Shadow map surface scaling/clear | `runtime/src/gfx/deko/surfaces.cpp:794-840`, `runtime/src/gfx/deko/draw.cpp:2726` |
| Shadow mask uniform block (`combined[3]`, near/middle crossfade matrices) | `decomp/wwhd_src/agl/ShadowUniformUpdate.cpp:29-64`, `runtime/src/gfx/deko/ShadowShaderSetup.cpp`, `renderer` |
| Game shadow projection (mode 2 crop, quantizeDown) | `decomp/wwhd_src/agl/ShadowProjection.cpp:8-119`, `ShadowBoundsCollection.cpp:24-91` |
| Game light view/camera override | `decomp/wwhd_src/agl/ShadowCameraOverride.cpp:20-145`, `ShadowPlaneUpdate.cpp:13-98` |
| Game cascade ranges/splits | `decomp/wwhd_src/hd/hd_layer_shadow.cpp:452-572` |
| Sun position / base light / shadow direction | `decomp/wwhd_src/d/d_kankyo_3.cpp:95-150, 572-630, 681-760`, `d_kankyo.h:14-156`, `hd_layer_shadow.cpp:350-375` |
| Camera blend / kankyo hold pass | `runtime/src/interp.cpp` (camera), `runtime/src/interp_kankyo.cpp` |
| Trace rows | `runtime/src/shadow_trace.cpp` |
| Existing shadow system/limits | `docs/shadow-system.md`, `docs/shadow-middle-far-stability-ideas.md`, `docs/shadow-flat-surface-shimmer-ideas.md`, `docs/shadow-p3-issues-research.md` |

---

## 8. Cross-check: Twilight Princess HD recomp project (`C:\Michu\twilight-princess-hd-recomp-windows`)

Checked 2026-12-30 for engine/updated-engine ideas. That project is a Windows/Vulkan
recompile of TP HD built on the same runtime lineage as this port's shared runtime (same
`runtime/src/gfx` structure, `area_sample.h`, depth-array surfaces, interpolation design). It does
not contain a game decompilation/source tree or a shadow-specific implementation: its game shadow
rendering is inside the recompiled TP RPX (not checked in), and its `runtime` has **no** shadow
stability work (no `shadow_crop`/`shadow_bias`/shadow mask rewrites; `area_sample.h` there only
has the blur-tap helper). Relevant observations that do transfer:

- **Model lights are stored in camera view space.** `runtime/src/light_blend.h` (TP) documents
  that the engine keeps a model light's position/direction as the camera sees them; interpolating
  between logic steps requires transforming each light from the previous picture's view to the
  current picture's view (`seen_from`, using double-precision world-space round-trip and
  subtracting camera translation) before blending. This is the same class of problem as the
  shadow sun/light direction and crop window in §2.6: a light/shadow quantity that is authored or
  derived relative to the camera changes with every camera move unless it is held in a reference
  world frame and converted with an explicit camera-delta (a "counter" for the camera/view
  change). It also supports treating the camera-relative sun position (`mSunPos2 = eye + sun`)
  as a real view-dependent input to check, not a purely theoretical concern.
- **Shadows step at logic rate in TP.** TP's development log (`docs/v1.0-development-log.md`,
  "Lantern flicker on the belt" / "Left for later") states that TP's shadows have the same
  once-per-logic-step jump ("Link's shadow has a step too, not looked into") and that shadows
  were not part of the effect-interpolation work. In the WW port the split/fade distances are
  interpolated on 60 fps passes but the shadow pass/cull still has an exact-camera path
  (`kFixShadowCam`, `WWHD_INTERP_CULL_ALL_CAMS`); worth keeping the shadow camera/projection state
  in mind as another step-rate player-coupled variable when measuring moving stairs.
- **Shadow-map resolution alone worsens crawling.** TP's Vulkan `surfaces.cpp` (same comment as
  the older WW runtime) records issue #67: shadow depth arrays scale with internal resolution by
  default, but the game's edges are softened by bilinear depth compare at per-pixel random
  offsets; at 2x the edges came out hard and the random offsets showed as crawling hatching, so
  `WWHD_SHADOW_FIX=1` keeps 1024. This matches the WW port's own experience (P1 group: raising
  middle/far texels per mask pixel without matching world-fixed filter support amplified the
  pattern) and argues for freezing the grid/derived-grid phase rather than raising map resolution.
- No TP-specific shadow grid/counter or prefiltered-visibility technique was found to borrow;
  the useful takeaways are the view-space light handling pattern and the corroboration that
  shadow resolution/filter phase, not just texel density, drives crawling edges.

---

# Part II — Independent analysis (Muse Ember 1.1)


Status: **code-only analysis (2026-12-30). No source code was changed for this report; the console
was not available.** Based on independent reading of `runtime/src/**`, `decomp/wwhd_src/**` and the
pre-existing shadow documents (`docs/shadow-system.md`, `docs/shadow-stabilization-plan.md`,
`docs/shadow-middle-pass-stability-ideas.md`, `docs/shadow-middle-far-handoff.md`,
`docs/shadow-middle-far-stability-ideas.md`).

## II.0 TL;DR

- **The variable is the cascade split pair `mpDistances[1..2]` = (middle, far)** on
  `hdShadowSurface_l` (array at surface `+0x264`), recomputed every shadow pass by
  `calculateShadowRanges` from the camera boom vector `eye - target` and the camera height field.
- It is the **only upstream input to middle/far placement that no current hold freezes**. Crop
  side, depth span, crop centre lattice, D16 depth translation and the constant caster-bias term
  are all held/snapped downstream (`runtime/src/gfx/shadow_crop.h`, `hook_027C8270`), but their
  *need* values and the mask's cascade thresholds are still driven live by the splits.
- It sets the staircase location by two routes:
  1. **Texel size/phase:** splits → frustum-slice corners → slice diameter → held crop side/depth
     ladder. When live diameter need grows past the held side, the side jumps a ladder step
     (×2^(1/8) ≈ +9.1%, up to the ×1.25 growth-headroom target), re-rasterising the whole map at a
     new texel size; every stair step on every edge rescales away from the anchor lattice point.
  2. **Seam sweep:** splits are copied to the environment distances and uploaded as the mask's
     cascade thresholds. As they drift, the view-depth at which a receiver switches
     near/middle/far sweeps across stationary geometry; crossing the seam changes texel size by
     the middle/far ratio (~3.3× in the traced Outset setup), so the staircase spacing along one
     physical edge changes while walking/running.
- **Freeze proposal (zero GPU):** freeze the splits at `hook_027987BC` (`updateShadowSurface`
  entry, `runtime/src/interp_fx.cpp:4055`) — the last point before slice corners, cull planes,
  environment distances and fades are built from them — at their *live-at-capture* values, with a
  hysteresis recapture band. **Counter variables:** (1) the live splits, saved and restored to the
  surface after the pass for the async cull job (the existing `g_split_put_back` mechanism);
  (2) `ΔS = S_live − S_frozen`, which drives recapture and the coverage check; (3) optionally a
  union band for culling, passed through the same fixed-slot camera-copy trick the cull hook
  already uses. The environment/mask deliberately keep the frozen values (restoring live ones
  there would reintroduce both the seam sweep and a map/threshold mismatch).
- **Do not cache pixels.** Casters (Link, foliage) are animated and redrawn every pass; a cached
  depth map would freeze their shadows. Cache the frozen *parameter tuple* instead (a few floats
  per context); the re-render each frame then rasterises with an identical projection and
  produces identical texels for static casters.

---

## II.1. Pipeline recap (only what the freeze touches)

1. `hdLayerShadow_c::drawShadowPass` (pass 0, `decomp/wwhd_src/hd/hd_layer_shadow.cpp:574,613`)
   calls `calculateShadowRanges` (`:452`), writes `mpDistances[0..3]` (`:634-645`), then
   `updateShadowSurface` (`:646`).
2. Per cascade, `agl::shadow::updateShadowView` (`decomp/wwhd_src/agl/ShadowPlaneUpdate.cpp:13`)
   receives `minimumDepth/maximumDepth` for that cascade's slice, builds the light transform
   (mode 2: fixed sun axis, `:21-22`) and populates the workspace corners from the slice
   (`:26` → `initializeGeometryFrustum`, `decomp/wwhd_src/agl/gx2/GeometryProjection.cpp:497`),
   and builds cull planes from the same min/max depths (`ShadowPlaneUpdate.cpp:52-66`).
3. `collectProjectedBounds` (`decomp/wwhd_src/agl/ShadowBoundsCollection.cpp:24`) clips the
   workspace to caster bounds and calls `configureProjection` (`:88`); for mode 2 the game sizes
   a square crop from `mWorkspace.mDiameter` (the slice's 3D diagonal) centred on the clipped
   bounds (`decomp/wwhd_src/agl/ShadowProjection.cpp:50-79`), with `quantizeDown` on the
   translation (`:107-109`). The port patches centre/side/depth afterwards
   (`hook_027C8270`, `runtime/src/interp_fx.cpp:3626`).
4. Environment distances are copied from the splits (`hd_layer_shadow.cpp:657-664`:
   `envDistances[i] = mpDistances[i+1]`), fade parameters are derived from the cascade distances
   and the range state (`:666-691`), and the mask prepass uploads matrices + the three split
   thresholds (`docs/shadow-system.md` §2, "Mask inputs/uniforms").

Effective host widths (default Original): near 2048, middle/far 1024 in a 2048×2048×3 image
(`runtime/src/gfx/deko/surfaces.cpp:794,811-838`).

## II.2. The variable: split distances from camera boom + height

### II.2.1 Exact equations (normal mode)

From `calculateShadowRanges` (`hd_layer_shadow.cpp:465-468,526-528,545-571`) and the tuning
struct (`decomp/wwhd_src/include/hd/hd_layer_shadow.h:153-157`; values
`1000,300,2,2500,500,200,30,900,-100,2.5,…`):

```text
eye    = camera.mEye    + camera.mEyeOffset        (@ +0x258 / +0x7B4, hd_layer_shadow.h:195-197)
target = camera.mTarget + camera.mTargetOffset     (@ +0x264 / +0x7C0)
boom   = |eye - target|                             (hd_layer_shadow.cpp:467,546)
height = camera.mHeight + camera.mHeightOffset - 70          (:468; fields +0x280/+0x7CC)
heightAdjustment = clamp(-2*height, -100, 900)               (:527-528)
middle = clamp(2.5*boom - 4*heightAdjustment, 300, 1000)     (:546,558)
far    = middle + clamp(2.5*(middle-30), 500, 2500)          (:567-569)
near   = 30,  depth = 14000                                  (:545,630,645)
```

Sensitivities (inside the clamps, i.e. most of normal play):

- `∂middle/∂boom = 2.5` — every world unit of boom-length change moves the middle split 2.5.
- `∂middle/∂height = +8` (via `-4 * ∂ha/∂height = -4 * -2`) — camera-height changes are the
  stronger input per unit.
- `∂far/∂middle = 3.5` — `far` amplifies middle drift 3.5× (`far = middle + 2.5*(middle-30)`).

Worked layout points: middle 300 → far 800; middle 420 → far 1395; middle 1000 → far 3425
(the last is the "typical" layout in `docs/shadow-system.md:103`, which also notes middle
"often drifting e.g. 420 -> far 975" in other camera states).

### II.2.2 Why player movement moves it

`target` is the camera-process target (Link-following) and `eye` is target + boom offset, so the
*absolute* player position cancels — but everything that changes boom length or camera height
during locomotion feeds straight in: camera pull-in/out (doorways, walls, water/swim poses),
boom lag/oscillation while running, height change on slopes/stairs, scripted/event cameras
(demo/event ranges are hard-coded instead, `hd_layer_shadow.cpp:477-484,530-541` — the freeze
must fail open there, §7.4). The trace already records every input: `V` rows log Link pos/speed
and `hd_eye/hd_target/hd_height/hd_heightoff`
(`runtime/src/shadow_trace.cpp:88-127`), `S` rows log the resulting `splits=[…]`
(`shadow_trace.cpp:271-306`).

### II.2.3 It is not frozen anywhere today

The only substitution of splits in the port is the 60 fps interpolation in `hook_027987BC`
(`interp_fx.cpp:4055-4088`, `split_blend` at `:3482-3518`): on blended passes it lerps between
the previous and current *live* step values and restores the exact values afterwards. Between
logic steps the drawn splits therefore still follow the live camera exactly; on record passes
they are untouched. No hold, ladder or deadband exists for `mpDistances` (grep: the only
per-surface split state is `SplitRec` `before/after` for blending, `interp_fx.cpp:3426-3428`).

## II.3. How splits place the stair steps on an edge

For a middle/far receiver at light-space position `x` (mode 2, fixed sun axes), its shadow-UV
texel index is

```text
idx = (x - anchor) / spacing + idx_anchor,   spacing = sideUsed / mapPixels
```

with `sideUsed` the held crop side and `anchor` the lattice origin
(`shadow_crop_snap_center`, `runtime/src/gfx/shadow_crop.h:207-220`). The stair steps on a world
edge sit where the rasterised caster depth crosses texel boundaries, so their world positions
are set by `spacing` (step spacing along the edge) and by the lattice phase `(x - anchor) mod
spacing`. Two split-driven effects move them:

### II.3.1 Route A — diameter need → ladder jumps (step spacing + phase rescale)

Slice corners are the frustum unprojected at the slice's near/far depths
(`GeometryProjection.cpp:503-510`), i.e. at the splits; `mDiameter` is their max corner-pair
distance (`:538-562`) and the port's stable side need is `1.06 * diameter(corners)`
(`shadow_crop.h:161-167`, `kShadowCropMargin` `interp_fx.cpp:3560`). The far plane of the middle
slice is at the *far* split, so diameter scales roughly with `far` (and with FOV). The held
side only grows when `need > held`, jumping straight to `ladder(need * 1.25)`
(`shadow_crop.h:342-368`, `headroom=1.25`, 8 steps/octave, shrink deadband 6 steps/45 steps;
depth span: headroom 1.5, 90 steps, need `max(slice.depth, diameter)`,
`interp_fx.cpp:3786-3793,3832-3852`).

Consequence of one growth jump: spacing scales by up to ~1.25× while the anchor point stays
fixed, so a point at signed light-space distance `d` from the anchor changes texel index by
`(d/spacing_old) * (1 - 1/1.25) ≈ 0.2 * idx`. At the far side of the middle slice
(`idx ≈ 512`, half the 1024 map) that is **~100 texels of phase shift** — the staircase pattern
visibly slides/rescales along every edge, exactly the reported symptom, triggered not by the
camera rotating (diameter is rotation-invariant) but by the *band* (boom/height → splits →
diameter) drifting while walking.

### II.3.2 Route B — threshold sweep (seam between cascades)

The mask selects the cascade per pixel by counting the three uploaded thresholds
(`docs/shadow-system.md` §2; env copy at `hd_layer_shadow.cpp:662-663`). Receiver view depth
`z` vs live thresholds decides middle vs far. In the traced Outset setup the middle texel is
~9.5 world units and far ~31.2 (~3.3× coarser, `docs/shadow-middle-far-handoff.md` §6.1). When
a threshold drifts by `ΔF` (3.5× `ΔM`), the seam's world position along every view ray moves by
the same Δ, and stationary edges crossing the seam change staircase spacing by that 3.3× ratio.
This route is independent of the crop holds: even with a perfectly frozen map, a live threshold
makes the *same world edge* sample different maps as the player walks.

The near/middle crossfade band is also centred on the live first split
(`kShadowCrossfadeBand = 0.10`, `runtime/src/gfx/area_sample.h:916,933-939`), so its blend zone
sweeps with `middle` too. (Middle/far crossfade is disabled in the shipped shader,
`area_sample.h:958-963`.)

## II.4. Everything else the splits drive

| Consumer | Where | Effect of live splits |
|---|---|---|
| Slice corners / workspace (`mCorners`, `mDiameter`) | `ShadowPlaneUpdate.cpp:26`, `GeometryProjection.cpp:497-569` | Diameter need (route A); bounds centre/extent/depth inputs to the snap/holds |
| Crop origin/span fields (`ctx+0x5A4..0x5B0`) | written `ShadowProjection.cpp:72-77`; port rewrites from current bounds `interp_fx.cpp:3616-3623` | Continuous values; no consumer found in the searched agl/runtime code except the trace `B` row (`shadow_trace.cpp:224-225`). Treat as diagnostic until a consumer is found |
| Depth-span centre input | `shadow_crop_patch_projection` `shadow_crop.h:249-254` (centre of current slice z bounds, then D16-snapped translation) | Snapped output is lattice-stable; input moves with splits |
| Caster cull bands (worker job) | setup `027C93A8` (`ShadowPlaneUpdate.cpp:13-26` min/max depths; planes `:65-66`); port notes splits are restored after the pass "because the culling cascade job reads them" (`interp_fx.cpp:3419,4082`); camera copy `runtime/src/interp.cpp:1085-1133` | Casters enter/leave each cascade's draw list as bands drift; a caster near a band edge pops in/out of the map |
| Environment distances → mask thresholds | `hd_layer_shadow.cpp:657-664`; mask fields per `docs/shadow-system.md` §2 | Route B seam sweep; near/middle crossfade centre |
| Environment fade parameters | `hd_layer_shadow.cpp:666-691` (`farStart/farEnd` from `range.mFarRange`, `range.mScale`, themselves from middle, `:567-572,669-672`) | Material near/far fades (view-depth based) breathe with boom/height |
| Caster bias slope term | from held spans/texels in `update_shadow_bias_scales` (`interp_fx.cpp:3932-3966,3981-3994`) | Indirect: follows side ladder jumps (route A), not splits directly. Constant term is already fixed-reference (`runtime/src/gfx/shadow_bias.h:43-50`) |
| 60 fps split/fade interpolation | `interp_fx.cpp:3477-3518,4055-4115` | Blended passes draw lerped live splits, record passes draw live splits — geometry differs between pass types within one step |

Not driven by splits (verified in source): light axis/direction for mode 2 (fixed sun axis,
`ShadowPlaneUpdate.cpp:21-24` vs mode 1 `GetProjectionWithView`); the anchor lattice origin
(captured once per context, `shadow_crop.h:184-203`); map widths
(`surfaces.cpp:827-831`); mask dither (`mNoiseWidth=0`,
`docs/shadow-system.md` §2).

## II.5. What is already frozen (so the freeze only needs the splits)

- **Side/depth ladder holds** — `shadow_crop_apply/_depth` (`shadow_crop.h:372-395`), applied
  middle `interp_fx.cpp:3775,3789`, far `:3840,3850`. They absorb drift but *must* grow when
  need exceeds held — and need is split-driven.
- **Centre snap to an anchor lattice** — `shadow_crop_snap_center` (`shadow_crop.h:214-215`):
  centre moves in whole-texel steps, so lattice phase is invariant while side is constant.
  Anchor re-bases on the old lattice at side changes (`shadow_crop.h:190-195`). Caveat: state
  is cleared when `g_crop_state.size() > 16` or stability toggles off
  (`interp_fx.cpp:3644-3647,3772`), which re-captures the anchor at the then-current near-plane
  centre with arbitrary fractional phase — a one-off phase jump, not continuous sliding.
- **D16 depth translation snap** — `shadow_crop_snap_depth_translation`
  (`shadow_crop.h:226-232`), applied in `shadow_crop_patch_projection:254` and near depth
  `interp_fx.cpp:3731`.
- **Constant caster bias** — fixed world reference (`shadow_bias.h:43-50`).

This is also why earlier attempts could not finish the job: they froze every *downstream*
quantity, but the need signal and the mask thresholds remained live. The one historical
split-freezing attempt failed for a different reason — it froze splits at a fixed *wide* layout
(30/1000/3425/14000 for all camera states), coarsening every texel
(`docs/shadow-middle-pass-stability-ideas.md` §5). The design below freezes at the *live*
values with hysteresis, so layout density is unchanged.

## II.6. Freeze design (Phase 1 — proposed, not implemented)

### II.6.1 Insertion point and precedence

Insert at `hook_027987BC` entry (`interp_fx.cpp:4055`), where `cur` splits are already read
(`:4064-4067`) and the exact point where the game is about to bake them into slice corners,
cull planes and (via `updateShadowSurface`) `mCascadeDistances`. Freezing later, inside
`hook_027C8270`, is too late: corners and planes are already built from live splits
(`ShadowPlaneUpdate.cpp:26,65-66`), and patching the projection there cannot un-bake them.

Precedence: **freeze > 60 fps blend**. When the freeze is active, blended passes draw the same
frozen splits as record passes (skip `split_blend` for splits; fades then derive from frozen
cascade distances in `hd_layer_shadow.cpp:666-691`, so `hook_027FB678` blending also becomes a
no-op pass-through). This also removes the record/blended geometry mismatch the interp code
already works around for culling (`interp.cpp:1088-1093`).

Gate: `render::shadow_uniform() && render::shadow_stability()` — the same gate as the middle
crop holds (`interp_fx.cpp:3643-3648`) — so both off-states restore exact game behaviour.

### II.6.2 State and counter variables (per surface, mirroring `SplitRec`)

```text
struct SplitFreeze {              // keyed by surface ptr, like g_split_dist (interp_fx.cpp:3428)
  float frozen[4];                // S_frozen = (30, M_f, F_f, 14000) drawn this pass
  float live[4];                  // C1: S_live, exact game values (counter 1)
  float deltaM, deltaF;           // C2: ΔS = S_live - S_frozen          (counter 2)
  uint64_t frozen_step;           // logic step of (re)capture
  int mode;                       // settings generation; mismatch => recapture
};
```

Per frame/pass:

```text
read S_live from surface+0x264 (n+1 floats, as interp_fx.cpp:4064-4067)
if no state / mode mismatch / fail-open event (6.4):  S_frozen := S_live; frozen_step := step
else:
  ΔM = M_live - M_f;  ΔF = F_live - F_f        (expect ΔF ≈ 3.5·ΔM inside clamp ranges)
  recapture if |ΔM| > max(20, 0.06·M_f) or |ΔF| > max(60, 0.06·F_f)   (tune band 4-8%)
             or dwell expired and |Δ| > 0        (optional; see 6.5)
             or live diameter need > held side   (covers FOV-driven growth, 6.5)
write S_frozen into mpDistances; push (addr, S_live bits) onto g_split_put_back
run original updateShadowSurface (+ whole drawShadowPass)
after pass (hook_02736C10, interp_fx.cpp:4050): restore S_live from g_split_put_back
```

- **Counter 1 — `S_live` restore (cull).** The cull worker reads surface splits after the pass
  (`interp_fx.cpp:3419,4082`); restoring the exact live values via the existing thread-local
  `g_split_put_back` (`:3430,4050,4083`) means culling, and the next pass's
  `calculateShadowRanges` overwrite, see untouched game state. Only the *drawn* geometry/env
  see frozen values — the same contract the interp blend already uses.
- **Counter 2 — `ΔS` (coverage/recapture).** Geometry, env distances, fades and mask
  thresholds all consume `S_frozen` consistently. The residual mismatch is coverage: the live
  slice can extend past the frozen slice by the band amount. This is absorbed by existing
  headrooms (side margin 1.06 × growth headroom 1.25 on the diameter need; depth headroom 1.5,
  `shadow_crop.h:40-47`) as long as the band stays small (6% of far ≈ 200 world units at
  F=3425, vs depth-span headroom of tens of percent). The trace `C` row `cover` ratio
  (`shadow_trace.cpp:245-259`) must stay ≤ 1.0; that is the acceptance check (§8).
- **Counter 3 (optional) — cull union band.** Casters near a band edge are culled by live
  bands but drawn into frozen-slice maps. To eliminate pop-in/out at band edges, cull with the
  union `S_cull,lo[i] = min(S_live[i], S_frozen[i])`, `S_cull,hi[i] = max(…)` per boundary.
  The cull hook already swaps view/projection pointers to a fixed-slot copy
  (`hook_027C93A8`, `interp.cpp:1123-1133`, slot `mem::kFixShadowCam`,
  `runtime/src/runtime.h:37`); the same trick can point the job at a frozen/union splits copy
  instead of racing the restored surface array on the worker thread. Phase 1 does not need it
  (band is small); it is the correct counter if band-edge caster pop is measured.

**Not countered (deliberately):** environment distances/fades are *not* restored to live after
the pass. The mask and lit materials read the uploaded env; restoring live thresholds there
would reintroduce route B in full and mismatch the frozen maps (receivers selected into a
cascade whose frozen slice does not contain them → range-guard artefacts). Frozen env +
frozen maps + live cull is the consistent split of concerns.

### II.6.3 Recapture bookkeeping (piggyback existing machinery)

- On recapture, `S_frozen := S_live` *at that moment* — never clamp to a canonical wide layout
  (that was the failed historical split hold). Density is preserved because frozen texel size
  equals live texel size at capture.
- Recapture coincides with the existing ladder-growth event: with frozen splits, slice diameter
  need is constant except for FOV/view-projection changes, so side jumps become rare and split
  recaptures can share the same re-rasterisation frame.
- Re-base the anchor on recapture *on the old lattice* (precision hygiene after long walks):
  `anchor += round((nearCentre_live − anchor)/spacing) * spacing` — the exact operation already
  in `shadow_crop_update_anchor` (`shadow_crop.h:194-195`). Lattice unchanged, float origin
  pulled back near the player.
- Minimum dwell (e.g. 30 logic steps ≈ 1 s) between recaptures, so an oscillating boom
  (camera collision flicker) cannot pump recaptures every step; the band check runs every pass,
  the dwell only gates *when* a triggered recapture applies. On dwell expiry with any nonzero
  Δ, recapture (slow-follow) so error does not accumulate indefinitely.

### II.6.4 Fail-open conditions (draw live splits, reset freeze state)

Reuse the existing fail-closed guards from `split_blend` (`interp_fx.cpp:3490-3497`): non-finite
values, change > 50% between steps (camera cut), size mismatch. Plus: demo/event/special-camera
ranges (`hd_layer_shadow.cpp:477-541` — these set `mAdaptive/mDynamic` and hard ranges; the
freeze must not fight scripted cameras), surface/context recreation (new surface pointer or
`SplitRec` mode mismatch, `:3468-3476`), shadow-scale or stability/uniform toggle (mode
generation bump; clears are the existing pattern at `:3644-3647`).

### II.6.5 FOV residual inside the freeze

Diameter also depends on the view projection (FOV/aspect:
`GeometryProjection.cpp:503-514` unprojects through the live projection). Frozen splits make
diameter constant *for a fixed FOV*; a sprint FOV ramp still grows need and ladder-jumps the
side once per ramp. That is bounded and event-like, not continuous sliding. Include
`liveDiameterNeed > heldSide` (computed from live corners, as `read_crop_slice` already does,
`interp_fx.cpp:3596-3604`) as a recapture trigger so FOV events recapture splits and resize in
the same frame instead of drifting.

### II.6.6 TV/GamePad

Two surfaces/contexts exist (TV + GamePad), each with own splits and crop state
(`docs/shadow-system.md` §2 "Two contexts"). Freeze state is per surface (like
`g_split_dist`), crop holds remain per context (`g_crop_state`, `interp_fx.cpp:3562`). The two
contexts may hold different frozen tuples; that is already true of their anchors and is
independent of player movement.

## II.7. Phase 2 (optional): parameter cache vs pixel cache

RAM headroom allows caching, but cache the **tuple**, not the pixels:

- **Pixel cache — rejected.** `drawShadowCascade` redraws model/world/extra lists every pass
  (`hd_layer_shadow.cpp:731+`; port stub hook `interp_fx.cpp:3894-3899`). Link and swaying
  foliage are in those lists; skipping re-rasterisation would freeze their shadows. Separating
  static-only lists per cascade is not how the game's draw lists are organised.
- **Parameter-tuple cache — trivially cheap.** Key: `(surface/context, S_frozen, sideUsed,
  snappedCentre, depthSpan, depthTranslation, mapPixels, stage/sun)`. Value: the frozen tuple
  itself. This is just §6.2 state persisted across passes; its only benefit over Phase 1 is
  avoiding recomputation, which is already negligible CPU. No GPU change, no invalidation
  beyond §6.4.
- If a future experiment ever skips cascade draws, invalidation must include: recapture (§6.3),
  any caster-list change, sun/stage change, shadow-scale change, and animated-caster frames
  (i.e. effectively every frame for near+middle models) — which is why Phase 2 pixel caching is
  not recommended.

## II.8. Known residuals the split freeze does *not* fix

Honest scoping (from `docs/shadow-middle-far-stability-ideas.md` §9 and `runtime/src/gfx/area_sample.h`):

1. **Footprint kernel** — kernel width/orientation/LOD level derive from screen-space
   `dFdx/dFdy` of shadow UV (`area_sample.h:900-913`, LOD dispatch `:1362-1376`). Approaching an
   edge changes its footprint continuously even with frozen splits.
2. **Mask grid** — primary mask at 640×360 over 1280×720 depth, then blur/downsample
   (`docs/shadow-system.md` §2). A world edge sweeps this fixed screen grid as the camera
   translates.
3. **Receiver reconstruction** — normal rebuilt from depth finite differences + game normal
   offset up to 20 world units (`docs/shadow-system.md` §4.1).
4. **Thin alpha-tested casters** — binary per-texel coverage flips as foliage sways.

Decision rule: if, with splits frozen and `used` side constant in the trace, stair steps still
slide during a *steady flat walk* (splits would be constant there even today), the driver is
(1)/(2), not splits — do not widen the freeze band chasing it. The §9 step-0 trace measurement
distinguishes the cases before any code is written.

## II.9. Verification plan

### II.9.1 Step 0 — measure current live drift (trace only, no code change)

`shadowtrace on`, Outset village/beach route: steady walk, run, slope/stairs, doorway
pull-in, idle turn. From existing rows compute per route:

- `S` row `splits` (`shadow_trace.cpp:291-292,300-306`): range of ΔM, ΔF and their correlation
  with `V` row `hd_height`/boom (`:115-127`). Confirms/refutes that splits move during the
  user's repro (expected: yes on slopes/doorways/run transitions; possibly ~constant on a
  perfectly steady flat walk — see §8).
- `[shadow-crop]` side/depth change lines (`interp_fx.cpp:3884-3891`): count per route minute =
  current ladder-jump rate (route A events).
- `B` row `game/need/used/diamNow` (`shadow_trace.cpp:236-242`): verify need follows splits.

### II.9.2 Host tests (before any console run)

Extract the freeze decision as a pure header (pattern of `shadow_crop.h`, e.g.
`shadow_split_hold.h`) and extend `runtime/tools/shadow_crop_test.cpp`-style tests
(build: pinned zig C++20 per `docs/shadow-system.md` §4):

- Recapture truth table: inside band → frozen retained; ΔM or ΔF past band → recapture;
  dwell gating; fail-open on >50% jump/non-finite/mode change.
- Clamp regimes: M at 300 (far floor 500, dF/dM = 1+0 = 1 there… verify: at M=300,
  2.5·(300−30)=675 > 500 so dF/dM=3.5 already; far floor only binds below M=230, unreachable
  given M≥300 — assert the implemented trigger uses both ΔM and ΔF independently regardless).
- Coverage invariant: frozen diameter ≥ live diameter × (1 − band) whenever no recapture;
  anchor re-base ≡ old lattice (`(anchor_new − anchor_old) mod spacing == 0`).
- Existing suites still pass: `area_sample: ok`, `shadow_crop: ok`.

### II.9.3 A/B wiring (per repo rule: every A/B option gets a Dev-tab switch)

Mirror `switchShadowLod`: settings key in `runtime/src/platform/settings_switch.h:55` style,
debug command like `shadowlod` (`runtime/src/platform/debug_switch.cpp:470-473,659`), env
startup override like `WWHD_INTERP_SHADOW_SPLIT`
(`interp_fx.cpp:3477-3480`). Default off for the test build; log recaptures as
`[shadow-splitfreeze] surface … M … -> …, F … -> … (ΔM …, ΔF …, step …)`.

### II.9.4 Console acceptance (later; player confirms visuals, no screenshots)

- Same Outset route with freeze on: `S` splits constant between recapture log lines; zero
  `[shadow-crop]` side changes between recaptures; `C` row `cover ≤ 1.0` throughout; no lit
  seam line at middle/far (range-guard symptom), no caster smear at band edges (ΔF band).
- Player A/B: steady walk/run — stair steps along tree/rock edges no longer slide/rescale with
  boom/height changes; seam no longer sweeps on slopes; near sharpness/contact unchanged
  (bias untouched in Phase 1).
- Perf: `tools/switch/perf_test.py` verdict lines at stock clocks with `[dk] clocks` check —
  expected ~0 GPU delta (same draws, same maps; CPU cost is a few float compares per pass).
  Do not call differences inside the printed interval gains/losses.
- Regression scenes: Outset village/beach, Dragon Roost, Windfall (reference perf scenes);
  60 fps interp on/off (`WWHD_INTERP_SHADOW_SPLIT=0` A/B) to confirm freeze precedence.

## II.10. Risks and open questions

- **Band-edge casters:** within the hysteresis band, casters between frozen and live band
  edges may rasterise outside the frozen slice footprint (light-space edge smear) or be culled
  live but drawn frozen. Bounded by band size; mitigations in §6.2 counter 3. Measure via
  `C` cover ratio + player check at the seam.
- **Mask threshold provenance:** env distances are verified in decomp
  (`hd_layer_shadow.cpp:662-663`); the exact mask uniform fields are as documented in
  `docs/shadow-system.md` §2 (the uploading function is a weak stub in the port). Confirm via
  `M` rows (`shadow_trace.cpp:337-358`) that env matrices/distances track the frozen splits
  before shipping.
- **`mCropOrigin/Span` consumers unknown:** if the cull job (generated code, not in decomp
  sources read here) consumes them, they are currently rewritten from *live* bounds
  (`interp_fx.cpp:3619-3622`) and would need the same frozen treatment. Check generated
  `027C93A8` consumers before finalising Phase 1 scope.
- **Anchor re-capture on state clear** (§5): independent one-off phase jumps; if measured,
  persist `g_crop_state` across toggles instead of clearing.

## II.Appendix — key locations

| What | File : lines |
|---|---|
| Split equations (`calculateShadowRanges`) | `decomp/wwhd_src/hd/hd_layer_shadow.cpp:452,465-468,526-528,546,558,564-571` |
| Tuning values/struct | `decomp/wwhd_src/include/hd/hd_layer_shadow.h:153-157` |
| Splits written to surface | `hd_layer_shadow.cpp:634-646` |
| Env distances/fades from splits | `hd_layer_shadow.cpp:657-691` |
| Slice corners/diameter from min/max depths | `agl/ShadowPlaneUpdate.cpp:13-26`; `agl/gx2/GeometryProjection.cpp:497-569` |
| Mode-2 crop (game) | `agl/ShadowProjection.cpp:50-79,107-109` |
| Holds/snap/anchor (port) | `runtime/src/gfx/shadow_crop.h:37-51,161-220,226-265,342-395` |
| Crop hook application | `runtime/src/interp_fx.cpp:3626,3643-3650,3767-3891` |
| Split interp + put-back machinery | `runtime/src/interp_fx.cpp:3426-3430,3477-3518,4042-4051,4055-4115` |
| Cull job camera copy | `runtime/src/interp.cpp:1085-1133`; `runtime/src/runtime.h:37` |
| Bias fixed reference | `runtime/src/gfx/shadow_bias.h:43-50`; scales `interp_fx.cpp:3918-4003` |
| Effective map widths | `runtime/src/gfx/deko/surfaces.cpp:794,811-838` |
| Mask kernel/crossfade/LOD | `runtime/src/gfx/area_sample.h:900-916,933-963,1079-1085,1362-1376` |
| Trace rows S/V/B/C/M | `runtime/src/shadow_trace.cpp:88-127,206-260,271-358` |
