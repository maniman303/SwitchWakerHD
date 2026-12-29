# Shadow P3 issues research (failed experiment, removed)

Status: **P3 was removed from the code as a failed experiment (2026-12-29).** This document remains as
the analysis record. Scope: P3 prefiltered middle/far shadow moments (`switchShadowP3Moments`, debug
`shadowp3`, both removed). Two reported issues:

1. While the player moves, the middle/far shadows wobble and deform a little. It is different from the
   previous edge waving, but much more visible: the change is much bigger when the shadows shift.
2. GPU load is very high compared with all shadow stability options turned off.

This document only records the current implementation, likely causes, and experiments to confirm them.
No code was changed for this research.

## Current implementation in one paragraph

P3 is gated under **Shadow stability improvements** (`shadow_moment_effective() = shadow_stability() &&
shadow_p3() && shadow_p3_available()`). When effective, the renderer owns a 2-layer `RGBA32F` moment image
(`backend.cpp:1423-1459`). Its size is `min(512, shadow_base_map_pixels())`, so it is 512x512 at Fast,
Original and High. It has 5 mip levels (512, 256, 128, 64, 32; `create_moment_image` stops at 32).
Once per frame, before the sun-mask draw (`draw.cpp:2865-2869`), `shadow_moments_frame` fills both layers
from the game's D16 shadow-map layers 1 and 2 (`backend.cpp:1488-1550`). The fill shader samples D16 with
`textureLod(depthMap, uv * params.x, 0.0)` through the **nearest** sampler and writes
`vec4(z*w, z*z*w, w, 0)` (`shaders/shadow_moment_fsh.glsl:12-14`). The mip chain is built with 2D linear
blits (`surfaces.cpp:1592-1606`). The mask shader (PS 2112) replaces the middle/far D16 compare kernel with
`textureGrad(wwhdSunMoments, vec3(p.xy, p.z - 1.0), dUvX, dUvY)` and a 2-moment VSM Chebyshev visibility
(`area_sample.h:865-910`). The moment sampler is linear/mip/aniso 4x, clamp, `lodClampMax = 4`
(`backend.cpp:1576-1593`). The mask shader does two shadow lookups per pixel (`wwhd_s1` and `wwhd_s2`,
mixed 0.8/0.2; `area_sample.h:1217-1220`, `1272-1276`), so middle/far pixels can issue two moment lookups.

The original design doc (`docs/shadow-system-rewrite.md`) specified something different in several places:
4-moment MSM as primary (VSM explicitly rejected for light bleeding and FP32 variance cancellation), base
moment map at the effective layer size (1024 Original, 512 Fast, 2048 High, capped at 1024), mips down to
1x1, and a fill pass that reads exact texel centers / 2x2-averages a 2048 D16. The implementation uses
2-moment VSM, caps at 512, point-samples D16 with nearest, stops mips at 32, and uses aniso 4x. Those
mismatches are the starting point for both issues.

---

## Issue 1: middle/far wobble and deformation while moving

### What the user sees

- Middle/far shadows wobble/deform slightly while the player moves.
- It is not the old edge waving; it is more visible and changes much more when the shadows shift.

### Likely causes, ranked

#### 1. The moment map is half/quarter resolution and point-sampled from D16

Facts:

- Moment image size is capped at 512 (`backend.cpp:1470`). At Original the D16 middle/far layer is 1024;
  at High it is 2048. So the moment map is 2x/4x coarser than the D16 layer.
- The fill pass samples D16 with the nearest sampler (`backend.cpp:1530`) at `uv * ratio`
  (`shadow_moment_fsh.glsl:12`), where `ratio = basePixels / allocPixels` (`backend.cpp:1495`).
- For Original: output pixel `i` center is `(i + 0.5) / 512`; sample UV is `(i + 0.5) / 1024`; in the
  2048-wide D16 image that is texel coordinate `2i + 1`, exactly on the boundary between D16 texels
  `2i` and `2i + 1`. Nearest sampling picks one texel, not the average of the 2x2 block.
- For High: the same math lands on `4i + 2`, a boundary between D16 texels; it point-samples one texel
  out of every 4x4 block.
- For Fast (base 512, alloc 1024): the sample lands on `i + 0.5`, the center of D16 texel `i`; Fast is
  effectively 1:1 and should not show this aliasing.

Why this matches the symptom:

- The middle/far D16 crop is snapped to the host D16 texel grid (`interp_fx.cpp:3747-3756`,
  `3792-3793`, `3844-3846`; `shadow_crop.h:205-220`). As the player moves, the crop origin moves in whole
  D16 texel steps.
- A one-D16-texel crop shift is half a moment texel at Original. Because the fill point-samples every
  other D16 texel, the parity of the crop origin decides which D16 texels are sampled. When the parity
  flips, the moment map's sampled texel set changes abruptly instead of shifting smoothly. That is a
  visible wobble/jump when shadows shift.
- Thin casters and edges alias because half the D16 texels are discarded. The mip chain is built from
  this aliased level 0, so the aliasing propagates to every mip the mask samples.
- The D16 compare path under stability uses a fixed map-axis kernel aligned to the D16 grid; the moment
  path's 512 grid is not aligned to the 1024 D16 grid, so it has a half-texel phase and parity sensitivity.

