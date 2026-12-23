# Close-to-ground blocky shadow staircasing: new fix directions and review

Status: **research and design record (2026-12-23)**. No runtime code was changed by this pass.
The player confirmed the issue on the **Outset** reference save: when the camera gets close to
the ground, the ground shadow becomes very blocky with visible staircasing. It is a **vanilla
issue**: it remains with the Dev tab's **Shadow stability improvements** off and with
**Consistent shadow detail** off (the option the player also called "continuous shadows").
The player also confirmed that the Picture tab's **Shadow maps: High** (2x all three maps)
helps, which validates the map-texel magnification root cause and motivates the dynamic
near-pass-only resolution investigation in section 4a. This page reflects on new ways to fix
the issue, reviews them against the existing shadow pipeline and the earlier failed attempts,
and records a measurement/decision plan. It does not propose another crop-hold or dither tweak:
those address different mechanisms and are already measured.

Related pages:
[shadow-system.md](shadow-system.md) (current reference),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) (the 79ad3cd /
df12cfd stability work and why it does not change map resolution),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md) (cascade density and detail
mismatch),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md) (minification/grazing footprint history),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (original mask/shadow review),
[shadow-distance-plan.md](shadow-distance-plan.md) (removed layout research).

> **Test-scene rule:** use the Outset village/beach save with the camera at its lowest reachable
> height over ground between Link and the camera. Do not use a sea/title save. Agents must not
> take screenshots; use logs, traces, counters and numeric checks.

---

## 1. What is confirmed, and what it rules out

The player's A/B is important:

- Turning off the Dev tab's **Shadow stability improvements** (which gates the `79ad3cd` and
  `df12cfd` work) does **not** remove the blockiness.
- Turning off **Consistent shadow detail** as well does **not** remove it either, so the
  `064b713` crossfade/caster-bias scaling is not the cause and the `baf1aa3` range guard is not
  the cause (the guard only prevents a crossfade sample outside the alternate map).
- Turning **Shadow maps** to **High** (2x all maps: 2048 instead of 1024) **does help**. That is
  the expected result if the artifact is shadow-map texel magnification: halving the world
  texel size halves the block size on screen. It makes the resolution hypothesis the leading
  one and shifts the design question from "is it resolution?" to "can we pay for extra texels
  only where they matter (near) and only when the camera is low?" (section 4a).
- The remaining alternatives are older always-on port fixes (host map-texel origin snap,
  far-cascade mode-2 projection, footprint filter, 60 fps split/fade interpolation) or a
  receiver/acne/mask issue; the resolution result argues against them as the main cause, but
  they are still checked in section 2.3 for completeness.

One current-port detail matters: the always-on footprint filter **bypasses when `smax <= 2`**
(the magnified regime) to keep near shadows sharp, and the `df12cfd` coarse 3x3 box only covers
middle/far layers and is gated by the stability switch. The near cascade has no magnified-case
filter at all. So the blockiness surviving both options off is expected if it is near-cascade
map magnification.

---

## 2. Why a close-to-ground camera makes the shadow blocky

### 2.1 The magnification regime

The shadow map stores one depth per host texel and the compare sampler does bilinear 2x2 PCF.
For a receiver pixel the screen-to-shadow Jacobian `J` (shadow texels per mask pixel) has
singular values `smax/smin`:

- `smax > 2`: the map is **minified** (one mask pixel covers several shadow texels). The port's
  footprint filter widens the tap kernel along the major footprint axis. This is the
  grazing/far "waves" regime covered by `shadow-far-edge-waves.md`.
- `smax <= 2`: the map is **magnified** (one shadow texel covers several mask/screen pixels).
  The filter returns the game's single 2x2 compare. Bilinear PCF interpolates four **binary**
  depth comparisons; the 0.5 contour of that binary field follows the texel grid, so the edge
  becomes a texel-scale staircase. Blurring the mask in screen space softens the step corners
  but does not remove the grid period. When one texel covers 3-8 screen pixels, the staircase
  is plainly visible.

A close camera reduces the world size of a ground pixel, moving the near ground from
`~1 texel/pixel` into the magnified regime. The camera's chase height is the direct control:
the lower the eye, the smaller the footprint on the ground directly below and in front of it.

### 2.2 Cascade numbers at the failure case

The Default cascade ranges are (from `calculateShadowRanges`):

```
near band:   [30, middle]           middle = clamp(2.5*boom - 4*heightAdj, 300, 1000)
middle band: [middle, far]          far = middle + clamp(2.5*(middle - 30), 500, 2500)
far band:    [far, 14000]           models only
```

When the camera is low, `heightAdj` rises and `middle` moves toward its 300 minimum; `far`
follows (`middle=300 -> far=975`). The near cascade is mode 1, a rectangular fit to the clipped
workspace; the middle/far cascades are mode 2 squares sized from the slice diagonal.

From the captured Outset trace (`build/verify_next2.log`, camera height field `hd_height=60`,
`middle~420`, `far~1395`):

- near cascade rectangle: `cp[0] ~ 0.002140`, `cp[5] ~ 0.004326` -> side X ~934, side Y ~462
  world units, **~0.91 x ~0.45 world units per texel** (anisotropic);
