# Sun shadows: the pipeline, the filtering, and what the shimmer can be

Status: analysis note, 2026-12-02. The layout values below are the current tree: High grows only the
near pass to 1.5x the game's and Very high to 3x; the middle/actor pass lengths are the game's
(`docs/shadow-distance-plan.md`). The projection-snap/layout-hold/dither experiments were reverted; the
confirmed finding is the grazing-ground lookup (section 5.1). The observations are from Eden runs; the
console may differ (see section 8).

This file is the reference the shadow work keeps coming back to: where each texture is, at what
resolution and with what filtering, how the visible shadow edge is actually formed, and which of the
remaining shimmer hypotheses are supported by the tests done so far.

## 1. The shadow the player sees is not the shadow map

There are three different "shadows" in the pipeline:

| Thing | What it is | Resolution | Sampled by |
|---|---|---|---|
| **Shadow map** | one D16 depth layer per cascade in a 3-layer array, rendered from the sun's view | 1024² per layer; 1536²/2048² (High maps 1.5x) or 3072²/4096² (Very high asks 3x, 4x cap) | only the shadow mask pass |
| **Shadow mask** | the `G` channel of the light buffer: the sun shadow evaluated per screen pixel | 960x540 guest (1440x810 at 1.5x) | the mask's blur/downsample chain |
| **Shadow mask read by materials** | the blurred/downsampled mask | 240x135 then 480x270 at 1x | every lit material (bilinear) |

The **visible edge** is the mask's edge. The shadow map is only a depth oracle: the mask pass samples
it per pixel with a comparison and decides lit/shadow. So a shimmer of the visible edge is a property
of the mask pass and of the mask's own filtering — the shadow map's resolution matters only through
how much world one of its texels covers at the receiver.

The mask pass is a full-screen 960x540 pass (`textureUnitPS0` = scene depth, 2D; `textureUnitPS1` =
the shadow array, `sampler2DArrayShadow`). It is not drawn in light space.

## 2. The pipeline, stage by stage

1. **Split distances** (`calculateShadowRanges`): `middle = clamp(|eye-target| * 2.5 -
   4*heightAdjustment, 300, 1000)`, `far = middle + clamp((middle-near)*2.5, 500, 2500)`,
   `near = 30`, `depth = 14000` for a normal stage. The port's distance modes scale only the near
   pass (1.5x / 3x) and keep the game's middle and actor pass lengths; the layout follows the game's
   current `middle`, which itself moves a little with the camera's boom/height.
2. **Cascade projection** (`agl::CascadeShadow`, `updateCascadeRanges` 027987BC then
   `finalizeShadowSurface`): each cascade's [near, far] band is fitted to the camera's view slice.
   Cascade 0 uses the game's view fit (mode 1, no origin quantization); cascades 1/2 use the game's
   cropped mode 2 with `geometry::quantizeDown` on the crop origin. The port snaps mode 0/1's render
   matrix origin to the map's texel grid in `hook_027C8270`.
3. **Shadow map render**: the casters of each cascade are drawn depth-only into the D16 array layer.
   There is **one mip level**, no MSAA, no color.
4. **Mask pass**: full screen at 960x540. For each mask pixel:
   - gather the scene depth 2x2 around the pixel (`textureGather` on `textureUnitPS0`);
   - rebuild the receiver's world/light position and a surface normal from those four depths;
   - choose the cascade from the receiver's distance to the camera (`R2i.z` against the split values);
   - transform the receiver with that cascade's shadow matrix (a 4x4 per cascade, passed in the
     mask's uniforms);
   - offset the lookup along the surface normal by the cascade's `mCascadeScales` value (0.5 texels
     for cascade 0, 2.0 for cascade 1, 4.0 for cascade 2);
   - take **two comparison taps** (`texture(sampler2DArrayShadow, ...)`), weights 0.8 / 0.2, at
     offsets rotated by a hashed angle;
   - multiply by the distance fade (`mFadeParameters`: near start + 1/width, far start + 1/width) and
     by the light-angle term, and write `G`.