This is the strongest candidate for the "change is much bigger when shadows shift" part.

#### 2. 2-moment VSM instead of MSM: variance/light bleeding changes with the filter footprint

Facts:

- `wwhdMomentVisibility` is a 2-moment VSM Chebyshev bound (`area_sample.h:884-893`):
  `mean = b.x / b.z`, `m2 = b.y / b.z`, `var = max(m2 - mean*mean, 0)`,
  `occ = d <= 0 ? 1 : var / (var + d*d + 1e-12)`, `mix(1.0, occ, w)`.
- The design doc explicitly rejected VSM as the primary representation (`docs/shadow-system-rewrite.md:108-122`):
  VSM light-bleeds at overlapping/thin casters, and `E[z^2] - E[z]^2` can be below FP32 cancellation
  noise around `E[z^2] ~ 0.25` (true variance can be ~2e-10; FP32 noise ~1e-8).
- The implementation stores only 3 channels (`sum z`, `sum z^2`, coverage) in RGBA32F; the 4th channel is
  always 0.0 (`shadow_moment_fsh.glsl:14`).

Why this matches the symptom:

- VSM visibility is nonlinear in the moments. Filtering moments over a footprint and then applying the
  Chebyshev bound is not the same as filtering binary visibility (PCF). As the footprint grows (distance,
  grazing angle, mip level, aniso), the variance grows, so `occ` increases and shadows lighten/bleed.
  As the player moves and the footprint changes, the bleed changes, which reads as the shadow edge
  deforming or breathing.
- FP32 cancellation noise in `m2 - mean*mean` can create spurious variance on flat receivers. As the
  filter footprint changes, that noise changes, causing edge shimmer/light leaks. The 2/65535 bias floor
  may not cover all cases.
- The design doc chose MSM specifically to avoid this; the implementation is the diagnostic baseline the
  doc warned about.

#### 3. View-dependent anisotropic/mip filtering reintroduces footprint changes

Facts:

- The moment sampler is linear min/mag, linear mip, **aniso 4x**, clamp, `lodClampMax = 4`
  (`backend.cpp:1576-1593`).
- The mask lookup uses `textureGrad` with the receiver's derivatives (`area_sample.h:895-906`). Under
  stability/P0 these are analytic receiver-plane derivatives; with P0 off they are screen-space
  derivatives.
- Under stability, the D16 path uses a fixed 3x3 box (`wwhdShadowBox5`, 9 taps) for near/middle small
  footprints and a fixed 2x2 box (`wwhdShadowBox`, 4 taps) for far small footprints
  (`area_sample.h:1531-1547`). The wide kernel is still the eigen-axis kernel: `fixed_axis` is ignored
  and `fixed_kernel` is hard-coded false (`area_sample.h:1082-1083`), so P0 does not change tap counts.
  P3 replaces the small-footprint boxes with hardware anisotropic filtering, whose footprint shape
  depends on view angle and distance.
- The mip chain stops at 32x32 and `lodClampMax = 4`; the design doc specified mips down to 1x1
  (`docs/shadow-system-rewrite.md:133-136`). Far footprints larger than 32 texels clamp at LOD 4.

Why this matches the symptom:

- As the camera moves, the anisotropic footprint and mip LOD change continuously. With VSM, a changing
  footprint changes the variance and therefore the shadow edge/darkness. This is a different mechanism
  from the old rotating tap pattern, but it can look like a wobble/deform.
- The LOD clamp at 32x32 means very large far footprints cannot use a coarser mip; the filter may alias
  or change abruptly as the footprint crosses the clamp.

#### 4. Coverage normalization and `mix(1.0, occ, w)` change edge shape with the footprint

Facts:

- Clear texels are excluded from the moments (`w = z < 0.9999 ? 1 : 0`), and the visibility is
  `mix(1.0, occ, w)` (`area_sample.h:884-893`).
- The fill stores coverage in `b.z`; hardware filtering averages coverage with the moments.

Why this matches the symptom:

- Near a caster edge, the filter footprint mixes caster texels (`w = 1`) and clear texels (`w = 0`).
  Normalizing the moments by coverage and then blending with `w` changes the effective edge width as the
  footprint moves. Thin casters can appear to shift or deform as coverage changes. This is another
  footprint-dependent nonlinearity that PCF does not have.

#### 5. Receiver bias differs from the D16 per-tap bias

Facts:

- The moment path computes `bias = wwhdShadowReceiverBias(dx, dy, dwdx, dwdy, clamp(smax, 1.0, 4.0))`
  (`area_sample.h:904`), where `dx, dy` are in moment texels (512) and the radius is clamped to [1, 4]
  moment texels.
- The D16 coarse kernel under stability uses per-tap bias (`wwhdPerTapBias`) with
  `wwhdShadowTapDepth` clamping `dot(grad, o)` to ±0.005 (`area_sample.h:1382-1387`, `1533-1534`), and
  different radius logic for `box5`/`coarse`.

Why this matches the symptom:

- The bias is subtracted from the receiver depth before the VSM test. As the footprint changes, the bias
  changes, which moves the shadow edge and changes darkness. The moment bias radius is in 512-texel
  units and clamped differently from the D16 path, so the two paths can disagree as the camera moves.

#### 6. The moment map is rebuilt from a moving D16 crop every frame

Facts:

