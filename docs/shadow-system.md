# Sun shadows (Switch port): how they work now

Current as of 2027-01-02, commit `8aa959476` plus the silhouette lookup, `kTransVersion` 88. This is the only page that
describes the current system. Related:

- [shadow-history.md](shadow-history.md): every experiment, why it failed, and how the edge
  flicker was finally fixed.
- [shadow-open-issues.md](shadow-open-issues.md): start here for the remaining flicker.
- [shadow-flicker-debugging.md](shadow-flicker-debugging.md): connecting, capturing, measuring.
- [shadow-3ds-hd-analysis.md](shadow-3ds-hd-analysis.md): research on the 3DS port's different
  approach. Not implemented.

## 1. Player and Dev options

| Control | Values (default) | Effect |
|---|---|---|
| Picture > **Shadow maps** (`switchShadowScale`) | 0.5x / **1x** / 2x | shadow map resolution |
| Picture > **Consistent shadow detail** (`switchShadowUniform`) | **on** / off | near/middle crossfade, caster bias scaling, far world casters; **required** for the crop holds and for the New mode filter |
| Dev > **Shadow mode** (`switchShadowMode`) | Current stability / **New** / Off | see below |
| Dev > **Diag: old shadow edge filter** (not saved) | **off** / on | New mode without the whole-pixel filter |
| Dev > **Diag: old silhouette shadows** (not saved) | **off** / on | New mode without the two-surface lookup at outlines |
| Dev > **Diag: no receiver normal offset**, **Diag: no mask Gaussian blur** (not saved) | **off** / on | ablations |
| Dev > **Disable wind** (not saved) | **off** / on | freezes wind sway |

Shadow modes:

- **Off:** the game's path without the port's stability work (`shadow_stability()` false).
- **Current stability:** the shared baseline: near map at 2x, held crops and grid anchors,
  receiver depth rewrite, fixed small lookup kernels.
- **New** (default): the baseline, plus `shadow_motion_fix()`: a fixed sun-axis view for the
  near cascade, and the whole-pixel footprint filter (section 5).

The old `switchShadowStability` key is only read for migration (`0` -> Off, `1` -> New).

Debug server: `shadowmode [stability|new|off]`, `shadowuniform [0|1]`, `shadowscale [0.5|1|2]`,
`shadowdiag [normal|noblur|nofootprint|biasconst|nocrossfade|oldfilter|oldsilhouette] [0|1]`,
`shadowtrace [on|off|mark TEXT|dump|clear]`, `shadowprobe list|capture`, `wind [0|1]`.
Environment: `WWHD_SHADOW_SCALE`, `WWHD_SHADOW_STABLE=0` (retail far fit),
`WWHD_INTERP_SHADOW_SPLIT=0`, `WWHD_INTERP_CULL_ALL_CAMS=0`, `WWHD_MOD_ACTOR_SHADOW_PROOF=1`.

Removed, keys never read: Shadow details (Continuous, Continuous+, Detailed), shadow distance,
shadow filtering levels, shadow fit, shadow passes/High, P0, P1 checkbox, P3 moment shadows,
shadow LOD map.

## 2. The picture pipeline in one line each

1. The sun renders casters into a 3-layer D16 shadow map (near, middle, far cascades).
2. A screen-space **mask** pass (PS of 2112 bytes) rebuilds each pixel's position from scene
   depth, looks it up in one cascade and writes visibility. It is **640x360** at the 720p
   internal resolution, half the scene in each direction.
3. A 3-tap Gaussian blurs the mask (PS of 448 bytes), giving surface `F415B800`.
4. Ground and object materials sample `F415B800` and apply a **contrast curve**. In the ground
   material read during the flicker work it is about `0.5*(2m)^p`, with `p` going from 4 to 2
   between view depths 1400 and 1600.

Steps 2 to 4 are why a shadow that is perfectly still in the world can still change on screen:
the world position each mask pixel lands on moves with the camera.

## 3. Game pipeline (ported)

Code: `decomp/wwhd_src/hd/hd_layer_shadow.cpp` (`hdLayerShadow_c`) on `agl::CascadeShadow`.
The decompilation is read-only.

- **Layout:** 3 cascades, 1024x1024 each, caster polygon offset 3/80.
- **Splits** (`calculateShadowRanges`): near 30,
  `middle = clamp(2.5*|eye-target| - 4*heightAdj, 300, 1000)`,
  `far = middle + clamp(2.5*(middle-30), 500, 2500)`, depth 14000,
  `heightAdj = clamp(-2*height, -100, 900)`. They drift while the camera moves (middle about
  420 standing, about 960 running). Event cameras can hard-code ranges.