- middle cascade mode-2 square: side ~3286 at `[420,1395]` -> **~3.2 world units per texel**
  (game's live square; the stable side is ~1.06x that);
- at the low-camera minimum `[30,300]` / `[300,975]`, the near slice diameter is ~707 (mode-2
  equivalent ~0.69 units/texel) and the middle square diameter ~2296 (~2.24 units/texel).

For a 960x540 mask pixel, the ground footprint at horizontal distance `d` from a camera at
height `h` (flat ground, FOV 60) is approximately

```
footprint = ((h^2 + d^2) / h) * 2*tan(30 deg) / 540   world units per mask pixel.
```

Using the measured near-cascade texels `(0.91, 0.45)` and camera height `h=60` game units
(100 units ~ 1 m):

| Ground distance `d` | footprint (world units/mask px) | near texels per px (X/Y) | shadow texel on screen (px, X/Y) |
|---:|---:|---:|---:|
| 30 | 0.16 | 0.18 / 0.36 | **~7.6 / 3.8** (magnified) |
| 50 | 0.22 | 0.24 / 0.48 | **~5.6 / 2.8** (magnified) |
| 75 | 0.33 | 0.36 / 0.73 | **~3.7 / 1.8** (magnified) |
| 100 | 0.48 | 0.53 / 1.07 | ~2.5 / 0.9 (X magnified, Y at 1:1) |
| 150 | 0.93 | 1.02 / 2.06 | filter active (minified) |
| 200 | 1.55 | 1.70 / 3.44 | filter active (minified) |
| 300 | 3.34 | 3.66 / 7.39 | filter active (minified) |

So the ground between the camera and Link (roughly `d = 30..100` at low camera height) is
**magnified 2-6x** in the near cascade, exactly the "blocky staircasing" regime. By contrast,
at `h=60` the middle cascade starts at `d >= 300` where the ground footprint is already
`~3.3` world units/mask pixel, larger than its ~2.2-3.2 unit texel, so middle ground is
minified/filtered rather than magnified. The near cascade is therefore the primary suspect;
the middle cascade remains a secondary suspect when the camera looks down more steeply or its
band is smaller.

At `h=30` the near ground is magnified even further (a texel is ~4.7-9.5 screen pixels at
`d=30..50`). The exact in-game camera height at the failure spot should be read from a trace
before choosing a fix; the table is a model, not a claim that every failure has `h=60`.

### 2.3 Other mechanisms to rule out before committing to a map-resolution fix

The blocky pattern could still come from one of these; each has a cheap diagnostic:

1. **Shadow-map magnification of a silhouette (primary):** block size follows the shadow-map
   texel size, is anisotropic in the near cascade (`0.91 x 0.45`), and halves when the map is
   doubled (`raw shadowscale 2`, the existing High maps option).
2. **Ground self-shadow/acne:** the ground is in the caster list for cascades 0/1; if the
   caster polygon bias is wrong for the near cascade, blocks cover ground areas rather than
   following a caster silhouette, and can change with the sun/ground angle. Test with a
   temporary bias/normal-offset probe (not a blind change).
3. **Receiver normal reconstruction/normal offset:** the mask rebuilds the normal from a 2x2
   depth gather and offsets the lookup by `20*(1-|N.L|)^9` world units. At close range a
   noisy reconstructed normal can produce blocky patches at the scene-depth texel scale, not
   the shadow-map texel scale. Check the reconstructed normal/offset magnitude and test with
   the offset temporarily clamped/disabled.
4. **Mask resolution/blur chain:** the mask is 960x540 and is blurred at full and quarter
   sizes. Its blocks would stay fixed in screen pixels when the map scale changes, unlike
   shadow-map blocks. This is a lower-probability cause of the reported "very blocky"
   staircasing, but check the block size against the shadow texel footprint.
5. **Older always-on port fixes:** the host map-texel origin snap and far-cascade mode-2
   projection only move/quantize the grid; they cannot change the texel size. The footprint
   filter is inactive at `smax <= 2`. None of them explains magnified blockiness.

---

## 3. Review of earlier attempts and why they do not solve this

| Direction | What it does | Why it cannot fix close-ground magnification |
|---|---|---|
| Stability crop/hold/depth/near snap (`79ad3cd`, `df12cfd`) | Stabilizes the map's world grid, scale, depth range and near translation | They change *where/when* the grid is sampled, not the number of texels under a magnified ground pixel; the player confirmed the issue with them off |
| Footprint filter (`area_sample.h`) | Widens PCF support when `smax > 2` | Inactive in the magnified regime (`smax <= 2`); widening it at magnification only blurs the staircase and costs near sharpness |
| Coarse-layer 3x3 box (`df12cfd`) | Softens magnified middle/far layers | Only middle/far and gated by stability; does not cover the near cascade, which is the primary suspect here |
| Mipmaps / anisotropic filtering | Prefilter minified maps | Magnification reads mip 0; anisotropy is a minification filter and the compare sampler has no anisotropy anyway |
| Dither normalization | Matches penumbra world radius | `mNoiseWidth` was measured `0` on the console (trace `N` row, 2026-12-23); no effect |
| Split/crop layout hold | Keeps the middle band/crop fixed | Changes coverage/density trade-offs, not near-cascade texel count; widening the layout previously made shadows coarser |
| Blind normal-offset reduction / bias change | Changes receiver/caster offsets | May fix an acne/patch branch, but not silhouette texel magnification; must be measured first |
| Temporal jitter/accumulation | Averages sub-texel samples over frames | Ghosting in motion, reprojection cost and 30/60 fps interaction; not a first-line fix |

---

## 4. New fix directions (proposed and reviewed)

Ordered by expected impact for the confirmed close-ground near-shadow case and by cost.

### N1. Near-cascade-only higher resolution (or near-only detail map) — **recommended first experiment**

**Idea.** Give cascade 0 more texels without doubling the whole 3-layer array: e.g. a separate
near shadow map at 2048x2048 D16 (4x near texels) while middle/far stay 1024, or a separate
small near detail map covering a short distance around the camera/Link (512x512 or 1024x1024
over ~100-200 units). Near texel world size drops from ~0.45-0.91 to ~0.23-0.46 (2x map) or
~0.1-0.2 (detail map), so the magnified block period on screen drops proportionally (at `h=60`,
`d=50`: from ~3-6 px to ~1.5-3 px at 2x, or ~0.7-1.5 px at 4x).

**Cost / risks.**
- GPU fill: the near cascade's depth-only draws run at 4x the pixels for a 2x map (16x for
  4x); the shadow pass was ~0.8-1.5 ms total in earlier profiles, but the near pass draws
  world+actor+effect lists, so the added fill/vertex work must be measured with
  `perf_test.py` at stock clocks.