- `shadow_moments_frame` runs once per frame before the mask draw (`draw.cpp:2865-2869`), reading the
  current D16 layers 1/2.
- The D16 middle/far crop is held/snapped under stability, but it still follows the player in whole
  texel steps (`interp_fx.cpp:3524-3546`, `3747-3793`).

Why this matters:

- P3 has no temporal state, so it inherits every D16 crop shift. The lower-resolution point-sampled
  moment map amplifies those shifts (cause 1). This is not a bug by itself, but it explains why the
  wobble is tied to movement and shadow shifts.

### Experiments to confirm issue 1 (no code changes)

1. **Scale A/B**: run the same scene at `WWHD_SHADOW_SCALE=0.5` (Fast), `1` (Original), `2` (High).
   - If the wobble is much worse at Original/High than at Fast, cause 1 (512 cap + point sampling) is
     strongly indicated, because Fast is 1:1 with D16 while Original/High are point-sampled decimations.
2. **P3 on/off at the same scale**: `shadowp3 0` vs `shadowp3 1` with stability on. Confirms the issue is
   P3-specific rather than the D16 crop/stability path.
3. **P0/P1 isolation**: `shadowp0 0` and `shadowp1 0` with P3 on. If the wobble changes with P0, the
   analytic derivatives/bias interaction is involved; if not, the moment map/filter is the cause.
4. **Crossfade off**: `shadowuniform 0` with P3 on. This removes the near/middle crossfade alternate
   lookup; if the wobble drops, the second moment lookup/footprint is contributing.
5. **Logs**: check `[shadow-moments] image ...` (size/mips) and `[shadow-filter] ... moment map lookup
   (VSM RGBA32F coverage, <texels> texels, aniso 4x)` to confirm the active configuration.
6. **Visual isolation (later, if needed)**: a debug view of the moment map / coverage / variance, or a
   readback of the moment image, would show whether the level-0 moment map itself is aliased/parity
   sensitive. Do not add this until the A/B results above are in.

---

## Issue 2: high GPU load from Shadow stability improvements (even without P3)

The user's observation is that the high GPU load tracks the Dev tab **Shadow stability improvements**
switch, even with P3 off. P3 cannot run without stability (`shadow_moment_effective()` requires
`shadow_stability()`), so stability is the primary suspect. This section focuses on stability's GPU
cost; P3's incremental cost is secondary.

Current user settings (from `build/user_settings.ini`): `switchShadowStability=1`,
`switchShadowP0=0`, `switchShadowP1=0`, `switchShadowP3Moments=0`, `switchShadowUniform=0`,
`switchShadowScale=1`. So in the user's comparison the active stability costs are narrowed to:

- near shadow map 2x (2048 vs 1024 at Original),
- the coarse box filter in the mask shader (`coarseBox = stability`),
- the receiver rewrite (`rewrite_shadow_receiver`, with `p0On = false`, so no analytic derivatives),
- far cascade crop coverage (`farCoverage = farActor && stability`; CPU-side, far cascade only),
- fixed bias reference (`fixedReference = stability`; CPU-side).

P0, P1, P3 and Consistent shadow detail are off in that comparison; their costs are listed below for
completeness but are not part of the observed delta. Note also that the mode-2 middle/far crop holds
and near fit snap are gated by `uniformStability = shadow_uniform() && shadow_stability()`
(`interp_fx.cpp:3643-3648`); with `switchShadowUniform=0` they are inert even with stability on. Only
the far cascade's `farCoverage` branch still runs.

### What the stability switch changes (GPU-relevant)