- **Projection:** cascade 0 is mode 1 (rectangle fitted to the view), cascades 1 and 2 mode 2
  (square, side = the slice's 3D diameter).
- **Casters:** all cascades draw the model list. Cascades 0 and 1 also draw world, extra,
  opaque, translucent, effect and last lists. Retail leaves cascade 2 models only.
- **Mask:** 2x2 depth gather, normal offset `20*(1-|N.L|)^9` world units, cascade picked from
  three thresholds in arbitrary slot order (count the ones crossed; the smallest is the
  near/middle split), two dithered compares mixed 0.8/0.2 (`mNoiseWidth` measured 0, so both
  use the same UV), far fade. Output `vec4(R,G,B,R)`: G is shadow. Matrices are
  `uf_remappedPS[6..17]`.
- **Compare sampler:** linear 2x2 PCF, one mip, no anisotropy.
- TV and GamePad each have their own `ShadowContext` (stride `0x5B4`).

## 4. Port changes

Hooks (`tools/recomp/hooks.txt`, code in `runtime/src/interp_fx.cpp`):

| Address | Function | What the port does |
|---|---|---|
| `02736C10` | `drawShadowPass` | far-cascade stability, bias scales, far caster lists, split restore, profiling |
| `027987BC` | `updateShadowSurface` | split blend for 60 fps; New: near view mode 2 |
| `027FB678` | `uploadShadowEnvironment` | fade range blend for 60 fps |
| `027C8270` | `configureProjection` | texel snap, held crops, depth snap; New: near keeps the mode-1 tight fit |
| `027C93A8` | cascade cull setup (`interp.cpp`) | exact camera copy for the cull worker |

- **Host-texel snap:** the game quantizes the grid in 1024-pixel steps; the hook substitutes
  the host map width. Far cascades are switched to the quantized projection by clearing
  `mOtherMode` in the tuning block (found by signature scan in `0x10100000..0x10200000`).
- **Held crops** (`gfx/shadow_crop.h`): middle side = slice diameter x 1.06 on an 8-step per
  octave ladder, headroom 1.25, shrinks only after a 6-step deadband over 45 logic steps; depth
  headroom 1.5 over 90 steps; crop centre snapped to a world-anchored texel grid; depth
  translation snapped to D16 steps. Near x/y extents are held per axis and snapped.
- **Near cascade:** in Current stability and Off its light-view axes rotate with the camera. New
  uses the fixed sun-axis view, so the near texel grid stays fixed in the world.
- **Resolution** (`gfx/deko/surfaces.cpp`): at 1x, near 2048 and middle/far 1024 inside a
  2048x2048x3 image; 0.5x gives 1024/512; 2x gives 2048 everywhere. In Off all layers use the
  player scale. The guest always sees 1024.
- **Caster bias** (`gfx/shadow_bias.h`): constant term from a fixed span of 790, slope from
  geometry, far uses middle's scale.
- **Far cascade:** held side and depth, and under Consistent shadow detail it draws the same
  caster lists as middle. There is **no** middle/far crossfade.
- **Mask chain:** the 160x90 and 320x180 levels are rendered at 2x in both stability modes. No
  consumer of them was seen in the traced views; the materials read `F415B800`.

Limit found by reading the code, not tested: with Consistent shadow detail off, the crop hold
state is cleared on every call, so near and middle (and in effect far) holds do not work.

## 5. Mask shader rewrites and the lookup filter

`runtime/src/gfx/area_sample.h`, applied in `gfx/deko/shaders_dk.cpp`.

- **`rewrite_gather_rays`:** keeps the offset rays at host texel spacing when depth is upscaled.
- **`rewrite_shadow_receiver`** (both stability modes): the mask pixel centre is not a depth
  texel centre, so depth is interpolated at the pixel instead of taking one gather corner and
  the farthest of four. In New mode it also computes the per-pixel steps described below.
- **`rewrite_shadow_area`:** replaces the two compares with a filtered lookup, adds the
  near/middle crossfade (+-10% around the first split, with a range guard), and the
  receiver-plane bias.

Kernel sizes: 12x2 taps at strength 1.25 for a 2048 map, 8x2 at 1.0 for 1024; middle/far
strength x1.5.

`smax` / `smin` = how many shadow texels one mask pixel spans along its longest / shortest axis.

**Important: on the Switch, `dFdx`/`dFdy` evaluate to 0 in this mask shader.** The compiled code
contains derivative instructions, but captured masks only match a model with zero derivatives.
The cause is not known. So in every mode except New:

- `smax` is 0: near/middle always use the fixed 5-tap cross, far the 2x2 box (Off: a single
  compare). The wide footprint kernel never runs.
- The receiver-plane bias is only its 2/65535 floor.
- The receiver **normal** rebuild in `rewrite_shadow_receiver` is gated on a non-zero
  derivative, so it probably never applies, in New mode too. Inferred from the code, not
  measured.

**New mode's whole-pixel filter** takes the footprint from geometry instead:

1. In the receiver rewrite, take the game's own view rays one depth texel apart (`R2`: +u,
   `R1`: -v), intersect two of them (times 2 = one mask pixel) with the surface plane through
   the pixel, giving the world steps `wwhdStepU` / `wwhdStepV` (depth ratio clamped to 0.5..2).
