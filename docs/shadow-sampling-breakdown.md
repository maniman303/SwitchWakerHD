# Sun shadows: the animated-caster shimmer

Status: **unresolved**, documented with measurements (2026-12-03). Thin shadows (trees, grass) boil while
the camera's distance to them changes: stable standing still, worst somewhere in the middle distance, gone
again up close, and inside one cascade rather than at a seam. The tree has a **filtered lookup** in the
mask (section 5, B0) as the Picture tab's Shadow filtering setting; the split hold that was tried before
it (section 5, A1) is **removed - it made the boil worse**. This file records what was measured, what was
tried and what remains.

## 1. The pipeline in one page

- **Shadow map**: three D16 depth layers, one per cascade, rendered from the sun, one mip. Cascade 0
  (near) uses the game's `mode 1` light fit; cascades 1/2 the cropped `mode 2`, whose crop origin
  `geometry::quantizeDown` puts on the map's texel grid (only when `mCropEnabled`).
- **Which casters**: cascade 2 draws the model list only; cascades 0 and 1 also draw the grass, trees and
  wood, so the animated foliage is in the near two.
- **Shadow mask**: the G of the 960x540 light buffer (scaled with the internal resolution). A pixel
  gathers the 2x2 scene depth, rebuilds the receiver, its normal and its cascade, **moves the receiver
  along that normal** by `20 * (1 - |N.L|)^9` world units, transforms it into the cascade's map and reads
  it: a **depth-compare array** (`sampler2DArrayShadow`, one layer per cascade; the game's sampler is
  already linear, so the hardware does 2x2 PCF). Two compares weighted 0.8 / 0.2, their uvs dithered by a
  hash of the **screen** uv with the radius `0.01 * uf[19].x` - the game's soft penumbra. The mask is then
  Gaussian-blurred in place, shrunk to 240x135, blurred again and enlarged to **480x270**; lit materials
  read that level.
- **Texel scale**: the world is ~100 units per metre. At Detailed the near pass is 3395 units over
  3584-4096 texels; at 10 m a screen pixel covers about one unit.
- **Two contexts**: the layer keeps one shadow context per surface (TV and GamePad), each with its own
  matrices.

## 2. The behaviour (the player's tests)

| Observation | What it says |
|---|---|
| Only thin silhouettes (trees, grass) boil; broad inanimate shadows do not | The caster matters through the *frequency* of its shadow edge |
| Stable while Link stands, even while the casters sway; **freezing the wind sway** changes nothing | Not the map's animated content, not the sway's interpolation |
| Walking **toward/away** boils it, walking **left/right** does not | The pattern is anchored to the map, not to the screen |
| **Closer** is worse than far, and **very close it stops** | A distance-dependent sampling change |
| It happens **within one cascade**, not at a seam (the player checked) | Not the cascade transition or the fade band |
| The **middle** cascade is at least as bad as the near one | Two mechanisms, or one that is cascade-independent |

## 3. What was measured

A (since removed - see section 6) hook on `agl::shadow::configureProjection` (`0x027C8270`) logged each
cascade's projection per second while walking: the origin in map texels and the clip-per-world-unit scale.
Two details made it work, and both cost an evening to find:

- **Read the arguments before the call.** The decompiled function clobbers `r3`-`r12`; an earlier version
  read them after and wrote a snap into a random object (and logged a "mode" that was a pointer).
- **Key by context *and* mode**: TV and GamePad each have a context, and cascade 0 uses mode 1 while 1/2
  use mode 2.

The result, over 30-pass windows during a walk at the boiling distance:

| Cascade | Origin (texels) | Scale | Verdict |
|---|---|---|---|
| 0 (mode 1) | `-3288.294..-3288.294`, all windows | `0.000291578763..0.000291578763`, **drift 0.0 ppm** | **completely static**: its map is rasterized on the same grid every frame |
| 1/2 (mode 2) | steps by whole texels (`-2412..700`) | `5.17e-05..9.80e-05`, **drift ~0.9-4.3e6 ppm** (up to ~1.9x a second) | **resampled continuously**: the fit's size follows the camera |

So the near cascade's map is *provably* frame-stable (for static casters), while the middle/far maps are
re-rasterized at a changing size as soon as the camera moves. That is the measured split the earlier
"hold the layout" attempt never had: the hold only pins the near band, which was already stable.

## 4. What was tried and ruled out

- **Footprint-filtered lookups** (3 and 5 taps around the tap, along the footprint), **the dither
  removed**, **the normal offset replaced by a receiver-plane depth bias**: all compile and change the
  look, none removed the boil.