| Cost | Where | What it does | Why it costs GPU | How to isolate |
|---|---|---|---|---|
| Near shadow map 2x | `surfaces.cpp:817-840` | `nearScale = stability ? min(2, base*2) : base`; at Original near is 2048x2048 vs 1024x1024; image 2048x2048x3 = 24 MiB vs 1024x1024x3 = 6 MiB; near layer 8 MiB vs 2 MiB | 4x pixels/depth writes for the near cascade; 4x larger near texture; image-heap pressure | Compare stability on/off at `WWHD_SHADOW_SCALE=2` (High), where near is 2048 in both; at Original the delta includes near 2x. Check `[dk] surfaces` uploads/evictions |
| Coarse box filter | `shaders_dk.cpp:1523-1528`; `area_sample.h:1531-1547` | `coarseBox = stability`; near/middle `wwhdShadowBox5` = 9 taps for `smax <= 4`; far `wwhdShadowBox` = 4 taps for `smax <= boxLimit-0.5`; stability off uses a single tap for `smax <= 2` | The mask shader does up to two lookups per pixel (`wwhd_s1`, `wwhd_s2`; the second is skipped when `wwhd_q2 == wwhd_q1`), so near/middle small footprints go from 2 taps to 18; far from 2 to 8. Each tap is a hardware PCF 2x2 compare | `shadowstability 1` vs `0` with P3 off; `shadowp0 0`/`shadowp1 0` do not remove the coarse box (it is gated by stability) |
| Receiver rewrite | `shaders_dk.cpp:1498-1502`; `area_sample.h:735-832` | `rewrite_shadow_receiver(glsl, p0On)` runs whenever stability is on: 8 `texelFetch` on scene depth (3x3 neighborhood minus the unused bottom-right corner), interpolation, normal rebuild, `dFdx/dFdy`; the game's original `textureGather` remains | 230,400 mask pixels x 8 = 1.84M depth fetches/frame plus normal/derivative ALU | `shadowstability 1` vs `0`; `shadowp0 0` removes only the analytic derivative block, not the 8 fetches |
| P1 full-resolution mask chain | `surfaces.cpp:811-816` | `shadow_full_mask() = stability && p1`; 320x180/160x90 mask-chain surfaces render at 2x (640x360/320x180); primary 640x360 unchanged. Currently off (`switchShadowP1=0`) | 4x pixels for those mask-chain passes (downsample/blur) | `shadowp1 0` with stability on |
| P0 analytic derivatives / per-tap bias | `shaders_dk.cpp:1494-1502`, `1525-1528`; `area_sample.h:803-818`, `1084` | `p0On = stability && shadow_p0()`; adds `wwhdReceiverPdX/PdY` analytic derivatives and `per_tap` bias (`per_tap = coarse_box && receiver_bias && per_tap_bias`). Currently off (`switchShadowP0=0`) | Extra ALU per mask pixel; `fixed_axis` is ignored and `fixed_kernel` is hard-coded false (`area_sample.h:1082-1083`), so P0 does not change tap counts | `shadowp0 0` with stability on |
| Crop holds / snap / bias reference | `interp_fx.cpp:3524-3546`, `3767-3796`, `3947-3996` | Mode-2 middle/far crop side/depth holds and near fit snap are gated by `uniformStability = shadow_uniform() && shadow_stability()`; with `switchShadowUniform=0` they are inert. Far cascade `farCoverage` (`farActor && stability`) and fixed bias reference (`fixedReference = stability`) still run | Mostly CPU-side projection work; when active, the held crop side can be larger than the game's tight crop, so more casters may be rendered into the shadow map | Compare `[shadow-crop]` logs and shadow-map draw counts with stability on/off; note `switchShadowUniform` dependency |
| Consistent shadow detail (confound) | `interp_fx.cpp:4022-4040` | `shadow_uniform()` (Picture tab, on by default) enables far cascade extra caster lists and receiver bias; independent of stability. Currently off (`switchShadowUniform=0`) | If left on while "all stability options" are off, the far cascade still draws extra caster lists | `shadowuniform 0` control |
| Depth compression | `surfaces.cpp:79-82`; `formats.cpp:42` | `WWHD_DK_DEPTH_COMPRESSION=1` default on the D16 shadow maps | Larger 2048 near map may increase compression/decompression work | `WWHD_DK_DEPTH_COMPRESSION=0` control |
| Tiled cache | `gpu_sync.cpp` | `WWHD_DK_TILED_CACHE` is on by default (`env_on(..., true)`) | If enabled, interacts with the larger near map and more mask taps | Test `WWHD_DK_TILED_CACHE=0` as a control |

### How to isolate stability costs (experiments)

1. **Three-point A/B at stock clocks** (check `[dk] clocks`):
   - A: `shadowstability 0` (all stability off; P3 inert)
   - B: `shadowstability 1`, `shadowp3 0` (stability on, P3 off; P0/P1/Uniform already 0 in the
     current settings)
   - C: `shadowstability 1`, `shadowp3 1` (stability + P3)
   B - A is stability's cost; C - B is P3's incremental cost. The user's observation is B - A, and with
   the current settings B - A is specifically near 2x + coarse box + receiver rewrite + crop holds.
2. **Sub-option A/B with stability on, P3 off**:
   - `shadowp0 0`: removes analytic derivatives/per-tap bias; receiver rewrite and coarse box remain.
   - `shadowp1 0`: removes the full-res mask chain; near 2x, coarse box and receiver rewrite remain.
   - `shadowuniform 0`: removes far cascade extra caster lists and receiver bias; stability remains.
   - `shadowp0 0 shadowp1 0 shadowuniform 0`: leaves near 2x + coarse box + receiver rewrite + crop holds.
3. **Isolate near 2x**: compare stability on/off at `WWHD_SHADOW_SCALE=2` (High). At High, base = 2,
   so stability on has `nearScale = min(2, 4) = 2` and stability off has `nearScale = 2`; both near
   maps are 2048 and both images are 2048x2048x3. The remaining delta is the mask-side stability work
   (coarse box + receiver rewrite; P0/P1 are off and mode-2/near crop holds are inert with
   `switchShadowUniform=0`; far `farCoverage` is CPU-side). At Original, stability on has near 2048 vs
   off 1024; the extra delta is the near 2x cost. At Fast (0.5), stability on has near 1024 vs off
   512. Coarse box and receiver rewrite are both gated by the same stability switch, so separating
   those two would need a temporary diagnostic switch later; the High-scale A/B at least separates
   near 2x from the mask-side work.
4. **GPU pass timings**: `WWHD_DK_GPU_PASSES` logs `[dk] GPU passes` every 5 s. The custom marks cover
   `shadow moments fill`/`mips` (P3 only); for stability without P3 the cost is in game draws (shadow
   map draws and the mask pass), so compare frame time and the busy/idle figures. The overlay's
   `GPU BUSY` is `behindPct` (`backend.cpp:1245`), i.e. frame pacing, not hardware utilization; it still
   indicates the GPU is the bottleneck.