5. **Mask post**: the game blurs the 960x540 mask (Gaussian, three bilinear taps at 0 and ±1.36 guest
   texels), shrinks it to 240x135, blurs again, enlarges to 480x270. The lit materials read that
   480x270 level with a bilinear tap. `gfx/area_sample.h` corrects the Gaussian taps and the gather
   rays when the port renders these targets larger than the console's grid.

So the visible shadow edge is the result of, in order: the shadow map's rasterization, its comparison
filter, the mask's two taps, the mask's blur chain, and the material's bilinear read.

## 3. The current cascade layouts

At a normal camera (30 / 1000 / 3425 / 14000), and the map factor each mode adds:

| Mode | near | middle | far | depth | map (at Shadow maps 1x) |
|---|---:|---:|---:|---:|---:|
| Default | 30 | 1000 | 3425 | 14000 | 1024 |
| High | 30 | 1485 | 3910 | 14485 | 1536 (1.5x) |
| Very high | 30 | 2940 | 5365 | 15940 | 3584 (3.5x; 3x..4x) |

World units per texel with that map:

| Mode | cascade 0 | cascade 1 | cascade 2 |
|---|---:|---:|---:|
| Default | 0.95 | 2.4 | 10.3 |
| High | 0.95 | 1.58 | 6.9 |
| Very high | 0.81 | 0.68 | 2.95 |