- **Linear compare filtering for depth-compare samplers**: the game's sampler is already linear (the log
  says `mag linear`); no-op.
- **The cascade projection's origin snap**: measured unnecessary - the origin does not move (section 3).
- **Holding a normal stage's layout**: pins the near band, which is already stable; it did not help.
- **The anisotropic/grazing-footprint filter** (`rewrite_shadow_aniso`): built on a misreading of the
  tests; removed.
- **Freezing the foliage sway**: answered that the animation is not the cause; removed.
- **Reading the context after the call, or keying only by mode**: instrumentation bugs, not findings.

**Note (2026-12-03): the near/middle *self-shadow* is not this normal offset.** The game applies one
shadow-map polygon offset (`3 / 80`) to all cascades, in *normalized* depth; its world-space reach scales
with the cascade's texel, so a coarse cascade suppresses its self-occlusion while a fine one resolves it.
In the current **Low** the near objects are in cascade 1 (whose world bias is several times the near
pass's), which is why Low's near field is clean besides its 4x map
([shadow-distance-plan.md](shadow-distance-plan.md) 3). The normal-offset discussion below is about the
*shimmer* (a per-pixel position jump) - a separate problem, do not conflate the two.

## 5. The possibilities that remain

### B0. The widened lookup (in the tree, `gfx/area_sample.h`)

The mask's lookup is a screen-space resample of the map, and the game's shape for it is a **binary** one:
two compares (weights 0.8 / 0.2, uv dithered by a static screen-space hash), each a 2x2 hardware
bilinear step. A thin caster - a leaf, a blade of grass - is one or two texels wide in the map, so as the
receiver's sub-texel position changes (walking, turning, the camera's own smoothing) its coverage flips
between full and empty instead of moving a fraction. Two jumps per texel of travel: that is the boil, and
it is on every cascade at once because the mask, not the cascade, is what resamples.

`rewrite_shadow_area` (deko GLSL, `kTransVersion` 6) widens both compares to a box of taps two texels
apart, which with the map's 2x2 bilinear compare is gap-free. Nothing else about the lookup changes - the
uv, the dither, the layer, the compare depth (the game's own 20-unit normal offset, 300x larger than two
texels of surface slope) and the 0.8 / 0.2 blend are the game's, so the shadow's shape and shading are the
game's and only its edge is softer.

It is the Picture tab's **Shadow filtering** setting (`switchShadowFiltering`, default **0 = off**), and
its levels are the performance/quality knob - the value is the compares per axis, and the box they cover
(2 x the taps in texels):

| Value | Taps | Box | Compares a pixel | |
|---|---|---|---|---|
| 0 | - | - | 2 | the game's own lookup (fastest, the default) |
| 1 | 2x2 | 4 texels | 4 | Low: the cheapest filtering |
| 2 | 3x3 | 6 texels | 9 | Medium: one tap wider |
| 3 | 4x4 | 8 texels | 16 | High |
| 4 | 5x5 | 10 texels | 25 | Very high |
| 5 | 6x6 | 12 texels | 36 | Extreme: the softest, the most GPU time |