5. **Controls**: `WWHD_DK_DEPTH_COMPRESSION=0`, `WWHD_DK_GPU_PASSES=0`, `shadowuniform 0`; check
   `[dk] surfaces` uploads/evictions and image heap figures for the 24 MiB vs 6 MiB shadow map image.
6. **Crop hold check**: read `[shadow-crop]` logs for held side vs need; if the held side is much larger
   than the game's live crop, more casters may be rendered into the shadow map. Compare shadow-map draw
   counts/`[dk]` stats with stability on/off.
7. **Mask shader log**: `[shadow-filter]` logs the active tap counts and flags:
   `near %d px (%d taps x %d rows, %.2fx), middle/far %d px ... coarse box %s ... per-tap bias %s ...`.
   Toggling stability recompiles the mask variant and logs the new configuration.

### What can be removed from Shadow stability improvements

Goal: find parts of the stability switch that either do nothing or are not needed for the temporal
stability fix (the moving edge wave/crawl), so they can be deleted or detached to reduce the cost of the
switch.

#### Confirmed dead / no-op code

- **`fixed_axis` / `fixed_kernel` branch** (`area_sample.h:1082-1083`, `1425-1460`): `fixed_axis` is
  ignored with `(void)fixed_axis;` and `const bool fixed_kernel = false;` is hard-coded. The
  `if (fixed_kernel)` fixed map-axis kernel branch is never emitted. P0's fixed map-axis kernel does
  not run. Deleting the parameter, the dead branch and the `fixed_kernel` constant changes no runtime
  behavior.
- **`per_tap` bias when Consistent shadow detail is off** (`area_sample.h:1084`):
  `per_tap = coarse_box && receiver_bias && per_tap_bias`; `receiver_bias` is `shadow_uniform()`.
  With `switchShadowUniform=0` (current), P0's per-tap bias is false even if P0 is on; the generated
  `wwhdPerTapBias` constant is false and the branch is dead-code eliminated. It contributes nothing to
  stability in the current configuration.
- **`wwhdShadowProjDeriv` when P0 and crossfade are off**: the helper is emitted in the mask body but
  only used by the P0 analytic derivative path (`wwhdReceiverPlane`) and the near/middle crossfade
  projections. With P0=0 and `shadow_uniform=0`, it is unused; the shader compiler should remove it.
  Not a GPU cost, but codegen clutter.
- **`wwhdShadowReceiverBias` / `grad` when `receiver_bias` is false**: the function is emitted, but
  with `shadow_uniform=0` the `wwhdReceiverBias` branch is false and `grad` stays zero; the branch is
  dead-code eliminated. Not a GPU cost; clutter.

#### Stability-gated features that are quality/bias, not temporal stability

- **P1 full-resolution mask chain** (`surfaces.cpp:811-816`, `shadow_full_mask() = stability && p1`):
  raises the 320x180/160x90 mask-chain levels to 2x (640x360/320x180). The comment says it removes the
  coarsest 4x screen-grid stair steps; that is a spatial resolution/quality improvement, not the
  moving-edge stability fix (the crop snap, receiver rewrite and coarse box address the wave/crawl).
  When enabled it costs 4x pixels on those two mask-chain passes. Candidate to detach from the
  stability switch (or remove from stability) if the user does not use it. Currently off
  (`switchShadowP1=0`), so it is not part of the current cost.
- **P0 per-tap bias** (`per_tap` above): a bias/acne fix, not temporal stability; only active with
  Consistent shadow detail. Candidate to detach/remove. Currently off.
- **P0 analytic derivatives** (`area_sample.h:803-818`, `wwhdReceiverPdX/PdY`): makes the shadow
  footprint continuous per pixel instead of per 2x2 quad; this is a stability improvement (reduces
  footprint jumps), so keep if P0 is kept. Currently off.
- **P0 fixed map-axis kernel**: dead (above).

#### Stability features that are inert in the current configuration

- **Mode-2 middle/far crop side/depth holds and near fit snap**: `uniformStability = shadow_uniform() &&
  shadow_stability()` (`interp_fx.cpp:3643-3648`). With `switchShadowUniform=0` (current), these are
  off even when stability is on; the `g_crop_state` is cleared. They only help when Consistent shadow
  detail is on. If the user never uses Consistent shadow detail, these stability sub-features
  contribute nothing in that configuration; they could be decoupled from stability or left as a
  dependency. Note: the far cascade `farCoverage = farActor && shadow_stability()` still runs, so far
  crop coverage is active even with `switchShadowUniform=0`.
- **Receiver bias / per-tap bias**: gated by `shadow_uniform()`; inert with `switchShadowUniform=0`.

#### Costly active stability features that likely do contribute (do not remove without A/B)

- **Near shadow map 2x** (`surfaces.cpp:817-840`): the largest suspected cost (4x near shadow map
  pixels/depth writes, 24 MiB vs 6 MiB image). It contributes near shadow resolution/stability; it is
  not "does nothing". If it must be reduced, consider making the near 2x optional/scale-dependent, not
  deleting the stability fix. Needs the High-scale A/B to quantify.