- Memory: a separate 2048x2048 D16 map is ~8 MiB (near layer currently 2 MiB of the 6 MiB
  array); 4096 is ~32 MiB.
- Renderer/shader: the current mask samples one `sampler2DArrayShadow` for all layers. A
  separate near map needs either a second sampler/branch in the mask or per-layer resolution
  support. The footprint filter's baked `mapPixels`, the dither world-width scaling (currently
  inert because `mNoiseWidth=0`), and `shadow_bias.h`'s per-cascade texel metric assume the
  same map width for all slices; they must become per-layer if the near map has a different
  size.
- `raw shadowscale 2` (High maps) already renders all three at 2x. It is the quickest way to
  test whether resolution is the cause before building a near-only path: if 2x all maps removes
  or halves the blockiness, N1 is validated; if 2x all still shows it, resolution alone is not
  enough.

**Review.** The most direct, physically correct fix if the diagnosis is near-map magnification.
Near-only 2x is cheaper than the existing High option (which doubles middle/far too) and should
be the prototype to cost first. Do not assume it is cheap: measure. A separate detail map (N1b)
can be even denser for very little memory, but needs a fourth shadow pass/cull or a separate
caster list and a mask branch/blend, so it is the second step if near-only 2x is not enough.

### N2. Rectangular mode-2 crop for middle/far (zero GPU cost, helps the middle side) — **recommended low-risk companion**

**Idea.** The mode-2 crop is forced to a square of the slice diameter. The actual slice
footprint in the light plane is anisotropic: at a side-lit view (yaw ~100 deg, pitch ~-11 deg)
the full-slice extents are about `2874 x 1626` while the square side is ~3286. Patching
`mCroppedProjection` rows 0/1 with **per-axis held extents** (same full-slice bounds, 1.06
margin, hold/headroom/anchor already in `shadow_crop.h`) gives ~1.2x denser texels in one axis
and ~2x in the other for middle/far at zero GPU cost. This reduces magnified middle/far
blockiness when the camera looks at middle ground, and reduces general middle coarseness.

**Cost / risks.** CPU-only. The main risk is orientation churn: actual extents vary with camera
yaw/pitch, so the hold must use a rotation-invariant per-axis bound or the existing coarse
ladder/headroom; otherwise resizing returns. A fully rotation-invariant rectangle uses the
max-over-yaw width per axis (the old `shadow_crop_yaw_width` formula, per axis), which is
tighter than the 3D diameter but not as tight as the instantaneous rectangle; measure both.
It does not fix the near cascade (which is already a rectangular mode-1 fit).

**Review.** Worth doing regardless as a zero-GPU density improvement for middle/far, but it is
not a substitute for N1 for the close-ground near shadow.

### N3. Sub-texel silhouette reconstruction in the mask (edge-fit PCF) — **research prototype**

**Idea.** Instead of accepting bilinear interpolation of four binary compares, sample a small
neighborhood of shadow-map compares for magnified near pixels (e.g. 3x3 or 4x4 hardware
compares), build the local binary inside/outside pattern for the receiver depth, estimate the
local edge line (gradient/Sobel or least-squares/marching-squares fit) and compute fractional
coverage at the receiver's sub-texel position. A straight caster edge would then be drawn as a
smooth line with sub-texel precision rather than a grid-aligned staircase, without increasing
map memory.

**Cost / risks.** 9-16 texture compares per magnified near pixel (only for the near cascade
and `smax <= 2`; the near region is a fraction of the screen); shader cost must be measured.
The binary neighborhood is noisy for thin foliage, alpha-tested cutouts, overlapping casters
and corners; a line fit can round corners or create crawling artifacts if not carefully
weighted; multiple caster depths mean "inside" differs per receiver depth (the binary compare
already handles this, but fitting an edge across different depth layers is ambiguous). Fail
closed/fallback to the game compare for non-smooth neighborhoods.

**Review.** A genuinely different, sharpness-preserving attack on magnification; research-grade
risk. Worth a small prototype only after N1 establishes the resolution hypothesis and if
near-only 2x is too expensive or still not sharp enough.

### N4. Screen-space contact / near-field ray-marched sun shadow — **promising complement, higher cost**

**Idea.** In the mask, for receivers in the near band (or only when the camera is close to
ground), march a few steps from the receiver toward the sun in screen space using the scene
depth/normal buffers and accumulate occlusion. This uses the screen's own resolution, so the
shadow of visible near casters (Link, nearby rocks/bushes) is crisp and has no shadow-map
texel staircase. Blend it with the shadow-map result (e.g. contact shadow darkening, or a
mask layer that fades with distance).

**Cost / risks.** Per-pixel ray-march cost in the mask (8-16 steps, perhaps only in the near
band) on a 960x540 pass; depth-buffer-only occlusion misses casters outside the screen or
behind the camera, and can self-occlude without careful bias; thin foliage/alpha cutouts are
not represented by the depth buffer; blending can double-darken or create halos.

**Review.** A real complement for the "shadow between Link and the camera" case, because those
casters are on-screen, but it does not replace the shadow map for off-screen casters and it is
not free. Prototype only if N1/N2 are insufficient or the perf budget allows; keep it a
near-field overlay, not a replacement.

### N5. Coverage/MSAA shadow map (multiple sub-texel depths per texel) — **reviewed, not preferred**

**Idea.** Store 2x2 depth samples per shadow texel (or resolve a 2x2 MSAA depth target into
four channels) and average the four compares in the mask. This is effectively 2x resolution in
each axis for silhouette coverage, at 4x depth storage and 4 compare fetches per lookup.