2. Project position and position+step through each cascade matrix to get the shadow-UV steps
   `wwhdPu` / `wwhdPv`.
3. Feed these to the kernel instead of `dFdx`/`dFdy`.

The kernel then covers the whole pixel: tap spacing up to 2 texels (`smax/(taps-1)`), a second
row always, footprint limit 24 texels, and the fixed box blends out over `smax` 2..4 (Current
stability: 4..5). Depth steps are left at 0 on purpose, so bias and lit surfaces look as before.

**Silhouettes (New mode).** Where the 2x2 depth texels of a mask pixel are over 5% apart in depth, the
interpolated depth is a point between two surfaces. Such a pixel (1 to 2% of the mask) looks up its
nearest and farthest texel separately (`wwhdSurfaceLit`: own normal from the neighbours on the same
surface, same offset, cascades and kernel) and mixes them by how much of the pixel each covers.

Both need the near/middle crossfade. With Consistent shadow detail off or `nocrossfade`, New
silently falls back to the old filter.

Log line: `[shadow-filter] sun mask built-in footprint filter: mode new, ..., whole-pixel
filter on, ...`. **Any change to a mask rewrite must change the variant key** (`keyFor` in
`shaders_dk.cpp`) or `kTransVersion`, or a cached shader is reused.

Host tests: `runtime/tools/area_sample_test.cpp`, `runtime/tools/shadow_crop_test.cpp`. On
Windows: `zig c++ -std=c++20 -UNDEBUG -D_USE_MATH_DEFINES -Iruntime/src <test>.cpp`.

## 6. Known limitations

- Low-angle edge flicker is much reduced, not gone. The mask is half resolution and the
  materials then multiply its contrast.
- Outlines of cliffs and walls flicker less, not zero: the mask is blurred and read at half
  resolution across them ([shadow-open-issues.md](shadow-open-issues.md)).
- The middle/far handoff is hard, and far actor shadows and cliff shadows can change there.
- At 60 fps the interpolated splits are not passed to the cull job.
- Close to the ground the near shadow is still blocky (the original game does this too).
- A moving caster (Link, wind-driven foliage) really does change the map; that is not flicker.

## 7. Addresses and offsets (retail RPX)

| Item | Address / offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `updateShadowSurface` (splits) | `0x027987BC` |
| `uploadShadowEnvironment` (fades) | `0x027FB678` |
| `ShadowPrePass::updateUniforms` | `0x0278FF3C` |
| cascade cull setup `updateShadowView` | `0x027C93A8`, worker child `0x0278FEBC` |
| `agl::shadow::configureProjection` (r3 ctx, r4 view, r5 mode, r6 dimensions) | `0x027C8270` |
| `geometry::quantizeDown` | `0x027C81E8` |
| `ShadowContext` / `hdShadowView_l` stride | `0x5B4` |
| `mDiameter` / crop | `ctx+0x10C` / `ctx+0x5A0` |
| `mCroppedProjection`, crop origin x/y, span | `ctx+0x284`, `0x5A4` `0x5A8`, `0x5AC` `0x5B0` |
| `mWorkspace.mCorners`, `mTransform`, `mProjection` | `ctx+0xAC`, `0x134`, `0x164` |
| `mCroppedAffine`, `mSecondProjection` | `ctx+0x1C4`, `0x2C4` |
| `mCascadeCount`, `mpDistances` | surface `+0x254`, `+0x264` |
| `hdLayerShadow_c::mSurface`, `mResolution` | `+0x610`, `+0x1BDC` |
| environment `mMatrices`, `mDistances`, `mFadeParameters` | `+0x74`, `+0x174`, `+0x1D4` |
| `mCascadeScales`, `mBiasParameters`, `mDepthBias` (consumers unverified) | `+0x1E4`, `+0x1F4`, `+0x204` |
| `hdShadowView_l::mMode` | `+0x7C` |
| caster polygon offset (`mFadeDistance`, `mDistance`) | layer `+0x1B9C`, `+0x1B98` |
| `sLayerShadowTuning` (18 floats), `mOtherMode` | MEM2 scan, `base+0x4A` |
| `sLayerShadowDrawExtraCascades` | `GD(0x101F89DC)` |
| `hdShadowCamera_l` height fields | `+0x280`, `+0x7CC` |