- **Coarse box filter** (`area_sample.h:1531-1547`): the core fix for moving edge teeth on small
  footprints; it contributes to the stability issue. However, `wwhdShadowBox5` is a 3x3 loop = **9
  taps**, while the comment calls it a "fixed 5-texel tent". The 4 corner taps may be removable if a
  true 5-tap cross (center + 4 neighbors) preserves the stability fix; this is the best
  performance-saving candidate that may not lose the stability benefit. Needs a visual A/B.
- **Receiver rewrite** (`area_sample.h:735-832`): the core fix for the corner/ray mismatch that caused
  the screen-fixed wave; it contributes to stability. It adds 8 `texelFetch` while the game's original
  `textureGather` remains. Whether the gather is still needed after the rewrite's overrides is worth
  checking; if it is fully overridden, removing it could save 4 depth texels per mask pixel. This is a
  research item, not confirmed; do not remove without checking all uses of the gather result.
- **Far coverage** (`farCoverage = farActor && stability`): far cascade full-slice crop; CPU-side,
  helps far shadow pop/slide; keep.
- **Fixed bias reference** (`fixedReference = stability`): CPU-side; helps bias breathing; keep.
- **Coarse box far 4-tap `wwhdShadowBox`**: contributes to far small-footprint stability; likely keep.

#### Quick removal table

| Item | Status | Recommendation |
|---|---|---|
| `fixed_axis` / `fixed_kernel` branch | Dead: ignored parameter, hard-coded false | Delete; no behavior change |
| P1 full-resolution mask chain | Quality/resolution, not temporal stability; costs 4x pixels when on | Detach from stability or remove from stability; currently off |
| P0 per-tap bias | Bias/acne fix, only with Consistent shadow detail; currently off | Detach/remove from stability if not needed |
| P0 fixed map-axis kernel | Dead (part of `fixed_axis` above) | Delete with the dead branch |
| Mode-2/near crop holds/snap | Inert with `switchShadowUniform=0`; only useful with Uniform on | Decouple/document; not part of current cost |
| `wwhdShadowBox5` corner taps | 3x3 = 9 taps, comment says "5-texel tent" | Test a true 5-tap cross; likely removable if visual matches |
| Game's `textureGather` in mask | Possibly redundant after receiver rewrite | Investigate all uses before removing |
| Near shadow map 2x | Active, costly, contributes to near quality/stability | Quantify with High-scale A/B; make optional if needed |
| Receiver rewrite | Active, core stability fix | Keep |
| Coarse box near/middle/far | Active, core stability fix | Keep core; test reducing taps |
| Far coverage / fixed bias reference | Active, CPU-side, helps stability | Keep |

### P3 adds on top of stability (secondary)

1. **Moment fill pass** (`backend.cpp:1498-1543`):
   - 2 layers x 512x512 = 524,288 fragments.
   - Each fragment samples D16 R16_UNORM and writes RGBA32F (16 bytes/texel).
   - Writes 8 MiB/frame (2 x 4 MiB) plus 2 fullscreen draws, 2 render-target binds, 2 UBO stream
     allocations, 2 texture binds, 2 shader binds.
   - Runs every frame the mask draws, even if the shadow map content did not change.
2. **Mip chain** (`surfaces.cpp:1592-1606`, `backend.cpp:1544-1546`):
   - 2 layers x 4 blits = 8 `dkCmdBufBlitImage` calls per frame (512->256->128->64->32).
   - Reads/writes roughly 2.7 MiB/frame.
   - `blit_moment_proto_mips` calls `sync_transfer_begin(true)` (always a `DkBarrier_Full` before the
     blits) and `transfer_end()` (a `DkBarrier_Full` after). `sync_transfer_begin`/`sync_transfer_end`
     are in `gpu_sync.cpp:236-247`; `transfer_end` is `surfaces.cpp:450-453`.
   - The fill pass also has `sync_barrier(DkBarrier_Fragments, Image, ReadAfterWrite)` before and after
     it (`backend.cpp:1500`, `1544`). So P3 adds 4 barriers per frame (2 Fragments + 2 Full) plus 8 blits.
   - Full barriers wait for both the 3D and copy engines; they serialize the moment fill, the 2D blits
     and the mask draw, and can stall the GPU pipeline.
3. **Moment image memory**:
   - 512x512 x 2 layers RGBA32F with 5 mips = ~10.7 MiB (base 8 MiB + mips ~2.7 MiB).
   - The D16 middle/far layers are 1024x1024 x 2 x 2 bytes = 4 MiB. The moment map is ~2.7x larger in
     memory and 8x larger per texel.
   - It is allocated in the image heap (`create_moment_image`), so it reduces image-heap headroom and can
     cause texture eviction/upload churn. It also does not fit in the Switch GPU cache, so mask samples
     miss cache and go to DRAM.