**Review.** Same memory/fill class as a 2x map (N1) but with more shader work and no hardware
compare support for multi-sample resolve; dominated by N1 for this renderer. Reject unless
per-layer texture resolution is impossible in deko and a single packed map is easier.

### N6. Prefiltered shadow visibility / moment shadow map (VSM/EVSM/MSM) — **powerful but heavy**

**Idea.** Render caster depth moments into a filterable RG16F/RGBA16F target (or a separate
near-only map), filter them bilinearly/trilinearly, and reconstruct smooth visibility in the
mask. Filtered moments are continuous, so edges do not show the binary texel staircase at any
magnification.

**Cost / risks.** Extra render target format/pass, memory bandwidth, light bleeding on
overlapping casters and thin foliage, precision/artifact tuning; a large renderer change for a
problem that N1 may solve much more cheaply.

**Review.** Real technique, but too large/risky for the first attempt on Switch; keep as a
fallback only if resolution and reconstruction both fail.

### N7. Receiver-side bias/normal-offset branch — **cheap if the failure is acne, not silhouette**

**Idea.** If the diagnostic branch in section 2.3 shows blocks are ground self-shadow/acne
rather than caster-silhouette magnification, adjust the near cascade's caster bias (per-cascade
world-space slope/units, extending `shadow_bias.h` to near) or the mask's normal offset/slope
term. This is low-cost and zero-GPU, but it is not a magnification fix.

**Review.** Do the diagnostic first; do not change bias/normal offset blindly (the earlier
near/middle work deliberately calibrated those and the game's values are look-defining).

### N8. Dynamic cascade layout / extra near detail cascade — **larger layout change**

**Idea.** Lower the near split's 300 minimum when the camera is low, or add a short fourth
"contact" cascade around the camera/Link. Lowering `middle` also lowers `far` (its formula is
tied to `middle`), so world/foliage shadows beyond the new `far` fall into the models-only far
cascade and disappear unless cascade 2 also draws the world (extra draws); a fourth cascade
requires another shadow pass and mask layer. A separate small detail map (N1b) is the cheaper
version of the same idea.

**Review.** Do not lower splits alone; it trades blockiness for missing world shadows. A detail
map or near-only resolution is preferable.

### N9. Perspective / trapezoidal shadow map (non-uniform texel allocation) — **reject for this port**

**Idea.** Use a perspective light projection or trapezoidal/light-space perspective mapping so
texels concentrate near the camera/ground instead of uniformly across the light-space slice.
This directly targets magnification without more total texels.

**Review.** Classic PSM/TSM artifacts (caster clipping behind the light, projection aliasing,
seams between cascades) and a large rewrite of the projection/cull/mask path; not justified for
one close-ground case on a 30 fps Switch target. Reject unless the project later needs a
generalized shadow map redesign.

### N10. Temporal jitter/accumulation — **reject for now**

**Idea.** Jitter the near map origin/projection or PCF taps per frame and accumulate in a
temporal buffer to increase effective resolution.

**Review.** Ghosting in motion, reprojection/history cost, interaction with 30/60 fps
interpolation and moving foliage; not a clean fix and likely to trade staircasing for temporal
artifacts. Reject as a primary direction.

---

## 4a. Dynamic near-pass-only resolution based on camera height (investigation, 2026-12-23)

The player's **Shadow maps: High** result (2x all maps helps) plus the desire not to pay High's
cost everywhere motivates this design: keep the default map allocation for middle/far, and
switch **only the near cascade** between 1x (1024) and 2x (2048) depending on how close the
camera is to the ground. This section checks whether that fits the existing deko/game
architecture, what it would touch, and what its real cost/risk is.

### 4a.1 What the current renderer assumes

- One guest `GX2Surface` is the whole shadow map: 1024x1024, D16, up to 3 array slices
  (cascades 0/1/2). `surfaces.cpp::is_shadow_map` recognizes it; `wanted_scale_uncached` gives
  **all slices one `Surface::scale`** from the player's `Shadow maps` factor (0.5x/1x/2x,
  `render::shadow_map_pixels() = 1024 * scale`). The image is `1024*scale` square per slice.
- The game still thinks the map is 1024x1024. The deko draw path scales the guest viewport and
  scissor by `g_drawScale = target->scale` (`draw.cpp`); every cascade draw uses the full
  guest 1024x1024 viewport on its `depthSlice`, so all slices render at the same host size.