The cost is paid in every frame that draws sun shadows and rises with the square of the taps; the shadow
edge gets softer with it, which is the point (a wider box is what turns a binary coverage flip into a
ramp). `raw shadowfilter 0-5` switches it live; the mask is a shader variant per value, so the first use of
a level compiles it once (the generated source's comment names the box, e.g. `filtered over 8 x 8 texels`).

The texel is **baked in at translation time** from `render::shadow_map_pixels()` (the array's width, which
follows the Shadow maps and distance factors), because `textureSize` is not something the console's
translation is known to give and a literal cannot be wrong; the shader key includes that width and the
level. The levels are one tap apart (2, 3, 4, 5, 6 taps); the re-spacing on 2026-12-04 changed what a
level means, so the translation cache's version (`kTransVersion` 10) makes the old records stop answering
for it, and the offline DKSH cache simply has no match for the new sources (the console compiles them once).

**Two earlier kernels, both wrong (do not repeat them).** The first was a 5-tap cross at half the pixel's
footprint, the second a 3x3 over a whole footprint; each scaled its taps by `dFdx`/`dFdy` of the shadow uv
and corrected every tap's depth along the receiver plane. Neither changed the picture, and the geometry
says why: where the map is **magnified** (the near cascade, close up) the footprint is *smaller than a
texel*, so every tap landed inside one texel and the filter was the game's own lookup; where it is
**minified** (middle/far) the footprint is many texels, so taps one footprint apart sampled the grid
sparsely - undersampling, which aliases at least as much as the point sample it replaced. A fixed box in
texels is the only shape that smooths both ends. (The footprint-scaled versions also dropped the game's
20-unit normal offset in favour of a slope bias, which risked acne on top; the box keeps the game's.)
### A. The middle and far cascades (map side, measured)

Their fit is resized every frame (section 3), so every texel is re-sampled as the camera moves; where a
texel is about a screen pixel that reads as boiling, and it would look the same for any thin caster.
Candidates, cheapest first:

1. **Hold the split** (a normal stage's layout pinned to 30 / 1000 / 3425 / 14000) - **tried, measured,
   removed** (2026-12-03). It did what it promised on paper (the mode-2 scale drift fell from ~1.9e6 ppm
   to 0.0 in most windows), but on the console it **made the shadows visibly worse**: turning it off
   improved their quality and reduced the boil, and with B0's widened lookup the picture is good. The
   reason is the layout itself - holding `middle` at 1000 and `far` at 3425 (and then scaling by the
   distance mode) spreads the fixed map over a much larger slice than the game's own camera-following
   layout, so every texel covers more world: coarser shadows, more shimmer, not less. **Do not re-add it
   as a stabilisation**: a *bigger* cascade is the opposite of what thin shadows need. If the fit's size
   is ever quantised (item 2), quantise it around the game's own layout, never widen it.
2. **Quantise the fit's size** instead (round the cropped radius up to a coarse step), so the scale changes
   in rare steps rather than every frame; keeps HD's camera-following splits. **Worked out and implemented in
   [docs/shadow-middle-pass-plan.md](shadow-middle-pass-plan.md)**: the mode-2 crop's side is
   `mWorkspace.mDiameter`, the camera frustum slice's largest corner-to-corner distance (the far plane's
   diagonal), recomputed every shadow pass from the camera's band; the port holds it per context with a
   windowed peak on a ladder, never below what the slice needs, and (the default, `tight`) holds the slice's
   *footprint* instead of its diagonal - about a third more texels for the middle/actor maps
   (`gfx/shadow_fit.h`, hook `027C8270`, the Dev row's `off|quantize|tight`, startup default `quantize`), and only
   while Shadow filtering is on (any level but 0). Cascade 0 stays mode 1 and is not touched.
3. **Fixed cascade regions** (BlueWake's own approach: 1,250 / 5,000 / 20,000 units with a fixed spread,
   moved by whole texels). The most radical and the most stable; loses HD's adaptive fit.
4. **Whole-texel stepping of the crop origin** is already the game's behaviour (mode 2), so the remaining
   error there is the *size*, not the origin.

### B. The near cascade (receiver side)

Its map is stable, so the change must be in what the mask *asks* of the map - the rebuilt receiver. In the
order the evidence points:

1. **The normal offset on non-planar ground.** The lookup moves up to 20 units along a normal the mask
   rebuilds per pixel from a 2x2 depth gather; that is sound on a plane and jumps on a bump. HD does
   exactly this (BlueWake measured `20 x (1 - |N.L|)^9`, no receiver slope term), but HD ran at 854x480
   with a matching depth buffer, while the port rebuilds the normal at the internal resolution, where the
   same stencil covers a smaller world step and the normal is rougher. BlueWake needed a **slope term**
   (10-20 texels of bias that grows as the surface turns away from the sun) for exactly that reason. A
   *slope-scaled depth bias added to HD's normal offset* (not replacing it) is the first thing to try.
2. **The receiver's world position from the depth.** BlueWake's #491: rebuilding the position as if the
   far plane were infinite put an island 8,000 units ahead *hundreds of units* too far and made it "shade
   itself in blocks"; the fix passes the camera's **finite far plane**. A distance-dependent position
   error looks precisely like "worse at mid distance, gone up close", so the mask's
   near/scale/far inputs and the depth texture's scale are worth checking against the camera's projection.
3. **A wider normal stencil.** If 1 is the cause but a slope term is not enough, the normal itself could be
   rebuilt from a 4x4 depth neighbourhood (the port's `GatherRays` fix already rewrites the rays that feed
   it).
4. **The 60 fps interpolation** is not involved in the reported tests (the game ran at the 30 fps mode).
5. **The mask chain's blur** is HD's own (`44B3AB00`, taps 0/+-1.3636, 5/17 and 6/17), and HD mixes a
   quarter-size blurred copy back in by a weight that includes a **near-camera** term (`60-70`); if the
   port's mix weight or the chain's sizes differ, the sharp map's texels show through where HD would blur
   them. Worth comparing the chain's targets against HD's description (section 7).

## 6. How to measure again

- `agl::shadow::configureProjection` (`0x027C8270`): read the arguments **before** calling the original;
  `r3` is the `ShadowContext` (verified by dumping it: bounds at `0x374`, planes at `0x420`,
  `mCropEnabled` at `0x5A0`, size `0x5B4`), `r4` is `&context->mView` (`ctx + 0x304`), `r5` the mode.
  `mCroppedProjection` is at `+0x284`; its x translation (row 0 col 3) at `+0x290`, y at `+0x2A0`; its
  x scale (row 0 col 0) at `+0x284`. A texel is `2 / mapPixels` in clip units; the port's map width is
  `1024 * ShadowMaps * distanceFactor` (see `gfx/deko/surfaces.cpp`).
- The capture (both sticks) writes a frame's light buffer and shadow maps to `captures/<frame>/`; two
  consecutive frames diffed on the CPU separate a map-side change from a mask-side one.
- `docs/HD_SUN_SHADOW_MAP.md` and `docs/status/WWHD_SKY_AND_LIGHT_2026-10-30.md` in BlueWake record HD's
  bias, the terrain mix and their own fixes.

### The log lines that carry the evidence

- `[shadow-distance] <mode> split: near ..., middle A -> B, far ..., depth ...` - once per mode change; a
  **distance** mode only. `A` is the game's own `middle` (it drifts with the camera's boom, e.g.
  420..1500) and `B` the layout the cascades actually use (3425 on Detailed).
- `[shadow-distance] <mode> fade: near ..., far ...` - the fade ranges that go with the splits, once per
  mode change.
- `[render] shadow filtering N (...)` - the Picture tab's Shadow filtering changing, one line per change.

The measurements in section 3 came from a temporary hook on `configureProjection` that logged, per context
and cascade, the projection origin in texels and its scale with the drift over 30 passes (`0.0 ppm` = the
fit kept its size, so the map was not re-sampled; ~1.9e6 ppm on cascades 1/2 while walking before the split
hold). That hook, its `[shadow-grid]` lines and their `[dev] WWHD_SHADOW_GRID` switch are **removed** with
the rest of this investigation's diagnostics (2026-12-03) - the recipe above is what it took to reproduce
them, and the numbers are in section 3.

## 7. What BlueWake's HD-look port knows (`D:\Programowanie\Switch\bluewake`)

- **Cascade regions move by whole texels**: "Each moves by whole texels so its edges don't crawl"
  (`docs/HD_SUN_SHADOW_MAP.md`). Their regions are also **fixed in size** (1,250 / 5,000 / 20,000 units,
  each four times the one before), i.e. no per-frame resize.
- **HD's bias**, measured: "the lookup moved 20 x (1 - |N.L|)^9 along the normal, no receiver slope term,
  the casters' depth biased when drawn (constant 3, slope 80)". The port's mask has exactly that, so it is
  not missing HD's scheme.
- **HD's cascades follow the camera**, including the camera's **shake** (`runtime/host/src/hd_look.c`,
  `hd_cascade_splits`), so a frozen split is not HD's own design - but a fixed *size* with a snapped
  origin is.
- **HD's terrain mix**: a quarter-size copy of the map shadow times `10 x (1 - |N.L|)^9`, blurred with taps
  0 and +-1.3636 (weights 5/17, 6/17 - the port's `44B3AB00`), mixed by
  `w = clamp(blur fade + blurred graze + near-camera 60-70)`, `shade = 0.5 * (2s)^e`,
  `e = mix(4 -> 2 from 545 over 200, 1, w)`.
- **Their #491** ("shadows no longer flicker when a hit shakes the camera", "rock walls show no vertical
  stripes moving with the camera", "sailing toward an island: no dark blocks from the waterline up") was
  fixed by the finite-far-plane reconstruction, a receiver slope term for their rough depth normals, and a
  caster-side slope bias.

## Appendix: addresses

| Item | Address / offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `agl::CascadeShadow::updateCascadeRanges` (split array) | `0x027987BC` |
| `uploadShadowEnvironment` (fades) | `0x027FB678` |
| `agl::shadow::configureProjection` | `0x027C8270` |
| `ShadowContext::mCroppedProjection` (x at +0x290, y at +0x2A0, scale at +0x284) | `+0x284` |
| `sLayerShadowDefaultDepth` / `StageDepth` | `0x101F89A4` / `0x101F89A8` |