4. **Mask shader moment lookup** (`area_sample.h:895-906`):
   - `textureGrad` on a `sampler2DArray` of RGBA32F with `maxAnisotropy = 4`, `mipFilter = Linear`,
     `lodClampMax = 4`.
   - The mask shader does up to two shadow lookups per pixel (`wwhd_s1`, `wwhd_s2`, mixed 0.8/0.2;
     the second is skipped when `wwhd_q2 == wwhd_q1`; `area_sample.h:1217-1220`, `1272-1276`). For
     middle/far pixels both go through `wwhdShadowMomentLookup`; the near/middle crossfade alternate
     lookup can add another moment lookup for middle pixels.
   - The mask pass is 640x360 = 230,400 pixels (P1 raises the downsample levels, not the primary pass).
   - Each moment lookup is an anisotropic trilinear sample of 16-byte texels. Worst case: 4 aniso taps x
     2 mips x 4 texels x 16 bytes = 512 bytes per lookup, 1 KiB per pixel for two lookups. Even at one
     mip, 4 aniso taps x 4 texels x 16 bytes = 256 bytes per lookup, 512 bytes per pixel.
   - The D16 compare path uses 2-byte D16 with hardware PCF and a fixed 3x3 box (9 taps x 4 texels x
     2 bytes = 72 bytes per lookup, 144 bytes per pixel) or a 5-texel tent. The moment path can use
     ~3.5x-7x more texture bandwidth per middle/far pixel.
   - At 230k mask pixels, if most pixels are middle/far, this is tens to hundreds of MB per frame; at
     30 fps that is multiple GB/s of texture traffic, plus cache misses. This is the most likely dominant
     GPU cost.
5. **Moment visibility ALU**:
   - `wwhdMomentVisibility` + `wwhdShadowReceiverBias` + singular-value math (`sqrt`, divisions, clamps)
     per lookup, twice per pixel. ALU is usually cheaper than texture bandwidth on Maxwell, but it adds
     up.
6. **State/pass disruption**:
   - `shadow_moments_frame` calls `forget_state()` before and after the pass (`backend.cpp:1499`,
     `1548`), forcing the mask draw to rebind its state.
   - `gpu_pass_mark("shadow moments fill", ...)` and `gpu_pass_mark("shadow moments mips", ...)` add
     timestamp marks when `WWHD_DK_GPU_PASSES` is on (default on unless =0).
   - `commit_descriptors()` is called every frame (`backend.cpp:1517`), but it is cheap when no
     descriptors are dirty (`descriptors.cpp:208-213`).
7. **Depth-compression interaction**:
   - The D16 shadow map is a `DkImageFormat_Z16` depth image (`formats.cpp:42`), with hardware depth
     compression on by default (`WWHD_DK_DEPTH_COMPRESSION=1`). The moment fill views it as a color
     `DkImageFormat_R16_Unorm` 2D view (`backend.cpp:1507`). Reading a compressed depth surface as color
     may force decompression or a slower path. This is a hypothesis to test with
     `WWHD_DK_DEPTH_COMPRESSION=0`.
8. **RGBA32F 4th channel unused**:
   - The fill writes `vec4(z*w, z*z*w, w, 0)`; the 4th channel is always 0. RGBA32F is 16 bytes/texel;
     25% of the moment image bandwidth is unused. The design doc chose RGBA32F for MSM's 4 moments; the
     VSM implementation only needs 3 channels. (Precision constraints still apply; this is a bandwidth
     observation, not a drop-in format change.)

### Why the overlay may say "GPU load" high

The overlay's `GPU BUSY` percentage is `behindPct` (`backend.cpp:1245`), i.e. the share of frames where
the GPU is still behind, not a hardware GPU utilization counter. It still indicates the GPU is the
bottleneck, but for per-pass cost use `[dk] GPU passes` (timestamps every 30th frame, logged every 5 s
when `WWHD_DK_GPU_PASSES` is on). The moment pass marks are named `shadow moments fill` and
`shadow moments mips`; the mask draw is part of the game draws. Compare those pass times with P3 on/off.

### Additional P3 experiments (secondary)

1. **GPU pass timings**: with `WWHD_DK_GPU_PASSES` on, read `[dk] GPU passes: ...` and compare
   `shadow moments fill` and `shadow moments mips` against the frame/draw time. If the fill/mips are
   small but the frame time jumps, the mask shader's moment sampling is the cost. If the fill/mips are
   large, the fill/blits/barriers are the cost.
2. **Depth compression**: add `WWHD_DK_DEPTH_COMPRESSION=0` to `settings.ini [dev]` and repeat C. If P3's
   cost drops, the R16_UNORM view of the compressed D16 depth image is a factor.
3. **Shadow scale**: repeat C at `WWHD_SHADOW_SCALE=0.5`, `1`, `2`. The moment image stays 512, so the
   fill/mip cost is constant; the D16 read and mask sampling change with scale. This helps separate
   fill/mip cost from mask sampling cost.
4. **Crossfade off**: `shadowuniform 0` with P3 on. If the cost drops, the second/alternate moment lookup
   is significant.
5. **Image heap pressure**: compare `[dk] surfaces` uploads/evictions and image heap figures with P3 on
   vs off. If P3's 10.7 MiB image causes extra texture uploads/evictions, that is an indirect P3 cost.
6. **GPU pass marks off**: `WWHD_DK_GPU_PASSES=0` to confirm the timestamp marks themselves are not a
   meaningful part of the cost (they should be small, but it is a quick control).

---

## Summary of likely root causes