- The mask is a rewritten guest pixel shader (`area_sample.h`, `shaders_dk.cpp`) sampling one
  `sampler2DArrayShadow`. Its UVs come from `uf_remappedPS[6..17]` (`mSecondProjection *
  mTransform` built from the game's `mCroppedProjection`); the footprint filter bakes
  `mapPixels = render::shadow_map_pixels()` and the host texel `1/mapPixels`.
- The crop hook (`hook_027C8270`) uses the same global `mapPixels` for the mode-2 origin snap
  and mode-1 near translation snap; `shadow_bias.h` scales the middle caster bias using the
  near/middle half-side ratio (it assumes the same map width for both slices, so map width
  cancels); `shadow_trace` logs the one global `mapPx`.
- The shadow map is cleared every frame as a whole (`clear_depth_stencil`: `bind_whole` on
  each cleared slice). The cull job and cascade splits do not depend on map resolution.

### 4a.2 Recommended shape: fixed max-size array + per-layer effective scale

A clean, low-plumbing design is to **allocate the shadow array once at the maximum needed
resolution** (2x = 2048 for the near switch) and give each slice an **effective render scale**
that can be lower than the allocation:

- Allocation: shadow map image 2048x2048 x3 D16 (24 MiB; +18 MiB over the default 6 MiB). The
  player's `Shadow maps` scale still multiplies the base (Original 1x, Fast 0.5x, High 2x);
  when the player is already at High there is no dynamic change (all slices 2x). When the
  player is at Original, middle/far remain 1024 while near can be 1024 or 2048.
- Shadow pass draw: for `depthSlice == 0`, set the host viewport/scissor scale to
  `nearScale` (1 or 2) instead of the array's `target->scale`; for slices 1/2 use `baseScale`
  (1 at Original). Because the guest viewport is the full 1024 square, rendering at scale 1
  writes a 1024x1024 region in the layer's lower-left (or chosen) corner, and scale 2 fills the
  2048 layer. The game's projection matrix is unchanged; only the host viewport scale changes.
  The existing `set_viewport`/`scale_scissor` helpers already take a scale argument; the
  change is to choose it per `depthSlice` for shadow targets (and keep `g_drawScale`/cache
  keys correct).
- Mask lookup: if a layer's content occupies `effectiveScale / allocScale` of the texture in
  each axis, the mask must sample at `uv * ratio` (and its filter derivatives scaled by the
  same ratio) for that layer:
  - near layer: `ratio = nearScale / allocScale` (1.0 when near is 2048 in a 2048 array, 0.5
    when near is 1024);
  - middle/far layers: `ratio = baseScale / allocScale` (0.5 at Original with a 2048 array).
  The footprint kernel can keep `texels = allocPixels` baked and receive scaled derivatives
  (or equivalently use `effectivePixels = 1024 * effectiveScale`), so the PCF footprint is
  still measured in the layer's real texels.
- How to pass the runtime ratio to the mask without shader-variant churn: the decompiled mask
  already declares an unused 16-byte uniform `uf_fragCoordScaleCompatPadding` immediately
  before `uf_tex0Scale` (the same padding `area_sample::rims_offset` finds for the shadow blur
  in Vulkan; the mask body does not read it). Deko can write the per-layer ratios (e.g.
  `nearRatio`, `midRatio`, `farRatio`, one spare float) into that padding during uniform
  packing, like Vulkan writes the rims weight. One mask variant, no re-translation or compile
  when the near scale changes. (The alternative is two baked mask variants, one per near scale,
  with a variant-key bit and `invalidate_shader_variants()`; simpler source but a possible
  translation/compile hitch on the first switch and extra cache entries. The padding path is
  preferred if the uniform writer is added.)
- Depth compare, layer selection and bias: the layer's projection/depth values are unchanged;
  only UV/derivatives are scaled. `shadow_bias.h`'s metric must include the effective map
  width (`slope world reach` scales with side/mapPixels; today the same mapPixels cancels in
  the near/middle ratio, so with near 2048 and middle 1024 the middle scale must be computed
  from the real per-layer widths). If near world slope bias should stay exactly as before when
  near switches to 2048, compensate the near slope scale by 2 (or accept the slightly smaller
  near bias; it may actually help contact, but must be calibrated/tested).
- Origin snap: the mode-2 host-texel origin snap must use the middle/far effective map width
  (1024), not the allocation width (2048); the near mode-1 translation snap must use the
  near effective width (1024 or 2048). `hook_027C8270` needs a per-layer/context effective
  width rather than the single `render::shadow_map_pixels()` (e.g. renderer exposes
  `shadow_effective_pixels(layer)`; the hook already knows the context and can map it to the
  cascade index or the backend can pass it through the existing state). This is easy to get
  wrong and would show up as half-texel origin drift in the trace `B` rows.
- Clear cost: clearing all three 2048x2048 layers every frame would cost ~4x the default
  shadow clear (the docs measured the default shadow clear at ~0.4-0.6 ms). Either clear only
  the active `1024*effectiveScale` rect of each slice (if the deko clear path can set a
  viewport/scissor for the depth clear) or clear layer 0 at its effective rect and layers 1/2
  at 1024; do not pay a 2048 clear for middle/far when they render at 1024. A separate near
  2048 texture (below) also avoids clearing unused array texels.
- Shader/filter key: `shadow_filter_config(mapPixels)` currently chooses 8 taps/1.0 at 1024 and
  12 taps/1.25 at 2048. With a fixed 2048 allocation, either bake the 2048 filter for all
  layers (more taps/strength on middle/far) or use per-layer tap config in the generated
  helper (more shader code); the former is a small extra cost, the latter more work. The
  footprint support remains correct either way because derivatives are in real texels.

### 4a.3 Alternative: separate near shadow map

Instead of one mixed-resolution array, keep the existing 1024x1024x3 array for middle/far and
add a separate 2D (or 1-layer array) near shadow map at 2048x2048:

- Pros: near and middle/far have independent resolution, clear size and filter config; the
  middle/far path is untouched; the near texture can be resized or cleared separately.
- Cons: the mask shader must sample a second texture (near 2D/array vs middle/far array) and
  the deko draw path needs a second shadow render target/descriptor binding for cascade 0;
  the rewritten mask's `textureUnitPS1` is currently one sampler, so adding another sampler is
  more invasive than the padding-uniform path. The dynamic near scale still needs a runtime
  UV ratio if the near texture is 2048 but rendered at 1024 when high.
- Verdict: worth considering only if the mixed-resolution array's filter/clear trade-offs
  prove too awkward or if a 4x near map is wanted later.

### 4a.4 Camera-height trigger and hysteresis

- **Source of "camera height":** the game's shadow camera already has `mHeight` (`+0x280`) and
  `mHeightOffset` (`+0x7CC`), and `calculateShadowRanges` uses
  `height = mHeight + mHeightOffset - 70`; the trace `V` row logs `hd_height`. In the Outset
  bench trace `hd_height = 60` (and `middle` ~420), while the camera eye is only ~90-100 units
  above Link's position. Before choosing a threshold, capture a trace at the actual failure
  view and confirm whether `hd_height`/`mHeightOffset` falls as the camera gets close to the
  ground, or whether the relevant quantity is the actual eye height above the ground/Link
  (`eye.y - ground.y` or `eye.y - target.y`). If `mHeight` is a fixed camera parameter (not the
  live height), use the live eye/target height or the camera's collision-adjusted height
  offset; do not guess.
- **Threshold and hysteresis:** switch near to 2x when the height falls below a threshold
  (e.g. near-ground), and back to 1x only above a higher threshold with a gap (hysteresis) and
  a minimum dwell (e.g. 30 logic steps) so camera bobbing/shake cannot flap the scale every
  frame. Apply the decision once per logic step (30 Hz), not per rendered pass, so the map
  does not alternate between 1x and 2x within a 60 fps step.
- **Player scale interaction:** define the near dynamic target relative to the player's
  `Shadow maps` choice. A simple policy: `nearEffective = max(baseScale, min(2, baseScale * 2))`
  when the camera is low, `nearEffective = baseScale` when high. At Original (1x) this gives
  1x high / 2x low; at High (2x) it is 2x always (no change); at Fast (0.5x) it gives 1x low
  (still cheaper than High). The user specifically wants not to be forced to pick High for
  near ground; this policy gives Original the High near resolution only while low.
- **Transition appearance:** changing near texel size 1x↔2x changes shadow edge sharpness and
  the near world-space slope bias (halves unless compensated). Hysteresis avoids frequent
  toggling, but a crossing still changes the look in one frame. Choose thresholds where the
  near ground is already leaving the magnified regime (so the 1x side is acceptable) and
  consider holding the near bias world reach constant when switching; test the transition
  visually (player) at the threshold. There is no crossfade between resolutions without two
  maps; do not add one unless the pop is objectionable.

### 4a.5 Expected cost and review

| Item | Cost / effect |
|---|---|
| Memory | 2048x2048x3 D16 = 24 MiB vs default 6 MiB (+18 MiB) with the mixed-resolution array; separate near 2048 map is ~8 MiB (+6 MiB) plus the 6 MiB array = 14 MiB |
| Shadow fill | near slice 4x pixels only when camera is low; middle/far unchanged (1x). Compare High: High renders all three at 4x, and the docs measured High about 17-20% slower in the busiest views; near-only dynamic should be well below that, but still measurable |
| Clear | fixed array clear would be ~4x; must clear only active regions or use a separate near target, otherwise the saving is lost |
| Mask | a few ALU per pixel to apply the UV ratio; no extra taps unless the 2048 filter config is used for all layers |
| CPU | one height read/hysteresis per logic step; a few uniform values per mask draw |
| Risk | moderate renderer plumbing (per-layer viewport scale, uniform padding writer, effective map width for snap/bias/filter), transition pop at threshold, clear cost if done naively |

**Verdict.** This is the best-matched dynamic solution to the confirmed High-maps result:
it spends extra texels only on the near cascade and only when the camera is low, without
touching middle/far density or requiring the player to choose High. It is more work than a
uniform PCF tweak but much cheaper at runtime than High and more targeted than a global
resolution increase. Recommended prototype order:

1. **Static near-only 2x first** (no trigger): allocate the 2048 array, render near at 2048
   and middle/far at 1024 with the mask UV ratio and effective-map-width plumbing. This
   validates the visual result and measures the near-pass fill/clear cost without the dynamic
   state; it is also an easier A/B against High.
2. Add the **camera-height trigger + hysteresis** (1x↔2x near) once static works; verify the
   transition at the threshold and check the trace at the failure view to choose the height
   field/thresholds.
3. Measure stock-clock `perf_test.py` on Outset with near high/low; compare against Original
   and High. If near-only 2x is not sharp enough at the lowest camera, consider 4x near (32
   MiB) or the N3 reconstruction idea; if clear/fill is too costly, use a separate near target
   and/or restrict the update to the near layer only.
4. Keep the existing Dev-tab A/B switch scope unchanged unless the new resolution option is
   deliberately added to it; document whether dynamic near resolution is gated by the same
   option or by the player's Shadow maps choice.

### 4a.6 Static near-only 2x implemented (point 1, 2026-12-23)

The first prototype is implemented in the working tree:

- `renderer.h/cpp`: new `shadow_base_map_pixels()`, `shadow_near_map_pixels()`,
  `set_shadow_layer_pixels()` and `shadow_layer_scale(layer)`; `shadow_map_pixels()` remains
  the allocation/image width.
- `surfaces.cpp::wanted_scale_uncached`: shadow maps use `base = min(playerScale, 2)`,
  `near = shadow_stability() ? min(2, base * 2) : base`, allocation `max(base, near)`. At
  Original (1x) with stability on: image 2048, near 2048, middle/far 1024; with stability off:
  image 1024, all layers 1024. High (2x): all 2048; Fast (0.5x): near 1024, middle/far 512
  when on (all 512 when off). The `wanted_scale` memo key includes the stability bit so
  toggling the Dev switch rescales the shadow map and re-logs. It sets the three widths, logs
  `[shadow-map] shadow maps: near 2048, middle/far 1024, image 2048 (player 1.00x)` and
  invalidates shader variants when any width changes.
- `deko/draw.cpp`: shadow-target draws use `render::shadow_layer_scale(depthSlice)` for the
  host viewport/scissor scale, so middle/far render at 1024 into the lower-left sub-rect of
  their 2048 layers while near fills its 2048 layer.
- `gfx/area_sample.h` + `deko/shaders_dk.cpp`: `rewrite_shadow_area` now takes a separate
  coarse filter config and UV ratio; it generates `wwhdShadowKernelNear` and
  `wwhdShadowKernelCoarse` with their own taps/strength/effective texels and scales middle/far
  sample UV by `basePixels / allocationPixels` (`wwhdCoarseUvRatio`). Near uses the 2048
  filter config (12 taps / 1.25x), middle/far keep the 1024 config (8 taps / 1.0x). The mask
  variant key mixes allocation, base and near widths; `kTransVersion` 29.
- **Receiver-plane depth bias** (mask): `wwhdShadowReceiverBias` computes the receiver's
  shadow-space depth gradient per effective texel from the footprint Jacobian and depth
  derivatives and subtracts `min((|gu|+|gv|)*radius, 0.005)` from the compare reference,
  with radius covering the tap support (single 1.0, coarse box 1.5, footprint `0.5*W`).
  Crossfade alternate samples carry explicit alternate-projection depth derivatives. Baked
  on when **Consistent shadow detail** is on (`receiver bias on` in `[shadow-filter]`), off
  otherwise; this is the receiver-side fix for the remaining middle self-shadow acne on lit
  surfaces (the caster bias scaling alone was only a compensation).
- `interp_fx.cpp`: mode-2 origin snap uses `shadow_base_map_pixels()`, near mode-1 translation
  snap uses `shadow_near_map_pixels()`; `update_shadow_bias_scales` keeps the game's
  1024-map world bias (slice 0 slope scale `nearPixels/1024`, slice 1 the 1024-reference side
  ratio times `basePixels/1024`). The first console build included map width in the texel
  metric instead, halving middle slope bias at Original and causing middle self-shadow acne
  (fixed; the receiver-plane bias then handles residual acne without raising caster bias).
- `shadow_trace.cpp`: `B` rows add `nearPx`/`basePx` beside `mapPx` (allocation).

Checks so far: `shadow_crop_test` (`shadow_crop: ok`), `area_sample_test` (`area_sample: ok`,
including the near 2048 / coarse 1024 / ratio 0.5 generated-source case), offline real mask
rewrite for 2048 near + 1024 base compiled with `dksh_cache build` (`compiled 1/1; failed: 0
in glsl_to_deko, 0 in uam`, 39,585-byte DKSH), native NRO built
(`built build\switch-dk\wwhd.nro`). The dynamic near-resolution trigger and near gradient
blur were later prototyped and removed (2026-12-23): static near-only 2x worked better and
the blur had no visible effect; the static near-only 2x build remains.

**Console verification (2026-12-23):** deployed to the console (`crc32 ok`). Boot log showed
`[shadow-map] shadow maps: near 2048, middle/far 1024, image 2048 (player 1.00x)`,
`[dk] shadow map 218FC800: 1.00 -> 2.00 (2048x2048 image)`, the three per-slice clears, and
`[shadow-filter] sun mask built-in footprint filter: near 2048 px (12 taps x 2 rows, 1.25x),
middle/far 1024 px (8 taps x 2 rows, 1.00x), image 2048, 2 calls rewritten, crossfade 10%,
coarse box on, 30208 bytes`; the new mask variant compiled once in 1608 ms with 0 failed
shaders. At the Outset failure view (`warp 0`; trace `V` row `hd_height=60`, fov 60,
near/middle split `419.99`), `B` rows report `mapPx=2048 nearPx=2048 basePx=1024`, and GPU
pass samples show `shadow clear 2048x2048` ~0.8-1.1 ms and `shadow 2048x2048` ~0.3-1.2 ms
(the sampled shadow pass is noisy; the previous 1024 clear was ~0.2-0.3 ms, so the whole-image
2048 clear costs roughly +0.6-0.8 ms, not 4x, with depth compression on). The view ran
29.6-29.7 fps at ~3,017-3,467 draws at stock clocks (CPU 1020 / GPU 384 / memory 1331 MHz);
this is an in-game sample, not a controlled `perf_test.py` verdict. Variant checks:
`shadowscale 2` -> near/middle/far 2048, image 2048, filter 12x2/1.25 both, 1 compile
2308 ms, 0 failed, `[shadow-fit] map quantize 1024 x 1024 -> 2048 px`; `shadowscale 0.5` ->
near 1024, middle/far 512, image 1024, filter 8x2/1.00 both, 1 compile 1831 ms, 0 failed,
quantize -> 512 px; returning to Original reused the cached variant (0 compiles).
`shadowstability 0` logged `[shadow-filter] ... coarse box off, 30201 bytes`, 1 compile
2182 ms, 0 failed; restoring on reused the cached variant. Saved settings remained
`switchShadowScale=1`, `switchShadowStability=1`, `switchShadowUniform=1`. After the bias fix
was deployed, the console log showed `[shadow-bias] applied to shadow slice 0: scale units
1.000, slope 2.000 -> units 80.000, slope 6.000` and the middle slice restored to its
1024-reference scale (`0.386 / 0.141` at Outset, vs the halved `0.070` before); the game
was left at Outset Island with Original near-only 2x active. A subsequent receiver-plane
bias build was deployed (`[shadow-filter] ... coarse box on, receiver bias on, 32031 bytes`,
one mask compile 1795 ms, 0 failed) to remove the residual middle self-shadow acne on lit
surfaces; player visual confirmation of the close-ground result and the acne fix is still
pending.

Known cost/behaviour items to check on console:

- The clear path still clears the full 2048x2048x3 image every frame (`bind_whole`; deko's
  depth clear has no rect/scissor form), so the clear is ~4x Default unless depth compression
  makes it cheap; measure before keeping static near-only 2x.
- **Bias regression found and fixed (2026-12-23):** the first console build included each
  layer's map width in the bias texel metric, which halved the middle slope scale at Original
  (`0.141 -> 0.070`) and produced self-shadow acne on lit middle-range surfaces with
  **Consistent shadow detail** on (noisy/web-like patterns that flickered in motion).
  `update_shadow_bias_scales` now keeps the game's 1024-map world bias: slice 0 slope is
  scaled by `nearPixels/1024` (2.0 at Original) and slice 1 slope is the 1024-reference
  side ratio times `basePixels/1024` (so at Original middle returns to the previous value;
  High/Fast also keep the 1024 world bias instead of scaling with map resolution).
  `[shadow-bias]` logs once per slice; the fixed build shows slice 0 `slope 2.000` and slice
  1 restored. Visual confirmation of the acne fix is pending.
- Middle/far render into the lower-left 1024x1024 sub-rect of their 2048 layers. At the
  sub-rect's upper/right edge the sampler can blend the last rendered texel with the cleared
  neighbour outside the sub-rect (clamp-to-edge is the image edge, not the sub-rect edge);
  cascade fade is expected to cover it, but verify the middle/far outer edge and the
  near/middle crossfade seam.
- The camera-height trigger/hysteresis (point 2) is not implemented yet. A proposed
  magnification-driven near gradient blur and its trigger/transition analysis are in
  [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md).

---

## 5. Review summary

| Direction | Fixes near close-ground? | GPU cost | CPU cost | Risk | Verdict |
|---|---|---:|---:|---|---|
| N1 near-only 2x/4x map or detail map (section 4a: dynamic by camera height) | Directly reduces texel block size; only near, only when camera is low | 4x near fill (2x) when active / 16x (4x); +6-30 MiB | small | shader/per-layer map plumbing, clear cost, transition pop | **Confirmed direction by High A/B; prototype static near-only 2x first, then camera-height trigger** |
| N2 rectangular mode-2 crop (middle/far) | Helps middle/far density, not near | none | few floats + hold | orientation churn if not held | **Low-risk companion** |
| N3 edge-fit sub-texel reconstruction | Smooths silhouette without more texels | 9-16 compares on magnified near pixels | none | foliage/corner artifacts | Research prototype after N1 |
| N4 screen-space contact shadows | Crisp near visible casters | ray-march in mask | none | occlusion/leak, cost | Complement; test if budget allows |
| N5 coverage/MSAA shadow map | ~2x resolution effect | 4x storage/fetches | none | hardware compare limits | Dominated by N1; reject |
| N6 VSM/EVSM/MSM prefiltered visibility | Smooth at any magnification | extra target/pass | none | bleeding, complexity | Fallback only |
| N7 bias/normal-offset branch | Only if acne/patch branch | none | none | look changes if blind | Diagnostic branch only |
| N8 split/detail cascade layout | Could, with extra cascade/draws | extra pass | layout/cull | missing world shadows if splits lowered | Detail map (N1b) preferred |
| N9 perspective/trapezoidal map | Directly | none extra texels | projection/cull rewrite | artifacts/scope | Reject for now |
| N10 temporal accumulation | Averaged resolution | history buffer | reprojection | ghosting | Reject for now |

---

## 6. Recommended measurement and implementation order

1. **Confirm resolution is the cause before writing a renderer path.**
   - At the player's failure spot (camera at its lowest reachable height, ground between Link
     and camera, Outset), compare `raw shadowscale 1` vs `raw shadowscale 2` (High maps, 2x all
     maps). If the block size halves or disappears, the map texel magnification is confirmed;
     if not, go to step 4.
   - Capture `shadowtrace` (`B`/`M`/`V`/`C`) with the camera low and compute the near/middle
     footprint at screen points on the ground using the `M` matrices, camera FOV/aspect and
     scene depth, as in `shadow-far-edge-waves.md` section 3.3. Record the near cascade's
     `cp[0]/cp[5]` texel size, which layer covers the blocky ground, and the screen-space block
     size. This settles near vs middle and avoids building the wrong fix.