The **near→middle seam** is at `middle` (1000 / 1485 / 2940); the **middle→far seam** is at `far`
(3425 / 3910 / 5365). The distance modes grow only the near pass (1.5x and 3x the game's) and keep
the game's middle (2425) and actor (10575) pass lengths, shifted out.

## 4. Filtering: what is filtered, and what anisotropic filtering can and cannot do

### 4.1 The shadow map

- It is a **depth** texture with **one mip level**, sampled through a **compare sampler**
  (`sampler2DArrayShadow`). The sampler's min/mag filter gives hardware PCF: with linear filtering the
  comparison is evaluated at the 2x2 texels around the uv.
- **Anisotropic filtering does not apply to it.** Aniso is a minification filter for mipmapped color
  textures; a depth map cannot be mip-averaged (the average of two caster depths across a silhouette
  is a depth that no surface has), and the port's sampler translation explicitly excludes compare
  samplers and samplers without mip filtering from the aniso option (`descriptors.cpp`,
  `make_sampler`: aniso only when `mip != 0 && min && !compare && DEPTH_COMPARE_FUNCTION() == 0`). This
  matches the console; turning aniso on for the shadow map would not be a faithful fix and would not
  help the moving edge.
- The equivalent of aniso for a shadow map is **PCF**: a wider comparison footprint. The game gets a
  2x2 hardware PCF plus the mask's two taps and the mask blur.

### 4.2 The visible mask (the color light buffer)

- The lit materials sample the 480x270 mask level with a bilinear read. The mask chain builds that
  level with separate passes, not with mip levels of one texture; if the 480x270 target has one mip
  level, anisotropic filtering has nothing to filter.
- The port's **Anisotropic filtering** option (Picture tab, off by default) applies 16x to mipmapped,
  linear, non-compare samplers. It can sharpen ground/wall *textures* at grazing angles; it cannot
  change the shadow mask's own edge if the mask target is not mipmapped.
- Quick test, no build: set **Anisotropic filtering 16x**, stand where the shadow edges shimmer, and
  compare. If the shadow edge is unchanged while the ground textures sharpen, aniso is not the lever.

### 4.3 The scene depth in the mask

`textureGather` is a point gather of four texels (no filtering). The mask's normal is built from those
four depth values. This is the one place where the *mask's* own resolution (960x540) interacts with
distance: the four depths span a larger world area far away, and the normal/bias estimate gets noisier
with distance. It is a plausible contributor to the remaining far-field shimmer, but it is not a
texture-filter setting and aniso cannot touch it.

## 5. The cascade seam: the transition, not the near field

The mask chooses a cascade per pixel by distance and then **fades the near cascade out** over the near
fade band (`mFadeParameters[0..1]`, 200 world units at a normal camera) while the middle cascade's
shadow is at full strength. At the seam the visible shadow is a cross-fade of **two different
renderings of the same shadow**:

- different texel size (near is fine, middle is 1.6-4.7x coarser),
- different normal bias in world units (`mCascadeScales` 0.5 vs 2.0 texels times the texel size),
- different culling volume, so a caster just outside a band can be missing from the map that covers
  the other side of the seam,
- the fade width is in **world** units, so it subtends a smaller screen angle as the seam moves out.

That is why the same shadow **changes size** at the seam (the middle's larger world bias pulls the
lookup off the surface and shrinks the shadow) and why the seam is where the edge noise changes. But
this is a *transition* effect: it starts when the receiver/caster crosses `middle` and disappears once
the shadow is entirely in one cascade. **It does not explain shimmer inside the near cascade**, close
to Link, where there is no seam at all.

### 5.1 Within one cascade: the near-field shimmer is a different effect

The near shimmer is present when the player or a caster moves and was reported as stable when only the
camera turns. It is much weaker than the seam shimmer but it is the same kind of crawling edge. It
cannot be the seam, the split math, or the cascade layout: within cascade 0 the map, the bias and the
fade are fixed.

**The surface-type evidence (2026-12-02) settles most of it:** the player reports the shimmer on
**ground/terrain** and not at all on **rocks and walls**, and — the decisive one — **looking down at
the ground is clean while a shallow view shimmers**. The light, the caster, the receiver and the
shadow map are identical in both cases; only the screen-space footprint of a mask pixel on the ground
changes. That is the **view-dependent anisotropic footprint** of the shadow-map lookup, not the sun
angle, not the normal/bias, not the dither. (A depth-slope/light effect would shimmer equally when
looking down; it does not.)

That also explains why Default looks nearly clean while Very high does not: Default fades the near
cascade out from `middle` (often 420-1000), so the large-footprint ground is attenuated or handed to
the coarse far cascade; Very high keeps cascade 0 at full strength out to 2940, where a shallow view
stretches a mask pixel over many more shadow texels. The mechanism is the same; the layout decides
how much of the ground shows it at full strength.

What is left is the **grazing receiver**: the ground is seen (and lit) at a shallow angle, and its
shadow-map lookup footprint is stretched along one axis, while a wall facing the camera or the sun has
a compact footprint. That is the anisotropic minification of the shadow lookup, and it is exactly the
"aniso" intuition — except that a compare/depth sampler cannot use sampler aniso; the fix has to be in
the mask's sampling (a footprint-aware PCF or a slope-scaled bias).

The remaining candidates, now ordered by the surface evidence:

1. **Anisotropic minification of the shadow-map footprint on grazing receivers.** The ground ahead has
   a stretched uv footprint (many texels per screen pixel along the view direction); the game's 2x2 PCF
   plus two taps sample only a compact neighborhood, so the comparison aliases as the uv moves. This
   affects the ground and not walls/rocks, exactly as reported.
2. **Depth-slope/bias at a grazing light angle.** The ground is closer to parallel to the sun's rays
   than a lit wall; the receiver's depth changes across the footprint, and the normal/slope bias may
   not cover it, so the 2x2 comparisons straddle the surface and the edge flips. Also ground-only.
3. **The two stochastic comparison taps.** Not surface-specific, but they *add* to the grazing noise;
   they are no longer the primary suspect.
4. **The reconstructed normal/bias.** Not surface-specific in the same way; demoted.
5. **The mask's own screen-space grid.** Surface-independent; demoted.

So the model is: **one root cause (the mask's per-pixel shadow lookup on a grazing receiver, where the
map footprint is stretched) whose strength/character changes at the seam** because the middle cascade
has a different texel size and bias. The seam is a modifier, not a second unrelated bug.

### 5.2 The shape of the fix: anisotropic PCF in the mask shader

A compare/depth sampler cannot use hardware aniso (no mips, and the port already excludes compare
samplers). The equivalent is a **footprint-aware PCF kernel** in the mask shader:

- In the mask, the shadow uv's screen derivatives give the footprint:
  `vec2 fpx = dFdx(uv) * textureSize(shadowMap, 0).xy;` and the same for `dFdy`. The larger of the two
  lengths is the number of map texels one mask pixel spans; its direction is the stretched axis.
- Replace the two fixed comparison taps with a small kernel along that axis: 4 taps at
  `±0.5`, `±1/6` of the footprint (or 2-6 taps as cost allows), each tap a hardware 2x2 compare. This
  integrates the stretched footprint instead of point-sampling it; along the *other* axis the
  footprint is small, so the kernel stays sharp there.
- The weights can be a box or a small Gaussian; the game's dither can be dropped or kept as a tiny
  diagonal offset.
- The helper needs no new uniform: `textureSize()` gives the map size, `dFdx/dFdy` the footprint, and
  the tap's `vec4(u, v, layer, ref)` argument carries the compare reference. The port's
  `area_sample.h` rewrite mechanism (the one that already rewrites the mask's tap dither) can inject
  the helper and wrap the two `texture(textureUnitPS1, vec4(...))` calls; the offline DKSH cache must
  mirror it and the translation version must bump.
- Cost: each tap is a 2x2 hardware compare; 4 taps is 4x the current comparison count per mask pixel
  (the mask is 960x540). That is the main trade-off; a 2-tap kernel is the cheap first version.
- Derivative discontinuities at geometry edges make the footprint jump; clamp the spread and rely on
  the mask blur there.

Cheaper alternatives, in order: a slightly wider mask blur (softens every shadow), keeping the
full-strength near cascade shorter (the layout/fade, what Default does), or a slope-scaled bias (does
not address the view footprint, as the looking-down test shows).



| Mode | cascade 0 bias | cascade 1 bias | step at the seam |
|---|---:|---:|---:|
| Default | 0.5 * 0.95 = 0.47 | 2.0 * 2.4 = 4.7 | 4.3 |
| High (game middle length) | 0.5 * 0.95 = 0.47 | 2.0 * 1.58 = 3.2 | 2.7 |
| High (old 3637.5 middle) | 0.47 | 2.0 * 2.37 = 4.7 | 4.3 |
| Very high | 0.47 | 2.0 * 0.68 = 1.36 | 0.89 |

The player's observations match this table:

- Very high's seam is **much milder**: its middle cascade is dense (0.68 units/texel), so the size
  step is small, and the seam is far away, so its 200-unit fade band is a thin line on screen.
- High's seam was worse than Very high's: the old middle band was 3637.5 units at 1536 texels (2.37),
  so the step was 4.3 units, like Default's; with the game's own 2425-unit middle the density is 1.58
  and the step is 2.7, and the middle/far seam is at 3910.
- Default is "almost clean" even though its step (4.3) is the same as old High's: its seam is at
  ~1000, where the shadow is smaller on screen and the game's own fade and mask blur were tuned for
  it, and the far cascade there is what the console shipped.

Why the shadow-map scale test at Very high changed little: the step is proportional to the map's
texel size, but both cascades share the same map, so 0.5x vs 2x scales the near bias, the middle bias
and the fade band together; the *relative* seam mismatch is unchanged. At Default the map scale does
matter, because the far cascade at 512x512 over 2425 units is 4.7 units/texel: there the shadows
change shape from raw resolution aliasing, not from the seam.

## 6. Hypotheses, evidence, tests

Two symptom classes; the first column says which one each row belongs to.

| # | Symptom / hypothesis | Evidence for | Evidence against | No-code test |
|---|---|---|---|---|
| A | **Ground: anisotropic minification of the shadow-map footprint** (the "aniso" intuition) | Only the ground/terrain shimmers; walls and rocks are clean; the ground is seen at a grazing angle, so one uv axis is stretched many texels per pixel; the 2x2 PCF + two taps do not integrate it | A coarser map should reduce it, yet Very high 0.5x/2x looked similar (the tap/PCF footprint is in texels, so the pattern may scale) | Look at the same shadow on the ground at a steep camera angle vs a shallow one; if steep is clean, it is the view footprint |
| B | **Ground: depth-slope/bias at a grazing light angle** | The ground is closer to parallel to the sun than a lit wall; the receiver depth changes across the footprint, and the normal bias may not cover it | The game's own near cascade uses the same 0.5-texel bias at a similar texel size and is clean | Compare a ground shadow with the sun high vs low in a stage where the time changes; a high sun should reduce it |
| C | **Transition: cascade seam / size step** at near→middle | The shimmer starts at the transition; the shadow shrinks there; Very high (far, dense middle) is much milder; High's old middle was coarse | It cannot explain within-cascade shimmer | Walk a shadow across each seam at Default/High/Very high; the onset follows `middle` |
| D | **Two stochastic taps** (0.8/0.2, per-pixel hash) | Add noise at any edge; present while moving | Walls/rocks are clean, and this is surface-independent | None without a shader change; it can only be a secondary contributor |
| E | **Reconstructed normal/bias** from the 2x2 depth gather | Steps on grass/rocks/curves | Rough rocks and walls are the cleanest surfaces, which a normal-noise effect would make worst | Flat ground vs grass/rock: if the rock is clean, this is not it |
| F | **Mask's 960x540 -> 480x270 screen grid** | Screen-space crawl independent of the map | Walls/rocks are clean, and this is surface-independent | 1.0x vs 1.5x internal: a screen-grid artifact changes with the mask size |
| G | **Shadow-map comparison/PCF state** (point vs linear) | A point compare would make each of the two taps a hard 0/1 | A global point PCF would also make walls and Default noisy | A capture (`raw shot game`) logs `t1 ... compare (smp W0 W1 W2)`; decode `XY_MIN_FILTER`, `XY_MAG_FILTER`, `MIP_FILTER`, `DEPTH_COMPARE_FUNCTION` |
| H | **Aniso on the visible mask/material sampler** | The user's guess; ground textures at grazing angles benefit | The shadow map cannot be aniso-filtered; the mask level is likely one mip; the port's aniso rule excludes compare samplers; the shadow mask is not a surface texture | Picture tab > Anisotropic filtering 16x: ground textures sharpen, the shadow edge should not change |
| I | **Eden's deko3d compare-sampler / gather emulation** | All recent tests are Eden; hardware PCF and gather emulation can differ | The ground-only behaviour is layout/surface-shaped, not random | Same build on the console |
| J | **Split/band drift and projection slide** | This was the earlier shimmer; fixed by the hold and the texel snap | The remaining shimmer is within-cascade and at the seam | `raw shadowhold 0` / `raw shadowsnap 0` should bring the old slide back |

The key separation: **A and B are the ground/grazing lookup** (the near shimmer and probably the
transition too), **C is the transition's cascade change**, **D-F are demoted by the ground-only
evidence**, **G-J are infrastructure**. The earlier answer treated the seam as the main cause; the
ground-only result moves it behind the grazing lookup.



## 7. What a capture would settle

The port's capture records, for each sampled texture, a line like:

```
t1 view ... compare (smp W0 W1 W2)
```

`W0` is `LATTE_SQ_TEX_SAMPLER_WORD0_0`, `W1` the min/mip LOD word. The fields that matter for the
shadow unit:

- `XY_MAG_FILTER` / `XY_MIN_FILTER`: 0 = point, 1 = linear (hardware PCF), 2/3 = aniso variants;
- `MIP_FILTER`: 0 = no mips;
- `DEPTH_COMPARE_FUNCTION`: 0 = no compare (the shader declares a shadow sampler, so it should be
  nonzero, e.g. LEQUAL);
- `MAX_ANISO_RATIO` (word 2): ignored by the port's sampler translation except for the global option.

Also worth reading from the same capture: the mask/light-buffer target's `mips` notes (one level or
more) and the shadow array's actual size (`[dk] shadow map ...` log).

## 8. Eden vs the console, and what is still unknown

- All the recent tests are Eden. Eden executes the port's deko3d path through its own Vulkan
  emulation; a compare sampler's PCF, the shader's `textureGather`, and the deko3d tiling/format
  conversions are emulated. A defect there would show on Eden and not on hardware (or the reverse).
  The same spot on the console is the only clean control for hypothesis E.
- The mask's sampler words and the mask target's mip count are not in any data seen so far; a capture
  (or the console's own logs) is needed.
- The mask shader's tap radius is `0.01 * uf_remappedPS[19].x` in shadow-map uv; what that uniform is
  (a texel size, a cascade scale, or a world size) decides whether the two taps cover one texel or a
  larger footprint. A capture of the mask draw's uniform block would answer it.

## 9. Candidate fixes, if the hypotheses hold

Not implemented; listed so the options and their costs are in one place.

**The ground / grazing lookup (the near shimmer):**

- **A (anisotropic footprint)**: a footprint-aware PCF in the mask shader: take the screen-space
  derivatives of the shadow-map uv, find the major axis, and use 4-8 comparison taps spread along it
  (the existing sampler, just more taps). This is the legitimate "aniso for shadows"; it softens the
  ground edge a little but integrates the stretched footprint instead of point sampling it. The same
  `area_sample::rewrite` mechanism as the console-grid fixes (still in the tree) can inject the helper,
  and the offline DKSH cache must mirror it.
- **B (depth slope/bias)**: test a larger normal or slope bias for cascade 0 before changing the
  shader: scale the environment's per-cascade `mCascadeScales` (or its depth-bias parameters) in
  `hook_027FB678`, where the fades are already modified. A larger bias moves the lookup off the
  receiver's own texel and can detach thin shadows, so it is a test lever, not obviously the answer.
  The game's own near cascade uses 0.5 texels at a similar density, so the difference may be the
  *distance* (footprint), which points back at A.

**Secondary within a cascade:**

- **C (two-tap dither)**: a fixed, wider PCF kernel instead of the 0.8/0.2 stochastic pair would
  reduce the variance, but the ground-only result says it is not the main cause.
- **D (normal/bias)**: stabilise the bias direction (wider depth gather or a quantised bias) if rough
  surfaces ever show the same crawl; rocks/walls currently do not.
- **E (mask grid)**: the 960x540->480x270 screen grid is the game's; a slightly wider mask blur would
  hide grid-level crawl at the cost of softness, and is the least faithful option.

**At the transition:**

- **F (seam)**: keep each cascade's *world bias* close across the seam (derive the middle's
  `mCascadeScales` from its texel size and the near's world offset), or keep the middle band short and
  dense (the High middle-length change is a first step). The game's own fade hides the seam best where
  the seam is close and the far cascade is the one the console tuned.

**Infrastructure:**

- **G (filter)**: nothing to change if the sampler is linear + compare; if it is point, the game
  shipped point PCF and the port should match it (a capture tells).
- **H (aniso)**: none for the shadow map; only the color light buffer could use it, and only if it is
  mipmapped. The menu option is the A/B.



## Appendix: the mask shader in one page

From the 2112-byte mask PS (source hash `c2b1a9c7373b844a`, the compiler's dump
`78224c0da6dea9ce.ps.glsl`):

- `passParameterSem0` … `sem3`: the reconstructed light-space position, the cascade's shadow-matrix
  inputs, the receiver distance, and the mask's own screen uv (`sem3.xy` is also the uv of the
  `textureGather` of the scene depth, so it is screen-space).
- `textureUnitPS0`: scene depth, 2D; `textureUnitPS1`: shadow depth array, `sampler2DArrayShadow`.
- The 2x2 depth gather feeds the normal; the receiver position is multiplied by one of three
  4x4 shadow matrices (`uf_remappedPS[6..17]`, chosen by the cascade index in `R0i.w`).
- The dither hash is `dot(sem3.xy, (12.9898, 78.233))`, `fract`, `sin/cos` (`0x414fd639`,
  `0x429c774c`, `0x3e22f983`, `0x40c90fdb`, `0x40490fdb`). It is a **screen-uv** hash, not the shadow
  map's uv. A per-pixel rewrite (`gl_FragCoord`) was tried and reverted; it is not the main cause.
- The two comparison taps are at `base ± 0.01 * uf_remappedPS[19].x` (rotated by that angle), weights
  0.8 / 0.2.
- `uf_remappedPS[0]`: scene-depth linearization; `[1..3]`: cascade distance thresholds; `[4]`: the
  light direction; `[5]`: the light-angle fade; `[18]`: the distance-fade constants (near start,
  inverse width, ...); `[19]`: the tap radius.

Addresses used above are in `docs/shadow-distance-plan.md`'s appendix.