| Issue | Most likely cause | Evidence | Quick confirmation |
|---|---|---|---|
| Wobble/deform | 512-capped moment map point-sampled from 1024/2048 D16; parity flip on 1-texel crop snap; aliased mips | `backend.cpp:1470`, `1495`, `1530`; `shadow_moment_fsh.glsl:12`; `surfaces.cpp:1592-1606`; crop snap in `interp_fx.cpp:3747-3793` | Fast (0.5) vs Original (1) vs High (2): wobble should be much worse at Original/High |
| Wobble/deform | 2-moment VSM light bleeding/variance changes with footprint; FP32 variance cancellation | `area_sample.h:884-893`; design doc `docs/shadow-system-rewrite.md:108-122` | Compare with MSM/ESM later; check if edges lighten/deform as distance/angle changes |
| Wobble/deform | View-dependent aniso 4x/trilinear mip filtering reintroduces footprint changes; LOD clamp at 32x32 | `backend.cpp:1576-1593`; `area_sample.h:895-906`; mips stop at 32 in `create_moment_image` | `shadowp0 0`/`shadowuniform 0`; compare far distances where LOD clamps |
| High GPU load (stability) | Near shadow map 2x: 4x near pixels/depth writes; image 24 MiB vs 6 MiB; near layer 8 MiB vs 2 MiB | `surfaces.cpp:817-840` | Compare stability on/off at `WWHD_SHADOW_SCALE=2` (near 2048 in both) vs Original; `[dk] surfaces` uploads/evictions |
| High GPU load (stability) | Coarse box filter: near/middle 9-tap box5 for `smax <= 4`, far 4-tap box; two lookups -> 18/8 taps vs 2 single taps | `shaders_dk.cpp:1523-1528`; `area_sample.h:1531-1547` | `shadowstability 1` vs `0` with P3 off; `shadowp0 0`/`shadowp1 0` do not remove it |
| High GPU load (stability) | Receiver rewrite: 8 `texelFetch` + normal/derivative ALU per mask pixel; game's `textureGather` remains | `shaders_dk.cpp:1498-1502`; `area_sample.h:735-832` | `shadowstability 1` vs `0`; `shadowp0 0` removes only the analytic block |
| High GPU load (stability) | P1 full-resolution mask chain: 4x pixels on 320x180/160x90 mask-chain passes (currently off: `switchShadowP1=0`) | `surfaces.cpp:811-816` | `shadowp1 0` with stability on |
| High GPU load (stability) | P0 analytic derivatives/per-tap bias: extra ALU per mask pixel; no tap-count change (`fixed_kernel` dead) (currently off: `switchShadowP0=0`) | `area_sample.h:803-818`, `1082-1084` | `shadowp0 0` with stability on |
| High GPU load (stability) | Crop holds: held side can be larger than the game's tight crop, so more casters may be rendered; mode-2/near holds are inert with `switchShadowUniform=0`, far `farCoverage` still runs | `interp_fx.cpp:3524-3546`, `3643-3648`, `3767-3796` | `[shadow-crop]` logs and shadow-map draw counts; note `switchShadowUniform` dependency |
| High GPU load (confound) | Consistent shadow detail (`shadow_uniform`, independent of stability): far cascade extra caster lists (currently off: `switchShadowUniform=0`) | `interp_fx.cpp:4022-4040` | `shadowuniform 0` control |
| High GPU load (P3) | Mask shader moment sampling: up to 2 lookups/pixel, RGBA32F 16 B/texel, aniso 4x + trilinear mips | `area_sample.h:895-906`, `1217-1220`, `1272-1276`; `backend.cpp:1576-1593` | GPU pass timings; `shadowuniform 0`; compare C - B |
| High GPU load (P3) | Moment fill + 8 mip blits + 2 Fragments + 2 Full barriers per frame; fill runs every frame | `backend.cpp:1498-1546`; `surfaces.cpp:1592-1606`; `gpu_sync.cpp:236-247` | GPU pass timings for `shadow moments fill`/`mips`; compare C - B |
| High GPU load (P3) | 10.7 MiB RGBA32F moment image (cache misses, image heap pressure) | `backend.cpp:1423-1459`; `backend.cpp:1576-1593` | `[dk] surfaces` uploads/evictions; image heap figures |
| High GPU load (P3) | Reading compressed D16 depth as R16_UNORM color view | `backend.cpp:1507`; `formats.cpp:42`; depth compression default | `WWHD_DK_DEPTH_COMPRESSION=0` A/B |

## Suggested order of investigation (still no implementation)

1. Run the stability A/B first: `shadowstability 0` vs `shadowstability 1` with `shadowp3 0`, at stock
   clocks, and capture `[dk] GPU passes` and `[dk] surfaces` lines. This is the user's observed cost.
2. Confirm P0/P1/Uniform stay 0 (they are already 0 in the current settings) and run the High-scale
   A/B (`WWHD_SHADOW_SCALE=2`) to separate the near 2x cost from the mask-side stability work (coarse
   box + receiver rewrite + crop holds). If P0/P1/Uniform are ever turned on, A/B them separately.
3. Run the scale A/B (Fast/Original/High) for issue 1. If Fast is clean and Original/High wobble, the
   512 cap + point sampling is confirmed as the primary cause.
4. Only after those results, decide which direction to prototype: for stability performance, the near
   2x cost, the 9-tap coarse box, the 9-fetch receiver rewrite, and P1 are the first candidates; for
   issue 1, proper 2x2 box downsample / 1024 moment map / MSM or improved VSM, and cheaper moment
   sampling (aniso 1x, single lookup, 3D mip downsample instead of 2D blits with Full barriers, caching
   when the shadow map is unchanged).
