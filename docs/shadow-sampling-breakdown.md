# Sun shadows: the animated-caster shimmer

> **Historical document (2026-12-22).** All Shadow details modes (Continuous / Continuous+ /
> Detailed), Shadow filtering, Shadow fit and Shadow passes described here were removed; the
> current system is Default-only plus the Picture tab's Shadow maps option. See
> [shadow-system.md](shadow-system.md) for the current reference. Headers/tests such as
> `shadow_distance.h` and `shadow_fit.h` referenced below no longer exist.


Status: **original 2026-12-03 investigation, updated through 2026-12-22**. Early sections 1-7 record
the original measurements/experiments. Section 5 B0 is now the full record of the current v2
overlapping-tap Shadow filtering lookup (levels 1-5, implementation and verification); section 8 is
the original Wii U shadow code review and Switch/recomp/deko3d interaction. Current far-edge artifact
evidence, trace capture and remaining follow-ups are in
[shadow-far-edge-waves.md](shadow-far-edge-waves.md); the crop/host-grid and deadband follow-up is in
[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) section 8.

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

The port's lookup is `rewrite_shadow_area` (deko GLSL, `kTransVersion` 12) using the Picture tab's
**Shadow filtering** setting (`switchShadowFiltering`, default **0 = off**). Level 0 leaves the mask source
untouched (the game's own two compares). The original-code review is section 8 below; the v2 design was
planned and reviewed before coding and its consolidated record follows here.

Important correction from the source review: **bilinear shadow PCF is a triangle kernel of radius 1 host
texel**, so overlapping taps must be spaced **<= 1 host texel**, not 2. The v2 helper (`rewrite_shadow_area`)
measures the receiver pixel's shadow-UV footprint from `dFdx/dFdy` of the **undithered** base UV
(`R127i.z/w`), clamped to `taps + 1` host texels, then:

- uses the game's single 2x2 compare when `sigmaMajor <= 2` host texels (near shadows stay sharp);
- otherwise sets support width `W1 = 2 + strength * (sigmaMajor - 2)` host texels (continuous at 2) and
  averages `taps` fixed centers along the major footprint eigenvector, spaced
  `d1 = clamp((W1 - 2) / (taps - 1), 0, 1)` host texels. With `d1 <= 1`, the radius-1 bilinear PCF
  triangles overlap; total support is `(taps - 1) d1 + 2`, capped at `taps + 1` texels when `d1 = 1`;
- when `sigmaMinor > 2`, repeats that line on `minorTaps` rows along the perpendicular eigenvector with
  `W2 = 2 + strength * (sigmaMinor - 2)` and `d2 = clamp((W2 - 2) / (minorTaps - 1), 0, 1)`. At
  `sigmaMinor = 2+` the row spacing is ~0 so the rows collapse onto the line kernel (no transition pop).

| Value | Taps (major) | Minor rows | Strength | Max line support |
|---|---:|---:|---:|---:|
| 0 | - | - | - | the game's own lookup, untouched (fastest, the default) |
| 1 (Low) | 8 | 2 | 1.00 | 9 host texels |
| 2 (Medium) | 12 | 2 | 1.25 | 13 host texels |
| 3 (High) | 16 | 2 | 1.50 | 17 host texels |
| 4 (Very high) | 20 | 3 | 1.75 | 21 host texels |
| 5 (Extreme) | 24 | 3 | 2.00 | 25 host texels |

At the traced bad angle (`smax = 4.21`), level 1 uses 8 overlapping taps across 4.21 host texels
(spacing 0.316), level 3 across 5.315 texels (strength 1.5), and level 5 across 6.42 texels; higher levels
now visibly widen the kernel instead of doing nothing. Near pixels still use one compare. Extremely wide
footprints beyond `taps + 1` (and minor beyond `minorTaps + 1`) are the documented residual for the later
LOD/prefilter fallback (B); do not add sparse/unbounded taps.

Nothing else about the lookup changes: the dithered `p.xy`, layer, compare depth (the game's own 20-unit
normal offset) and the 0.8 / 0.2 blend are the game's, so the shadow's shape and shading stay the game's.
The helper receives the base UV separately because the dithered `p.xy` must not drive derivatives.

`raw shadowfilter 0-5` switches the level live; the mask is a shader variant per value, so the first use of
a level compiles it once. The texel is **baked in at translation time** from `render::shadow_map_pixels()`
(the array's width, which follows the Shadow maps and distance factors), because `textureSize` is not
something the console's translation is known to give and a literal cannot be wrong; the shader key includes
that width and the level. A change to the generated kernel bumps `kTransVersion` (now 12) so old
translation-cache records cannot answer for the new source, and the offline DKSH cache has no match for the
new source (the console compiles it once).

**v2 implementation record (2026-12-22).** Files: `runtime/src/gfx/area_sample.h` (config/plan/helper),
`runtime/src/gfx/deko/shaders_dk.cpp` (config use, `kTransVersion` 12, `[shadow-filter]` log),
`runtime/src/gfx/renderer.{h,cpp}`, `runtime/src/platform/settings_switch.h`,
`runtime/src/platform/overlay_switch.cpp` (comments/log text), and `runtime/tools/area_sample_test.cpp`.
Host checks passed (`area_sample: ok`, `shadow_fit: ok`). Real mask rewrites at 4608 map for levels 1..5
(2 calls each): sizes 21999/22000/22000/22000/22000 bytes, hashes
`5d18bb6ae137e01d` / `9b71402758807c3d` / `ff879b117a499bcf` / `6d1753636b042bf9` / `7e0d172f853f5751`.
All five compiled through the pinned offline path (`build/dksh_cache-pinned/dksh_cache.exe build`):
`compiled 1 / 1; failed: 0 in glsl_to_deko, 0 in uam`, read-back OK (uam 47/59/69/140/269 ms).
Native pinned-toolchain NRO built (`built build\switch-dk\wwhd.nro`, 65,280,688 bytes, SHA-256
`14B964BE7EE63D7D43F0B8430B00FC7F6BE8C031C43D5D4EF67D70D9D92F8749`) and deployed to the console on
2026-12-22; live visual/perf verification was still pending when this record was written. The earlier v2
review had no design changes after review (see the former standalone plan; this section is its
consolidated record).

**Earlier history (replaced).** The first v1 footprint filter (also 2026-12-22) spaced taps 2 host texels
apart and used `n = ceil(smax / 2)` with level caps 12..32; the review found the 2-texel spacing gap and
that at `smax = 4.21` every level selected `n = 3` (level 3 == level 1). The earlier fixed box
(`kTransVersion` 10) also used 2-host-texel spacing with a `taps x taps` grid (level 1..5 = 2..6 taps a
side, 4..12 host-texel boxes, 4/9/16/25/36 compares per compare), which blurred near shadows globally and
under-covered grazing footprints (measured 4.21 host texels per mask pixel at the bad angle vs 2.19 at the
good angle, `docs/shadow-far-edge-waves.md` 3.3).

**Two earlier kernels, both wrong (do not repeat them).** The first was a 5-tap cross at half the pixel's
footprint, the second a 3x3 over a whole footprint; each scaled its taps by `dFdx`/`dFdy` of the shadow uv
and corrected every tap's depth along the receiver plane. Neither changed the picture, and the geometry
says why: where the map is **magnified** (the near cascade, close up) the footprint is *smaller than a
texel*, so every tap landed inside one texel and the filter was the game's own lookup; where it is
**minified** (middle/far) the footprint is many texels, so taps one footprint apart sampled the grid
sparsely - undersampling, which aliases at least as much as the point sample it replaced. A fixed box in
texels is a compromise for both ends, which shifted the problem; the footprint-aware kernel above uses
overlapping taps spaced <= 1 host texel (v2) and only extends/rotates the support to match each pixel's
actual footprint. (The footprint-scaled versions also dropped the game's 20-unit normal offset in favour
of a slope bias, which risked acne on top; the box and the current footprint-aware filter keep the game's.)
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

## 8. Original-code review and Switch/recomp/deko3d interaction (2026-12-22)

This section preserves the source review that preceded the v2 overlapping shadow filter (section 5 B0).
It is read-only analysis of decomp/ and the port; no submodule was edited.

### 8.1 Summary of findings

1. **The original game is not doing anything like a modern filtered shadow map.** It renders a 1024x1024
   D16 (or D24S8) depth array, then a 960x540 screen-space mask pass does two **hardware depth-compare
   PCF lookups** (weights 0.8 / 0.2) at screen-hash-dithered UVs, and the mask is blurred by a tiny
   screen-space Gaussian plus a half-resolution mip blur before materials sample it. The low-res map and
   the PCF/dither/blur are tuned together for that layout.
2. **The Switch port changes the sampling regime, not just the resolution.** In Continuous+ the same
   guest code renders the shadow map at 4608x4608 host pixels (4.5x) while the guest projection/crop and
   mask stay in guest coordinates. A mask pixel that covered roughly one shadow texel at Default (1024
   map) covers **4.21 host texels/pixel** at the captured bad angle in Continuous+. Hardware 2x2 compare
   is a magnification-style PCF kernel and there is no mip chain/anisotropic filtering on the compare
   sampler. That is the minification-aliasing regime the user sees as waves/bumps at grazing angles.
3. **The first anisotropic filter was active, not silently dropped.** Live log from the diagnostic build:
   `[shadow-filter] sun mask: level 3 max 20 taps, 2 calls rewritten, 19538 -> 22157 bytes,
   GLSL 4cc02f16ae617e1b` (the expected rewritten hash for level 3). The generated GLSL matches the
   offline rewrite. The problem is the generated kernel and the level semantics, not the call path.
4. **The previous filter's 2-host-texel tap spacing is mathematically wrong for bilinear shadow PCF.**
   Standard hardware depth-compare with linear filtering returns the bilinear interpolation of four
   binary comparisons: its effective reconstruction kernel is a **triangle of radius 1 texel** (only one
   texel has weight 1 at a texel center, two neighbors weight 0.5 at the midpoint, zero at the next texel
   center). Taps at spacing 2 texels do not tile a box; they are disjoint/nearly-touching triangles. At a
   texel-aligned receiver phase, a 3-tap line at -2/0/+2 texels gives weight 1/3 to every other texel and
   **zero** to the texels between. Taps need spacing **<= 1 host texel** for a constant, gap-free
   partition-of-unity filter. This affected both the old fixed box and the new footprint filter.
5. **All levels 1..5 chose the same kernel at the captured failure footprint.** With
   `n = ceil(smax / 2)` and `smax = 4.21`, every level gives `n = 3`; the level cap only changes pixels
   with footprint above 2*cap. So changing `Shadow filtering` 1 -> 3 at the moderate bad angle has
   **exactly no effect** by construction, matching the player's report. Levels need to affect blur
   strength/width continuously, not only truncate extreme footprints.
6. **The original code's own correctness limits are real.** The original mask's two compares are
   screen-hash dithered in *normalized shadow UV*, and the mask is blurred only in screen space. That works
   for a 1024 map where a pixel footprint is ~1 texel; at 4.5x host resolution the same UV dither stays the
   same in screen space, but each sample now sees much higher-frequency shadow-map detail. The original
   code has no shadow-map LOD/mip/prefilter path to fall back on (see section 4, `filterDepthTexture`).
7. **Open value that must not be guessed:** the actual retail value of
   `ShadowPrePass::mNoiseWidth` / mask uniform `uf_remappedPS[19].x` (the dither amplitude) and the actual
   `mUse16Unorm` runtime value were not found in the decompiled source; see section 6. Prior notes saying
   "about 1% of the map" are an assumption from the `0.01` constant in the shader, not a measured runtime
   value. Confirm before tuning dither-related fixes.

### 8.2 Original pipeline, from decompiled sources

All paths below are in `decomp/wwhd_src/` (read-only submodule).

#### 8.2.1 HD shadow layer and cascades

- `hd/hd_layer_shadow.cpp`:
  - `constructLayerShadow` / `initializeLayerShadow` create the HD shadow layer:
    - `mCascadeCount = 3`, `mResolution = {1024, 1024}`, `mDistance = 80`, `mFadeDistance = 3`,
      `mBlend = 0.45`.
    - Initial `mCascadeDistances = {1400, 1600, 3900, 4100}` (near, nearEnd, far, depth) and
      `mCascadeScales = {0.5, 2, 4, 2}`; `mBiasParameters = {1.25, 1.75, 0.001, 0.0001}`,
      `mDepthBias = -0.2`. Actual per-stage values come from the game's `sLayerShadowTuning` data and the
      camera height/frustum in `calculateShadowRanges`.
  - Shadow-map pass:
    - `drawShadowPass` (`02736C10`):
      - pass 2 builds three cascade matrices from the view/projection and the game's `mSurface.mpViews`,
        configures the renderer (`configureShadowVolume`), sets the light direction.
      - pass 0 calculates ranges, writes `layer->mSurface.mpDistances` and per-view `mMode`, calls
        `updateShadowSurface` (which recomputes the cropped projections), `prepareShadowSurface`,
        `finalizeShadowSurface`, copies matrices/distances and **fade parameters** into the environment,
        applies the shadow depth-bias state, and draws the shadow surface.
    - `drawShadowCascade` (`02737D54`) renders caster lists per cascade: every cascade draws the model
      list; cascades 0/1 (or `sLayerShadowDrawExtraCascades`) also draw world/extra/opaque/translucent/
      effect/last lists. **Cascade 2 is models-only in the normal path** (explains far foliage/actor
      shadow pop-in).
  - Depth-bias state around the shadow surface: `setShadowDepthBias(layer->mFadeDistance)` and
    `setShadowDepthSlope(layer->mDistance)`, then `resetShadowDepthBias`; the shadow map draw uses these
    (caster-side polygon/depth offset), not a receiver-side constant offset.

#### 8.2.2 ShadowMap: depth texture, compare sampler, filtering

- `include/agl/ShadowMap.h` and `agl/ShadowMap.cpp`:
  - `mWidth/mHeight` default 512 in `ShadowMap::create`, but `hdLayerShadow` calls `setShadowResolution`
    with 1024x1024; `setExtent` aligns to 8 (`(width+7)&~7`).
  - `ShadowMap::allocateDepthTexture`:
    - `format = mUse16Unorm ? ShadowDepthFormat_D16 : ShadowDepthFormat_D24S8` (constants in
      `ShadowMap.h`; `mUse16Unorm` default 0 in the generic `ShadowMap::create`).
    - Allocates a 2D-array (or 2D when one layer) named `shadow_map_depth` through
      `DynamicTextureCache`, one mip, optional HiZ buffer, depth-surface binding.
    - **Observed on the port:** `is_shadow_map` in `runtime/src/gfx/deko/surfaces.cpp` detects
      `format == 5`, which `formats.cpp` maps as depth `Z16` (`DkImageFormat_Z16`). So the live console
      shadow map is 16-bit depth, D16. The decompiled constructor default of `mUse16Unorm = 0` is
      overridden by the game's parameter data or the surface actually reports HWFMT_16; mark format choice
      as observed-live, not explained by the constructor alone.
  - `ShadowMap::configure`:
    - sets `mDepthSampler`: `modes[3]=6, modes[4]=6, modes[5]=6`, `tail=3` (compare function/enable),
      border color from `sShadowClearColor`; `mCurrentTexture = &mDepthSampler`.
    - This is the sampler the mask's `sampler2DArrayShadow textureUnitPS1` uses (or its filter sampler
      if filtering were active).
  - `ShadowMap::finishLayer` invalidates `mDepth`, expands the depth buffer with
    `GX2ExpandDepthBuffer` if HiZ enabled, invalidates `mDepthSampler` and selects it as current.
  - `agl/ShadowFilter.cpp` `ShadowMap::filterDepthTexture` (`02796F74`):
    - Allocates a `ShadowFilterFormat` (0x26) color texture, copies/filters each layer with a
      `cShader_vsm` shader and horizontal/vertical blur into `mFilterTexture`.
    - **No callers found anywhere in `decomp/wwhd_src`** (only `ShadowMap.h` declaration, definition, and
      release/destructor references to `mFilterTexture`). It appears to be dead/unused in this build (or
      invoked through data/vtable not present in the decompiled code). Therefore the mask normally reads
      the raw depth map with hardware compare; there is no ready-made prefiltered shadow-map path to
      re-enable.
    - This matters for any future LOD/prefilter design: `ShadowFilter.cpp`'s old VSM/color-filter path
      should not be assumed to be wired into the live pipeline.

#### 8.2.3 Projections: mode 0 fit, mode 1 near, mode 2 cropped

- `agl/ShadowProjectionFit.cpp` `fitProjection` (`027C7598`): fits an orthographic light projection
  around the workspace bounds for mode 0; includes slope-aware near/far fitting and complex matrix work.
- `agl/ShadowProjection.cpp` `configureProjection` (`027C8270`):
  - Copies `context->mProjection`, optionally combines the fit projection when `mode == 0`.
  - Computes workspace bounds through `aglShadowProjectWorkspace`.
  - **Mode 2 with `mCropEnabled`:**
    - takes `radius = context->mWorkspace.mDiameter * 0.5`;
    - builds a **square crop** centered on the projected bounds center, side `mWorkspace.mDiameter`;
    - computes `mCropOriginX/Y` and `mCropSpanX/Y` from original bounds vs new crop;
    - builds a correction matrix: `scaleX = 2/width`, `scaleY = 2/height`, `scaleZ = 2/depth`,
      `translateX = -(upper+lower)/width`, etc.;
    - snaps the crop translation with
      `geometry::quantizeDown(translateX, dimensions->mWidth / 2)` and the same for Y.
  - `mode == 0` / non-crop paths do not quantize; mode 1 (cascade 0) has no square crop.
- `agl/GeometryMath.cpp` `quantizeDown(value, subdivisions)`:
  - `floor(value * subdivisions) / subdivisions` (with negative-value truncation correction). With the
    game's `dimensions->mWidth = 1024`, one snap step is `2/1024` in clip space = one guest map texel.
  - **Port change:** `runtime/src/interp_fx.cpp` `hook_027C8270` temporarily substitutes
    `dimensions->mWidth/Height = render::shadow_map_pixels()` (host map width) around the original call,
    so mode-2 origin snaps to whole **host** texels; at 1024 (Default) it is a no-op. It also temporarily
    replaces `context->mWorkspace.mDiameter` with the held/tight crop side from
    `runtime/src/gfx/shadow_fit.h` when Shadow filtering is on (and for Continuous's merged cascade),
    then restores the game's value after the call. `shadow_fit_tight_side` projects the 8 workspace
    corners through the light transform and projection and uses `max(extentX,extentY) * 1.06`.
  - This is consistent with the original code's use of `mDiameter` as a world-space crop side, and with
    the trace: crop side held (10623.71 at Continuous+ cascade 1), x/y scale constant
    (`cp[0]=cp[5]=0.00018826 = 2/10623.71`), translation stepping in host texels.
- `agl/ShadowView.cpp` `CameraView::rebuildVolume/setPerspective/setView`: builds camera-frustum slice
  corners/bounds used by workspace projection. `ShadowViewport.cpp` `ShadowMap::prepareLayer`:
  clears/sets viewport/scissor with the 1-texel scissor margin and the depth surface's first slice.
- `agl/ShadowBoundsCollection.cpp` `collectProjectedBounds` (`027C9AFC`): builds combined bounds from
  first/second bounds, calls `configureProjection(context, &mView, mode, dimensions, limits)`, and
  composes `mSecondProjection` from `mCroppedProjection` and `mTransform` plus a clip-to-texture transform.
  Note the port's `hook_027C9AFC` is a pass-through (the function is not in the hook list; the trace
  records `configureProjection` from inside `027C8270`).

#### 8.2.4 Shadow mask/prepass (the 960x540 pass)

The 2112-byte pixel shader (`PS 44D3BF00` in the port trace, hash `239a8daca05e5fd9` after gather-rays
rewrite) is AGL's **ShadowPrePass** primary shader, not an HD-layer-only shader:

- `include/agl/ShadowPrePass.h`, `agl/ShadowPrePassConstruction.cpp`:
  - parameters and defaults: `mEnabled=1`, `mLinearOutput=1`, `mResolution=0`, `mBlurType=0`,
    `mBlurWidth=0`, `mBlurRepeat=1`, `mNoiseWidth=0.0`, `mEdgeCutoff=0`, `mEdgeThreshold=0.5`,
    `mEdgeRange=0.1`, `mStaticDepth=0`, `mDecalAo=0`, `mFarFade=0`, `mFarFadeStart=100`,
    `mFarFadeEnd=1000`, `mGenerateNormals=0`, `mDepthToNormalBlur=0`, `mNormalShadowRatio=0`,
    `mNormalShadowMultiplier=1`, `mMipBlur=0`, `mMipBlurReduce=0`, `mMipBlurWidth=0`,
    `mMipBlurRepeat=1`, `mCombineSsao=0`, `mSsaoDirectDraw=0`.
  - Actual game values are set by data/code outside the found decompiled setters (the strings are in the
    parameter tree but no direct writer to these fields appears in the decompiled sources; section 6).
- `agl/ShadowFrameSetup.cpp` / `ShadowPrePass.cpp` / `ShadowRenderPass.cpp`:
  - `ensureOutput` receives the output (light-buffer) dimensions, applies `mResolutionScale` (set 1.0)
    and for `mResolution == 1/2` halves/quarters dimensions. The live port log shows the mask pass target
    is **960x540** (the game's light-buffer/mask grid).
  - `prepareFrame` allocates `shadow_prepass_light_buffer` (format 10, or 29 when some params are on) and
    an alternate/temp buffer, plus half-size mip targets/buffers when `mMipBlur != 0`; `mConfigurationVector`
    stores `1/width, 1/height`.
  - `primary` shader (the mask) is bound to the depth sampler, normal sampler, optional decal/extra
    samplers; `buffer0` receives view/projection/transforms/vectors/near/depth ratios/noise/fades/colors,
    buffer1 gets configuration + second noise, buffer2 edge low/high.
  - `ShadowRenderPass::render`:
    - runs the primary mask into the light buffer;
    - if `mBlurType != 0`: for `mBlurWidth < 6` runs a separable blur with repeated horizontal + vertical
      passes (`drawShadowBlurredSampler`, 1.36-texel 3-tap Gaussian in the port's area_sample notes); for
      width >= 6 a paired shader path;
    - combines with SSAO if configured (`mCombineSsao`/`mEdgeCutoff`);
    - if `mMipBlur != 0`: `applyMipBlur` (`ShadowMipPass.cpp`) copies/scales to half or quarter size,
      blurs, and optionally upsamples back to the primary level. This is the "shrink to 240x135, blur,
      enlarge to 480x270" chain described in the port notes, and it is the level materials sample.
  - The **noise/dither** is not a separate postprocess; it is baked into the mask's two shadow compare UVs
    with a per-screen-pixel hash. The mask's screen-space blur is the only averaging of that noise.

#### 8.2.5 Decompiled mask shader semantics (`build/mask_gl/239a8daca05e5fd9_ps.glsl`)

`239a8daca05e5fd9_ps.glsl` is the exact post-gather-rays-rewrite source (hash matches its filename). The
port's `Fix::GatherRays` rewrite adds `wwhdGatherRay`; `rewrite_shadow_area` runs after it.

- Inputs: `textureUnitPS0` = scene depth gathered 2x2 (`textureGather(textureUnitPS0, 0.0001+passParameterSem3.xy)`
  at line 81), `textureUnitPS1` = `sampler2DArrayShadow` shadow maps, varyings `passParameterSem0..3`.
- Uniforms: `uf_remappedPS[20]` (each `ivec4` holding float bits), plus `uf_tex0Scale` (added by the
  port's gather-rays rewrite to support upscaled depth buffers).
- Reconstructs view-space receiver position and normal from the gathered depths, the pixel's own view ray
  (`R0` = `passParameterSem0`), and the two offset rays `R1`/`R2` (`passParameterSem1/2`). The port's
  `rewrite_gather_rays` divides the ray offsets by `uf_tex0Scale` when the depth buffer is upscaled
  relative to the console; at internal resolution 1.0 `uf_tex0Scale == (1,1)` and the helper returns the
  rays unchanged.
- Cascade selection: compares positive view depth (`-R2i.z`) against three thresholds from
  `uf_remappedPS[1..3].x` (the three cascade distances, in no fixed slot order — only their
  count is used), counts passed thresholds in `R0i.w` (0..3), and branches to one of three 4x4
  shadow matrices (`uf[6..9]`, `uf[10..13]`, `uf[14..17]`): count 0 -> matrix A, count 1 -> matrix B,
  count >= 2 -> matrix C. The branch is per pixel and hard (no per-pixel crossfade in this pass).
- Normal offset: `dot(normal, uf[4].xyz)` -> `1 - |N.L|` (lines 190-208) -> raise to exponent `uf[5].x`
  -> multiply by 20 in `PV0ix` (line 210) -> move the receiver along the normal (`R0i.x/y/z = PV0ix *
  normal + base`, lines 212-214). `R2i.w` retains `(1-|N.L|)^exp`, later written to the mask's B channel
  scaled by `uf[5].y` (line 405).
- Shadow lookup:
  - base shadow UV = `R127i.z = R1i.x / R0i.z`, `R127i.w = R1i.y / R0i.z` (lines 344-349), where
    `R1i` is the projected receiver point and `R0i.z` is w.
  - depth compare reference = `R127i.y = R1i.z / R0i.z`, clamped (`clampFI32`), copied to `R3i.w/R0i.w`.
  - dither (lines 329-392): a screen-space pseudo-random hash derived from `R3i.xy` (initial
    `passParameterSem3.xy`) through `sin`/`fract` and large frequencies, giving per-pixel `[-1,1]` values;
    offsets are `0.01 * uf_remappedPS[19].x * dither` in shadow UV. Compare 1 (`R3i.x/y`) uses
    `(base_u + offA, base_v + offB)`; compare 2 (`R0i.x/y`) uses
    `(base_u + 1.5*offB, base_v + 1.5*offA)`. The layer is `roundEven(R0i.w)` (the selected cascade layer
    from earlier logic); the depth reference is copied to both.
  - the two `texture(textureUnitPS1, vec4(...))` hardware compare calls (lines 395-396) are the only
    shadow-map reads; the mask output blends `0.8 * sample1 + 0.2 * sample2` plus a far-fade term
    (`uf[18].x/.z` and `-R2i.z`, lines 356-361 and 400-405).
  - Output `passPixelColor0 = vec4(R4i.x, R4i.y, R4i.z, R4i.x)`:
    - `R4i.x = 1.0` in this compiled variant (red channel, AO/constant as compiled),
    - `R4i.y` = weighted shadow compare + far fade (green shadow channel),
    - `R4i.z = uf[5].y * R2i.w` = normal-based softness (blue channel),
    - `R4i.x` again as alpha.
- The **game's dither** is therefore not a small antialias jitter: it is the game's penumbra noise. Its
  amplitude in screen pixels is `0.01 * uf[19].x / (d(shadow UV)/d(screen pixel))`. Since `dUV/dpixel`
  is approximately the pixel footprint divided by map width, and `smax` at the traced bad view is 4.21
  host texels at 4608, `dUV/dpixel ≈ 4.21/4608 = 0.000914`; with `uf[19].x ≈ 1` the dither radius would
  be about 11 mask pixels, which must be checked against the real uniform value before reasoning from it.
  The `0.01` is explicit in the shader; `uf[19].x` is not yet measured.

#### 8.2.6 Original shadow code review: correctness and limitations

- **No mip/LOD/anisotropic filtering for the compare sampler.** The shadow depth texture has one mip, and
  the GX2 sampler compare mode is linear PCF only. At magnification (or near 1:1) this is fine; when the
  receiver footprint exceeds a few texels, hardware compare point-samples a minified map.
- **Fixed 1024 map and screen-space dither/blur were tuned together.** On the console a mask pixel's
  world size and the 1024 map's texel size keep the typical grazing footprint near ~1 texel; the
  two-compare dither and the small screen-space Gaussian approximate a soft edge. The code contains no
  scale-independent penetration/blur; it assumes the guest map resolution and the guest canvas resolution.
- **Cascade 2 is models-only** in `drawShadowCascade`; world shadows vanish at the far fade unless the
  game enables `sLayerShadowDrawExtraCascades` (port doesn't). This is an original-code pop-in source at
  far distances, separate from the mask sampling aliasing.
- **`filterDepthTexture` is unreferenced** in the decompiled code; do not assume a VSM/prefilter path
  exists. `mMipBlur`/`mBlurType` on ShadowPrePass blur the light buffer, not the shadow depth map.
- **Hard per-pixel cascade selection** in the mask shader at the three thresholds: no blend between
  cascade matrices inside the mask. Any split-layout change (port's Continuous/Continuous+) changes
  which map is chosen and can expose map-density/bias differences at thresholds; the port's Continuous
  modes remove the near/middle seam by merging bands, leaving only the far/model seam.
- **Mode-2 crop origin quantization** is only one guest texel when the guest `dimensions` match the map
  width (1024); the port fixes this for host-scaled maps via `hook_027C8270`. Without it a 4.5x map
  snaps in fractional host texels and the shadow grid re-phases while walking (already documented in
  `[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) section 8`; the fix is in the tree and trace showed it working).
- **The `mWorkspace.mDiameter` crop side** is the camera-frustum slice diagonal/footprint; the port's
  tight side + hold is a port optimization, not original behavior. It changes the world size of the
  crop (and therefore the world distance of one UV unit / the dither), so any filter/dither formula
  using UV must be aware of the crop side, map width, and mask resolution.

### 8.3 How the Switch recomp and deko3d live with this code

- **Guest code is immutable and recompiled**, not emulated at instruction level. `build/gen` runs the
  PowerPC game code natively on ARM; the port injects hooks at selected guest functions (e.g.,
  `027C8270` projection, `027987BC` surface view update/splits, `02737D54` cascade draw, `02736C10`
  shadow pass trace). The decompiled `decomp/` tree is reference only and never edited.
- **GPU commands are intercepted** in `runtime/src/gfx/deko/` and replayed on deko3d/Maxwell. Guest surface
  sizes can be scaled by host policy in `surfaces.cpp` without telling the guest:
  - shadow map `1024^2` -> `wanted_scale_uncached` uses `4.5x` for Continuous+, `3.5x` Continuous,
    `4x` Detailed, `1x` Default, times the player's Shadow maps scale (capped at 4.5x for Continuous+);
  - `is_shadow_map` also identifies it by `format == 5` (Z16) and `width/height == 1024`, `slices <= 3`,
    `mips <= 1`;
  - render/viewport/scissor scaling is done in `deko/draw.cpp`; `render::set_shadow_map_pixels()` records
    the host width for shader baking;
  - because the guest code still thinks in 1024/clip coordinates, port hooks and shader variants can
    diverge only in explicit places: `hook_027C8270` (dimensions + crop side), `shadow_fit`,
    `shadow_distance`, and `area_sample.h`/`shaders_dk.cpp` shader source rewrites. Everything else is
    the original game's math.
- **Shaders are translated at runtime**: Cemu's Latte decompiler turns the Wii U GPU microcode into GLSL
  (the `build/mask_gl/239a8daca05e5fd9_ps.glsl` dump is the actual translated mask source after the port's
  gather-rays rewrite); `glsl_to_deko` + `uam` compile to Maxwell DKSH. The translated mask shader has
  20 `ivec4` uniform slots and uses integer-bit-cast float arithmetic; `samplers` are recreated from GX2
  sampler words in `deko/descriptors.cpp`.
- **Compare-sampler mapping** (`deko/descriptors.cpp` `make_sampler`):
  - `compare` sets `DkSampler.compareEnable = true` and maps `DEPTH_COMPARE_FUNCTION` to
    `DkCompareOp_Never + function`; `mag/min` use linear when the GX2 filter is linear; no anisotropy
    is applied to compare samplers (`maxAnisotropy` condition explicitly excludes `compare` and non-zero
    compare function); one mip means LOD is effectively 0. So the hardware behavior seen is Maxwell
    bilinear PCF of the D16 map.
  - D16 format mapping: `formats.cpp` maps depth HW format `0x05` to `DkImageFormat_Z16`. The port's
    `is_shadow_map` depends on that format; sampled depth-as-color conversions elsewhere differ.
- **Shader variant key/cache**: `deko/shaders_dk.cpp` `translate()` keys the sun mask by its host map
  width and `render::shadow_filtering()` level, so changing map scale or filtering creates a new variant.
  `kTransVersion` 11 invalidates old translation records; a new rewritten source also changes the GLSL
  hash used by the offline DKSH cache (on the console the new variant is compiled by uam and cached in
  the session/local cache). `area_sample.h::rewrite_shadow_area` is the only shadow-map lookup rewrite
  in the deko path; `rewrite_gather_rays` fixes mask ray spacing for upscaled scene depth.
- **Why the port's Continuous+ exposes the original code's weakness:** at 1024 map / Default the
  receiver footprint is on the order of a shadow texel, so the original 2x2 PCF+dither/blur hides the
  lack of a minification filter. Continuous+ raises the host map to 4608 to keep near density; the
  **world** footprint per mask pixel is unchanged but now equals 4.21 **host texels**. The original
  hardware lookup has no LOD/aniso and the mask's screen-space dither/blur was not scaled; the extra
  shadow-map detail turns into aliasing/moire at grazing angles. That is a port/guest-resolution
  mismatch, not simply "the Wii U game's shaders were broken" (the original also has hard PCF/dither
  penumbra limitations and the models-only far cascade, but not this 4.5x minification regime).

### 8.4 What the first footprint-filter implementation got wrong

The implementation in `runtime/src/gfx/area_sample.h` (`rewrite_shadow_area`,
`shadow_filter_max_taps`) was proven live by the diagnostic log (section 1.3). Its kernel design has
these concrete defects:

1. **Tap spacing is 2 host texels, not <=1.** Bilinear PCF's triangle kernel has radius 1 texel. A
   line of taps at offsets -2, 0, +2 with equal weights produces weight 1/3 on every other texel at
   texel-aligned phase (gaps/zeros between) and a 6-texel contiguous box only at half-texel phase.
   Because the game dithers the lookup UV with a per-pixel hash, pixels see varying phases; the result
   is not a clean band-limited box. The old fixed boxes' claim that 2-texel spacing with 2x2 bilinear is
   "gap-free" is incorrect for bilinear PCF.
2. **The level is only a cap, and at the traced footprint every level is identical.** At `smax = 4.21`,
   `n = clamp(ceil(smax/2 - 0.001), 1, maxTaps) = 3` for levels 1..5. Only radii far above 4 texels hit
   the cap. The player changing level 1 -> 3 saw the same kernel. The cap table (12..32) is also
   nominal coverage `2*n`; with 1-texel-spaced overlapping taps, max support is only `n+1` texels, so the
   cap table and semantics need redoing.
3. **Support width changes in discrete steps** if tap count is a `ceil` of footprint with constant
   spacing; changing tap count adds/removes a tap with full weight, causing visible blur steps/pops as
   the camera moves. The filter should vary support continuously with footprint (or use weighted outer
   taps/blended weights) and avoid jumps at the near threshold and at the line/grid boundary.
4. **The 2D fallback has the same spacing problem** (capped axis-aligned grid with 2-texel spacing,
   arbitrary `nu x nv` reduction), and a discontinuity at `smin > 2` between line and grid kernels.
   The kernel should ideally be expressed in the footprint's eigenbasis (or a proper 2D tent/box) with
   overlapping spacing and continuous transition at `smin = 2`.
5. **It leaves the game's UV dither untouched.** Dither is the game's penumbra; its actual amplitude
   (`uf_remappedPS[19].x`) is unknown (section 6). Before changing or damping it, measure it. The
   footprint filter should at minimum band-limit each dithered sample correctly (overlapping taps over
   the pixel footprint). If testing shows the UV dither itself amplifies high-frequency map detail, a
   scaled/damped dither for coarse host maps (or a proper prefiltered map) is a separate A/B, not a blind
   change.

### 8.5 Direction for the corrected filter (design notes; implemented as v2 in section 5 B0)

- Keep `Shadow filtering 0` untouched (game's own source/lookup; fresh-install default).
- Compute the same 2x2 Jacobian `J = mapPixels * [d(baseUv)/dx, d(baseUv)/dy]` from the undithered base
  UV and its singular values/orientation as now (the math is correct; the kernel construction is not).
  Keep the derivative length clamp for silhouettes.
- **Use overlapping bilinear-PCF taps spaced <= 1 host texel.** For a desired support width `W >= 2`
  texels along an axis, with `n` taps (n>=2), centers at `(i - (n-1)/2) * d` host texels, spacing
  `d = min(1, (W - 2) / (n - 1))`; each PCF tap contributes a radius-1 triangle, so the total support is
  `(n-1)d + 2 = W` while `d <= 1` (constant/partition-of-unity weights, no gaps). For `W = 2` the taps
  collapse to one point and the result equals the single 2x2 compare; branch to one texture call when
  the footprint is at/below the hardware compare width (`smax <= 2`) for cost and continuity.
  If `W > n + 1` the cap is reached (`d = 1`): the central supported width is covered, outer footprint
  is under-covered (documented residual; LOD/prefilter is the eventual fix for extreme footprints, not
  more blind taps).
- **Support width should be continuous in footprint and level-controlled in strength**, e.g.
  `W1 = 2 + strength(level) * max(0, smax - 2)` with continuous `W1`; level strengths could be e.g.
  `1.0, 1.25, 1.5, 1.75, 2.0` so higher levels actually soften grazing/far shadows while keeping
  `smax <= 2` at one sample. The cap per level limits tap count (with spacing 1, support cap = n+1;
  choose the caps from the performance budget; an 8-tap/line level has 2x the reads of the old 2-tap
  line at the traced spot but half of the old fixed 4x4 box, and approaches a true box instead of a
  sparse comb).
- **2D/extreme footprints:** prefer the eigenbasis: axes `e1` (major singular vector) and `e2`
  (perpendicular in UV), with widths `W1`, `W2`; sample `n1 x n2` taps with spacing `d1,d2 <= 1`.
  `n2 = 1` while `W2 <= 2` (one line) and transition continuously at the threshold (rows collapse to
  center at `W2 = 2`). Keep total taps <= level cap; when capped, use spacing 1 and accept under-
  coverage at extreme isotropic footprints. This avoids the old axis-aligned grid's rotated-footprint
  overshoot and line->grid pop.
- **Fixed tap count vs adaptive density:** a fixed `n` per level with continuous `d` gives a smooth
  kernel deformation with no tap-count pops; an adaptive `n = ceil(W - 1)` with `d = (W-2)/(n-1)` is
  cheaper at small footprints but changes kernel weights discontinuously when `n` increments (e.g.
  2-tap ±0.5 -> 3-tap -0.5,0,+0.5 jumps center weight 0.5 -> ~0.66). If optimizing tap count, blend
  weights across the boundary or use fixed `n` for `smax > 2`. Measure on console before choosing.
- The helper still must use the **undithered base UV** for derivatives and each compare's own dithered
  `p.xy` for sampling. Keep fail-closed source parsing/tests, shader key including map width + level,
  `kTransVersion` bump whenever the generated source changes, and `shadow_filter_max_taps`-style tuning
  in one place.
- After offline unit tests and uam/DKSH compilation, measure on console at the traced bad angle:
  level 1 vs level 3 must be visibly different there; near shadows stay sharp; steep edge-on square
  improves; 30 fps and `[dk] clocks` line. If extreme grazing footprints remain, the proper next step is
  a prefiltered shadow-map path (coverage/visibility mips or min/max/variance depth mips), not fixed
  wider boxes or more sparse taps. A compare sampler cannot use hardware mip/aniso filtering as-is
  (`descriptors.cpp` excludes compare samplers) and averaging depth is not visibility; any mip path must
  be designed for depth compare (min/max or PCSS/PCF) and tested for thin casters and seams.

### 8.6 Open questions / evidence still to collect (do not guess)

1. **Actual `mNoiseWidth` / `uf_remappedPS[19].x` value.** The decompiled `ShadowPrePass` constructor
   defaults `mNoiseWidth = 0.0`; no direct setter was found in the decompiled code (it may be set through
   the game's parameter-tree data/binary config). The shader multiplies the hash by `0.01 * uf[19].x`.
   Read the real mask uniform value (or capture the mask pass uniforms) before deciding whether the
   dither amplitude is a sub-texel jitter or a multi-texel penumbra; the earlier docs' "1% of the map"
   statement is an inference, not a verified value.
2. **Actual `/shadow map format` and `mUse16Unorm` at runtime.** The port detects `format == 5` (Z16/D16),
   while the generic `ShadowMap::create` default is `mUse16Unorm = 0` (D24S8). Confirm which parameter
   the HD layer/getter sets, and whether D24S8 vs D16 matters at the Continuous+ depth ranges (D16
   quantization is ~0.07 world units over a 4636-unit ortho depth range; likely too small for multi-texel
   waves, but verify before changing format).
3. **Real ShadowPrePass parameters in the HD scene:** `mBlurType`, `mBlurWidth`, `mBlurRepeat`,
   `mNoiseWidth`, `mMipBlur`, `mMipBlurWidth`, `mMipBlurRepeat`, `mNormalShadowRatio`,
   `mNormalShadowMultiplier`, `mRegion/Resolution`. The constructor defaults are mostly 0; the live
   behavior (blur/mip chain visible in GPU passes) means the game overrides them from data not located in
   the decompiled text. A runtime capture/log of the `ShadowPrePass` parameter block or uniforms would
   settle this.
4. **Whether `ShadowMap::filterDepthTexture` is truly dead in retail** or reached via an indirect call
   not in the decomp text. No callers were found; the mask samples the raw depth map in practice. Do not
   revive VSM-style depth filtering without checking its original semantics (it filters depth into a
   color-like `ShadowFilterFormat` texture; the mask uses `sampler2DArrayShadow`, so wiring would be a
   larger renderer change).
5. **Original vs port crop-side numbers at the tested layout:** confirm `mWorkspace.mDiameter` (game)
   vs `need` (tight footprint) vs `use` (held) in the trace for the exact Continuous+ cascades; ensure
   the held/tight crop is not clipping receiver sampling and that the UV-space dither/blur analysis uses
   the actual crop side.
6. **Hardware PCF verification:** the 1-texel tent-radius conclusion follows standard bilinear shadow
   comparison (OpenGL/D3D/Maxwell). If any doubt remains after offline/source review, verify with a
   minimal known-array shader test on Switch/deko3d (single-texel-step response) rather than visual
   shadow A/B; then keep the 1-texel spacing rule.

### 8.7 File/reference index

- Original game decomp (read-only):
  - `hd/hd_layer_shadow.cpp`, `include/hd/hd_layer_shadow.h` (cascades, passes, bias state, draw lists)
  - `agl/ShadowMap.cpp`, `include/agl/ShadowMap.h`, `agl/ShadowViewport.cpp`,
    `agl/ShadowFilter.cpp` (depth texture, sampler config, HiZ, dead filter path)
  - `agl/ShadowProjection.cpp`, `agl/ShadowProjectionFit.cpp`, `agl/ShadowBoundsCollection.cpp`,
    `agl/GeometryMath.cpp` (mode-2 crop, quantization)
  - `agl/ShadowUniformUpdate.cpp`, `agl/ShadowView.cpp`, `agl/ShadowGeometry.cpp`,
    `agl/ShadowRenderPass.cpp`, `agl/ShadowMipPass.cpp`, `agl/ShadowFrameSetup.cpp`,
    `agl/ShadowPrePassConstruction.cpp`, `include/agl/ShadowPrePass.h` (mask uniforms, blur/mip chain)
  - `hd/hd_layer_3d.cpp`/`hd_render_layers.cpp` (shadow layer creation/registration)
- Port code:
  - `runtime/src/gfx/area_sample.h` (`rewrite_gather_rays`, `rewrite_area_taps`, `rewrite_shadow_area`,
    `test`-covered helpers)
  - `runtime/src/gfx/deko/shaders_dk.cpp` (translation, shadow variant key, `kTransVersion`,
    `[shadow-filter]` diagnostic log added 2026-12-22)
  - `runtime/src/gfx/deko/surfaces.cpp` (shadow map host scaling, `is_shadow_map`, log)
  - `runtime/src/gfx/deko/descriptors.cpp` (GX2 compare sampler mapping), `formats.cpp` (Z16 mapping)
  - `runtime/src/gfx/deko/draw.cpp` (viewport/target scaling, depth bias state)
  - `runtime/src/gfx/shadow_fit.h`, `shadow_distance.h`, `interp_fx.cpp` (crop hold, splits, hooks)
  - `runtime/tools/area_sample_test.cpp`, `tools/switch/dksh_cache/translate.cpp`
- Captured/offline artifacts:
  - `build/mask_gl/239a8daca05e5fd9_ps.glsl` (actual mask source after gather-rays rewrite)
  - `build/mask_gl/239a8daca05e5fd9_ps_aniso.glsl` (our v1 rewrite)
  - `build/rewrite_mask.cpp`, `build/rewrite_mask_levels.cpp` (offline rewrite/hash checks)
  - `build/shadowtrace-session.log` (3015-step trace, standing orbit steps 4585-4845)
  - live log excerpt (2026-12-22 02:21 session): `[shadow-filter] sun mask: level 3 max 20 taps,
    2 calls rewritten, 19538 -> 22157 bytes, GLSL 4cc02f16ae617e1b`
- Docs: [shadow-far-edge-waves.md](shadow-far-edge-waves.md), this page (sections 5 B0 and 8),
  and [shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) (section 8).