2. **Prototype near-only 2x resolution (N1) or the existing High path as the benchmark.**
   - Measure stock-clock `perf_test.py` on Outset; the near pass fill and memory increase must
     be justified against the visual gain.
   - If the near-only 2x map is not enough at the lowest camera height, test a small near detail
     map (N1b) or N3 edge-fit reconstruction; if perf is too high, stop at N1/N2 and document
     the limit.
3. **Add N2 rectangular mode-2 crop with held per-axis extents** as a zero-GPU companion for
   middle/far; verify coverage and resize count during turns, and keep the existing stability
   A/B switch scope (if N2 is added, decide explicitly whether it belongs behind the same
   switch or a separate one; it is not part of `79ad3cd`/`df12cfd` as committed).
4. **If 2x maps do not change the artifact**, run the receiver-side branch:
   - temporary probe/log of the mask's reconstructed normal and normal-offset magnitude on the
     blocky ground; test the offset clamped/disabled and a per-cascade bias probe;
   - check whether block size follows shadow-map texels, scene-depth texels (2x2 gather) or
     mask pixels; then choose N7 or a mask-chain fix instead of map resolution.
5. **Validation checklist:** Outset close-ground view at several heights and pitches; flat and
   sloped ground; Link/tree/bush shadows between camera and Link; near/middle seam; 1x and 2x
   maps; stability option on/off; Consistent shadow detail on/off; TV and GamePad surfaces;
   numeric traces only (no screenshots); stock-clock `perf_test.py` for any GPU/fill change.

## 7. Open questions

- What is the exact camera height (`hd_height`) and near/middle split at the player's failure
  spot? The trace in `verify_next2.log` has `hd_height=60`, `middle~420`; a capture at the
  failure view will pin the magnification.
- Is the blocky shadow the near cascade (`d < middle`) or the middle cascade (`d >= middle`)?
  The model above predicts near for low cameras, but the trace/footprint check decides.
- The player confirmed **High** (2x all maps) helps, so the near-map magnification root cause
  is validated. The open design question is the dynamic near-only implementation in section
  4a: which live camera-height field to trigger on, the thresholds/hysteresis, and whether the
  mixed-resolution array's clear/filter costs are acceptable against a separate near target.
- The near-only 2x fill cost must be measured against High's known ~17-20% cost in the busiest
  views; near-only should be cheaper, but only the console `perf_test.py` run settles it.
