# Sun shadow system (Switch port): current reference

Status: **Shadow mode radio** as of 2027-01-01 (`kTransVersion` 88; min-depth LOD map removed in
all modes; P0 removed 2026-12-29). The Dev tab's saved three-way **Shadow mode** radio selects
**Current shadow stability** / **New: staircase motion fix** (default) / **Off**
(`switchShadowMode`, debug `shadowmode`). Both Current stability and New run the shared stability
baseline (`render::shadow_stability()`), and New additionally gates the staircase-motion fix
(`render::shadow_motion_fix()`): the near cascade (cascade 0) uses the fixed sun-axis light view
instead of the game's camera-relative mode-1 view, while keeping its tight fitted projection;
its held extent/translation/depth snap then locks the near map's world texel grid (see
[shadow-staircase-motion-fix-plan.md](shadow-staircase-motion-fix-plan.md)). The Deko mask chain
(Gaussian and downsample/enlarge levels) is the game's chain in every mode; the earlier raw-primary
mask bypass was rejected and removed. Off is the game's stability-off path. The camera-independent
fundamental fix plan is in
[shadow-middle-far-stability-ideas.md](shadow-middle-far-stability-ideas.md) §9. The Picture tab
has two shadow options:

- **Shadow maps** (`0.5x` / `1x` / `2x`, saved as `switchShadowScale`; default Original) - guest
  always thinks 1024; host allocation scales, with per-layer effective widths.
- **Consistent shadow detail** (`switchShadowUniform`, default on) - the shared continuity
  option: near/middle mask crossfade, caster-bias scaling, receiver-plane bias on layers 0/1
  (and far under it), far world/extra caster lists, and it is required together with the Dev
  stability switch for the near/middle crop/depth holds.

Dev tab (behind **Show developer options**) has the saved three-way **Shadow mode** radio:
**Current shadow stability** / **New: staircase motion fix** (default) / **Off**; debug server
`shadowmode [stability|new|off]`. Current stability and New share the stability baseline: static
near-only 2x resolution, full-slice mode-2 crop geometry with side/depth holds and grid anchor,
near mode-1 x/y extent hold/grid snap/depth hold, coarse/fixed lookup boxes, primary-mask
receiver center-depth/normal fix, and footprint-eigen-axis bounded anisotropic kernel (fixed
5-tap cross below its threshold; middle/far strength x1.5 normal blur). New additionally freezes
the near cascade's light-view axes to the fixed sun-axis view (`hook_027987BC` sets cascade 0's
matrix mode to 2 before `updateShadowSurface`; `hook_027C8270` maps the near context back to the
mode-1 tight fit so the held extent/grid/depth snap act in fixed light space). Off restores the
game's path before those fixes. The old
`switchShadowStability` key is read-only migration (`0` -> Off, `1` -> New); the old min-depth
LOD map and its `switchShadowLod`/`WWHD_SHADOW_LOD`/`shadowlod` controls were removed in all
modes (2027-01-01). It also has one saved default-on toggle active in Current stability and New:

- **Shadow P1: final-resolution mask chain** is always on as part of the stability baseline
  (Current stability and New; inert when Shadow mode is Off): renders the 160x90/320x180 downsample
  levels of the 640x360 sun-shadow mask chain at 2x, so lit materials sample a 640x360 mask instead
  of 320x180 (primary pass stays 640x360; full 2x primary failed the perf gate at ~-28-31% fps).
  Final-level scaling cost: Outset village 27.92 -> 27.80 fps (-0.4%). The old
  `switchShadowP1Mask` key is inert and never read; the Dev checkbox and `shadowp1` debug command
  were removed.

P0 (flat-angle stability: analytic receiver-plane footprint, fixed map-axis kernel, per-tap receiver
bias) was removed on 2026-12-29: it had no conclusive visual effect and cost performance. The old
`switchShadowP0`/`shadowp0` controls are gone. Turning **Consistent shadow detail** off also
disables the stability crop/depth/near-grid changes for middle/near (static near-only 2x is gated
by Shadow mode alone) and restores the game's hard near/middle handoff/live crop side.

All removed options (**Shadow details** Default/Continuous/Continuous+/Detailed,
`switchShadowDistance`, `raw shadowdistance`; **Shadow filtering** `switchShadowFiltering`,
`raw shadowfilter`; Dev **Shadow fit** `shadowfit`; old **Shadow passes**/High) remain gone
and their settings keys are never read.

Related pages: [shadow-stabilization-plan.md](shadow-stabilization-plan.md) (active
stop-at-gate plan/acceptance), [shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md)
(flat/90° shimmer ideas), [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md)
(receiver fix), [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md)
(crop/hold/grid/bias research+history), [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md)
(original code review/filter history), [shadow-far-edge-waves.md](shadow-far-edge-waves.md)
(grazing footprint/trace), [shadow-near-middle-detail.md](shadow-near-middle-detail.md) and
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md) (detail/seam),
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md),
[shadow-near-gradient-blur.md](shadow-near-gradient-blur.md),
[shadow-middle-far-handoff.md](shadow-middle-far-handoff.md),
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) (removed
modes history), [shadow-multipass-rewrite.md](shadow-multipass-rewrite.md) (removed
four-cascade plan).

> Console state (2026-12-28, P0 build): `[shadow-filter] ... crossfade 10%, far crossfade off,
> coarse box on, receiver bias on, fixed axis on, analytic footprint on, per-tap bias on, 40500
> bytes`; mask compiled once on console (3893 ms, 0 failed); stability-off A/B compiled 35292
> bytes (1264 ms, 0 failed), restored on (0 failed). Offline DKSH/UAM compile of both rewritten
> variants: `compiled 1/1; failed: 0`. Host tests `area_sample: ok` (incl analytic math check),
> `shadow_crop: ok`. Reference perf run stock clocks CPU 1020 / GPU 384 / memory 1331 MHz:
> lava 28.25 fps, windfall 30.00 fps, dragonroost 29.80 fps (at/above reference 27.9/28.0/28.5).
> Console left in Outset village; player visual confirmation of flat/90° shimmer pending.

---

## 1. Player-facing resolution choices

| Choice | Factor | Host image | Effective layer maps | Notes |
|---|---:|---|---|---|
| Fast | 0.5x | 1024x1024 | near 1024, middle/far 512 | +5-7% fps busiest views; wavier edges |
| Original (default) | 1x | 2048x2048 | **near 2048, middle/far 1024** | static near-only 2x; array image/clear still 2048 |
| High | 2x | 2048x2048 | near 2048, middle/far 2048 | sharper; ~17-20% slower busiest views |

Factor clamped `[0.5, 2]` in `surfaces.cpp`/`set_shadow_scale`. Guest always sees 1024x1024;
host image allocated at largest layer scale (`nearScale=min(2, factor*2)`, `baseScale=min(2,
factor)`), 3 layers D16 (`format 5` guest => `DkImageFormat_Z16`), one mip. Middle/far render
at `baseScale` into lower-left sub-rect of each layer; mask scales their UV by
`basePixels/allocationPixels`. Near renders at `nearScale`. Array not resampled on scale
change (`keepContents && !is_shadow_map`).

---

## 2. Game pipeline (ported)

All paths in HD renderer `hdLayerShadow_c` (`decomp/wwhd_src/hd/hd_layer_shadow.cpp`) on
`agl::CascadeShadow`.

- **Layout**: `constructLayerShadow`/`initializeLayerShadow`: `mCascadeCount=3`, resolution
  1024x1024, `mDistance=80`, `mFadeDistance=3`, initial distances `(1400,1600,3900,4100)`,
  scales `(0.5,2,4,2)`, bias params `(1.25,1.75,0.001,0.0001)`, depth bias `-0.2`; per-stage
  tuning from 18-float `sLayerShadowTuning` block.
- **Ranges**: `calculateShadowRanges`/`drawShadowPass`:
  `middle = clamp(2.5*|eye-target| - 4*heightAdjustment, 300, 1000)`,
  `far = middle + clamp(2.5*(middle-30), 500, 2500)`, `near=30`, `depth=14000`,
  `heightAdjustment=clamp(-2*height,-100,900)`, `height=mHeight+mHeightOffset-70`
  (`hdShadowCamera_l +0x280/+0x7CC`). Typical `30/1000/3425/14000` (often drifting e.g.
  middle 420 -> far 975). Demo/event cameras can hard-code ranges. Splits stored
  `mCascadeCount +0x254`, array `+0x264`, depth `mpDistances[count]`.
- **Casters**: `drawShadowCascade` (`02737D54`) draws model list all cascades; cascades 0/1
  also world/extra/opaque/translucent/effect/last. Retail Default leaves cascade 2 models-only
  (`sLayerShadowDrawExtraCascades` `0x101F89DC` off). Under **Consistent shadow detail** port
  sets that flag during shadow pass so cascade 2 draws same lists as middle.
- **Caster depth bias**: one state per surface before cascade loop:
  `setShadowDepthBias(mFadeDistance=3)`, `setShadowDepthSlope(mDistance=80)` (3/80 normalized
  depth), applied to all cascades; world reach scales with cascade texel/depth span.
- **Matrices/mode**: `drawShadowPass` size 2 builds three matrices; size 0 calculates ranges,
  configures surface, copies matrices/distances/fades into environment, applies bias, draws.
  Cascade 0 projection mode 1 (game fit, no square crop); cascades 1/2 mode 2 (cropped
  projection with `mCropEnabled`), square side = frustum slice 3D diagonal (`mDiameter`,
  `ctx+0x10C`), origin snapped by `geometry::quantizeDown` (`027C81E8`). Port switches retail
  far mode 1 -> 0 (view mode 2) via `stabilize_far_cascades`.
- **Mask/prepass**: 960x540 screen-space pass (scales with internal resolution) builds G of
  light buffer. Each pixel gathers 2x2 scene depth, rebuilds view position/normal, moves
  receiver along normal by `20*(1-|N.L|)^9` world units, selects cascade from three split
  thresholds (hard per-pixel in original, port adds crossfade), reconstructs shadow UV/depth,
  applies screen-space-hash dither in normalized shadow UV (amplitude `0.01*uf[19].x`; port
  measured `mNoiseWidth=0` so dither offsets zero and two compares coincide), does two
  hardware depth-compare lookups weighted 0.8/0.2, far fade from `uf[18]`. Mask shader
  `PS 44D3BF00` (2112 bytes on Switch), output `vec4(R4i.x,R4i.y,R4i.z,R4i.x)` (G shadow,
  B normal softness).
- **Mask chain**: primary mask blurred in place with 3-tap screen Gaussian (`mBlurWidth<6`,
  ~1.36 texels), optionally AO, then half/quarter blur; lit materials sample. Shadow depth
  maps one mip, no hardware LOD/aniso; compare sampler linear 2x2 PCF only
  (`descriptors.cpp` excludes anisotropy for compare). Game's `ShadowMap::filterDepthTexture`
  VSM path unreferenced in this build.
- **Mask inputs/uniforms**: block from `ShadowPrePass::updateUniforms` (`0278FF3C`): field 4
  `convertedView`, field 6 `combined[3]` (12 vec4 = three 4x4 matrices; mask sees
  `uf_remappedPS[6..17]`), field 7 three split thresholds (`uf[1..3].x`, arbitrary slot order —
  count crossed; minimum = near/middle split), fields 11/12/13 far-fade start/end/inverse
  (game's values), fields 18/19 fade/noise. Environment keeps `mMatrices[3]`, `mDistances[4]`,
  `mFadeParameters[4]` (`+0x1D4`: near start, 1/(near end-start), far start, 1/(far end-start))
  for materials.
- **Two contexts**: `ShadowContext` per TV/GamePad surface (stride `0x5B4`), each own
  workspace/matrices/projection; hooks act per context.

Original source review/open questions: [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md).

---

## 3. Port hooks and stability fixes

Hooks in `tools/recomp/hooks.txt`:

| Address | Function | Port action |
|---|---|---|
| `02736C10` | `hdLayerShadow drawShadowPass` | calls `stabilize_far_cascades()`, updates bias scales, brackets pass with `g_in_shadow_pass` (also enables far world caster lists under consistent detail), restores split values, times `fprof::kShadow`, `shadow_trace::note_pass` on pass 0. |
| `027987BC` | `updateShadowSurface` (splits) | records cascade contexts for far detection; blends split distances on 60 fps blended passes; restores game values after pass for cull job. |
| `027FB678` | `uploadShadowEnvironment` (fade ranges) | blends cascade fade ranges on blended passes; restores after upload. |
| `027C8270` | `agl::shadow::configureProjection` | host map-texel origin snap; stability full-slice crop patch, side/depth holds, near mode-1 extent hold/grid snap; far coverage patch; trace rows. |
| `027C93A8` | cascade cull setup (in `interp.cpp`) | worker uses step's exact camera copy `mem::kFixShadowCam` on passes belonging to 30 Hz step; `WWHD_INTERP_CULL_ALL_CAMS=0` restores per-pass choice. |

Contract summary:

- **Far-cascade stability** (`stabilize_far_cascades`, `02736C10`): first pass scans MEM2
  `0x10100000..0x10200000` for 18-float tuning signature `(1000,300,2,2500,500,200,30,900,
  -100,2.5,200,1000,1700,70,1800,-1800,80,30)`; sets byte `base+0x4A` (`mOtherMode`) to 0
  (mode-2 texel-quantized projection); logs once; if missing logs `tuning block not found,
  retail fit kept`. `WWHD_SHADOW_STABLE=0` keeps retail fit for A/B.
- **Host map-texel origin snap**: guest passes `ProjectionDimensions_l{1024,1024}`; mode-2
  `quantizeDown(translate, dim/2)` steps in guest steps. Hook substitutes effective base width
  (middle/far) or near width (mode 1) for the call and restores; logs `[shadow-fit] map
  quantize 1024 x 1024 -> N px (host shadow map texel grid)`. At 1024 no-op. Records `B` row.
- **Stable full-slice crop/holds** (`gfx/shadow_crop.h`): mode-2 side = full-slice 3D diameter
  × 1.06, held per context on 8-step/octave ladder, growth headroom 1.25, shrink deadband 6
  steps (~41%) over 45 consecutive logic steps, never below need; depth span need =
  `max(slice.depth, slice.diameter)` (rotation-invariant), headroom 1.5, window 90 steps,
  patched centred on full-slice z bounds; crop centre = full-slice projected bounds centre
  snapped to world-fixed host-texel grid anchored at near-plane centre (`shadow_crop_update_anchor`/
  `shadow_crop_snap_center`); `mCroppedProjection` rows 0/1/2 patched before
  `mSecondProjection` composition; `mCropOrigin/Span` updated; game `mDiameter` restored after.
  Logs `[shadow-crop] ... crop side A -> B ...` / `depth span A -> B ...`, trace `B`/`C` rows.
  Gated by `stability = shadow_uniform() && shadow_stability()`.
- **Near mode-1 fit**: x/y extents held per-axis from full-slice projected bounds
  (`shadow_crop_apply_x/y`, near headroom 1.0 tight ladder, same 45-step window), x/y
  translation snapped to whole near host map texels (`shadow_crop_snap_ortho_translation`, side
  expansion `1+2/N` so snap can't clip fit), depth span held on rotation-invariant diameter
  need. Light-view axes still rotate with camera (game `GetProjectionWithView`).
- **Far cascade** (view 2): under stability now holds its crop side on the same
  rotation-invariant diameter ladder as middle (`shadow_crop_apply`; stops the far map
  re-rasterising continuously with camera/player movement, 2026-12-29), gets full-slice
  centre + held depth span (`farCoverage`, `78092bbf`), host-grid anchored; under
  **Consistent shadow detail** far slice uses middle's normalized bias scale and draws
  world/extra lists.
- **Depth quantization snap (2026-12-29):** all cascades snap the depth projection
  translation to whole D16 steps (`shadow_crop_snap_depth_translation`, `2/65535` clip z),
  so the 16-bit depth grid is world-fixed like the x/y host-texel grid and does not re-round
  continuously while the player moves.
- **60 fps split/fade interpolation**: on blended pass while `g_in_shadow_pass` and
  `split_blend_on()` (environment `WWHD_INTERP_SHADOW_SPLIT` not 0, interp bit 16), hooks read
  current splits (`+0x254/+0x264`) or fades (`+0x1D4`), keep per-surface/per-env `SplitRec`
  previous/current keyed by logic step under `g_split_lock`, linearly interpolate at display
  fraction `t<1`; fail closed on non-finite/>50% changes/camera cuts; write interpolated values
  for pass and restore exact game values after. Logs first 14 blends `[interp-fx] shadow split
  ...`. `fog_pin.cpp` uses `interp_fx::in_shadow_pass()`.
- **Shadow culling**: exact camera copy (`mem::kFixShadowCam`) for worker cull job on
  30 Hz/40 fps record passes; logs once if failed. (Interpolated splits still not passed to
  cull job — see flat-surface ideas PREP-13.)

### 3.1 Deko map allocation, clears, draws

`runtime/src/gfx/deko/surfaces.cpp`:

- `is_shadow_map`: `renderTarget && isDepth && format==5 && width==1024 && height==1024 &&
  slices<=3 && mips<=1`.
- `wanted_scale_uncached`: `base = min(g_shadowFrame,2)`; `nearScale = shadow_stability() ?
  min(2, base*2) : base`; `alloc=max(base,nearScale)`; sets three widths via
  `render::set_shadow_map_pixels/base/near` and `invalidate_shader_variants()` on change; logs
  `[shadow-map] shadow maps: near N, middle/far M, image A (player P)`; shadow targets excluded
  from content resampling/resize rules.
- Clear: entire allocated image per slice via `bind_whole` (thus 2048x2048x3 at Original; known
  cost to optimize, gate 6 in plan). Logs `[shadow-layer] shadow map clear: first N, M slices`.
- `render::shadow_map_pixels()` is set by deko; Vulkan/Metal/GL do not set it, so the hook/
  quantize fix is a no-op there until those backends expose their actual shadow map width.
- Draw path: host viewport/scissor scaled by `render::shadow_layer_scale(depthSlice)` (near:
  nearPixels/1024, middle/far: basePixels/1024) so middle/far render into lower-left sub-rect
  of 2048 layers; guest viewport not resized. Depth-only optimization (`WWHD_DK_DEPTH_ONLY`)
  runs empty PS for depth-only non-cutout draws (~185 of ~3700 qualified in recorded run).
  Shared-surface texture-cache optimization `WWHD_DK_TEX_SHARED_CACHE`. Shadow draws ~66% of
  all draws in busy views (~3670-4150 draws, ~534/cascade forest sample). `slot_depth_bias`/
  zcull handling covers depth-biased shadow draws (`WWHD_DK_ZCULL_BIAS_FIX`); near-plane clip
  disabled by game (`ZCLIP_NEAR_DISABLE`), casters behind light near plane clamped.

---

## 4. Mask rewrites and lookup filter

`runtime/src/gfx/area_sample.h` + applied in `deko/shaders_dk.cpp`. Mask variant key mixes
`shadow_map_pixels`, `shadow_base_map_pixels`, `shadow_near_map_pixels`, `shadow_uniform`,
`shadow_stability`; any width/option change calls `invalidate_shader_variants()` (drops draw
memos, keeps translated programs). `kTransVersion` currently **83** (history: 26 range guard,
27 coarse-box gate, 28 near-only 2x per-layer widths/UV ratio, 29 receiver bias, 30 limit
layers, 31 far crossfade, 32 far-side only, 33 disabled far crossfade, 34 receiver bias far,
35 2-LSB D16 floor, 39 base gathered depth, 40 center-bilinear receiver depth+normal, 41 fixed
5-texel box + duplicate-compare reuse, 42 analytic receiver footprint + fixed map-axis bounded
kernel + per-tap receiver bias [P0, removed at 83], 80 P3 removed, 81/82 min-depth LOD map,
83 P0 removed).

### 4.1 Normal-offset/gather sampling and receiver fix

- `rewrite_gather_rays` moves offset view rays R1/R2 to host-texel spacing when scene depth is
  upscaled (`wwhdGatherRay`), so rebuilt normal matches console at >1x internal resolution.
- `rewrite_shadow_receiver` (under **Shadow stability improvements**):
  mask draws 960x540 vs scene depth 1280x720; game takes one corner of 2x2 `textureGather`
  quad (`R4i.x`) paired with center ray and uses farthest of four gathered depths. At grazing
  angles a depth texel step is tens of world units; receiver lookup slides several shadow
  texels along view ray in screen-fixed 3-pixel pattern. Fix fetches 3x3 depth neighborhood
  with `texelFetch`, bilinear-interpolates center depth at mask pixel UV for `PV1iz`, rebuilds
  surface normal from center and +u/+v one-texel samples with exact rays, sign-matched to
  game normal. Keeps game normal offset/softness/cascade/fade math. Fail-closed if mask shape
  differs (logs `receiver center-depth rewrite not applied`). The P0 analytic receiver-plane
  derivatives were removed with P0. Details:
  [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).
- Unused padding uniform `uf_fragCoordScaleCompatPadding` (before `uf_tex0Scale`) exists for
  Vulkan `shadow_rims`; deko does not write it (potential runtime mask params path).

### 4.2 Built-in footprint-aware lookups

Applied to any 2112-byte sun mask `Fix::GatherRays` (always-on). Configuration selected from
effective map width (`shadow_filter_config`): `<=1024`: 8 taps, 2 minor rows, strength 1.00
(max line support 9 host texels); `>=2048`: 12 taps, 2 rows, 1.25 (max 13). The middle/far
(config `base`) kernel multiplies strength by `kShadowCoarseStrength` = 1.5 (1.50 / 1.875),
widening its normal blur for the same tap count (capped at `taps+1`); near is unchanged.

Generated helper `wwhdShadowWide`:
- computes `dx/dy` derivatives of undithered base UV `R127i.z/w` multiplied by `mapPixels`
  (derivative columns clamped to `taps+1`) with screen-space `dFdx/dFdy`; SVD gives `smax/smin`
  and the footprint major eigen-axis;
- `smax <= 2`: single `texture(t,p)` (game 2x2 compare) for non-box layers;
- `smax > 2`: bounded kernel along the footprint major eigen-axis: `taps` centers
  (`W=2+strength*(smax-2)`, spacing clamp `(W-2)/(taps-1) <= 1`) and `minorTaps` rows when
  `smin > 2`; support capped at `taps+1`; overlapping radius-1 bilinear PCF triangles keep
  support continuous; bounded tap budget;
- both game dithered compares are replaced by helper (`wwhdShadowWideD` explicit derivatives
  for crossfade alternate); layer `p.z`, compare depth, weights 0.8/0.2 remain game's.
- **Fixed kernels under Current stability and New (shared baseline)**:
  - near/middle (`p.z < 1.5`) use fixed 5-tap cross `wwhdShadowBox5` (center + 4 neighbours at
    +-1 texel) for `smax <= 4`, blending to the eigen-axis kernel over `smax 4..5`;
  - far (`p.z >= 1.5`) uses fixed 2x2 box (`wwhdShadowBox`, four bilinear compares at +-0.5
    texel) for `smax <= boxLimit-0.5` (`boxLimit=2+1/strength` = 2.67 for 1024 config), blending
    to the eigen-axis kernel over 2.17..3.17;
  - equal compare UVs (`mNoiseWidth=0`, both dithered compares same UV) reuse first filtered
    result (`all(equal(q2,q1)) ? s1 : ...`).
- **Shadow LOD** was removed on 2027-01-01 in all modes (little effect below `smax > 4`, latent
  parity bug, image/fill/barriers/sampler slot cost); middle/far use the full-res wide eigen-axis
  kernel above the fixed-box thresholds.
- **Near/middle crossfade** (`kShadowCrossfadeBand=0.10`, gated by **Consistent shadow
  detail**): around first split `min(uf[1..3].x)` ±10% smoothstep; computes both projections
  and derivatives unconditionally, samples alternate layer with same normalized-UV dither
  offsets via `wwhdShadowWideD`; alternate range guard requires `w>0`, UV and raw z in `[0,1]`,
  else keeps primary (prevents lit line along split on slopes); writes mixed result to both
  `R3i.x` and `R0i.x` preserving game `0.8/0.2 + farFade` tail. Split slot order trap: use min
  not `[1].x` (see [shadow-near-middle-implementation.md](shadow-near-middle-implementation.md)
  §6).
- **Far crossfade** (`kShadowFarCrossfadeBand=0.25f`) exists in rewrite but is **disabled in
  shipped shader** (`far_crossfade_fraction=0`, `kTransVersion` 33). Centered/far-side blend
  made cliff-wall shadows slide with camera distance and removed far actor shadows because
  maps did not share casters/crop/bias; see
  [shadow-middle-far-handoff.md](shadow-middle-far-handoff.md) §6. Re-enable only after far
  alignment plan.
- **Receiver-plane depth bias** (`wwhdReceiverBias`, gated by **Consistent shadow detail**):
  computes receiver shadow-space depth gradient `(gu,gv)` per effective shadow texel from
  footprint Jacobian and depth derivatives (crossfade alternate carries its own alt
  derivatives) and subtracts centre bias `min((|gu|+|gv|)*radius + floorBias, 0.005)` from
  `p.w` with radius 1.0/1.5/2.0/0.5*W; `floorBias=2/65535` (2-LSB D16 floor required with fixed
  world-space caster bias; degenerate Jacobian returns floor). Applies layers 0/1/2. The P0
  per-tap bias was removed.
- **Caster bias normalization** (`gfx/shadow_bias.h`, `update_shadow_bias_scales`,
  deko draw): under consistent detail `shadow_bias.h` atomics per slice; constant term from
  fixed world-space span reference `kShadowBiasReferenceSpan=790` under stability (fallback
  near-relative when stability off); slope term geometry-derived (`nearSlope=nearPixels/1024`,
  `middleSlope=near.texel/middle.texel*basePixels/1024`; fixed slope caused terrain-angle
  acne); far slice 2 uses middle's normalized scale under consistent detail (near/far ratio
  fell below D16 floor and caused uniform far darkening) and computes with base layer width;
  option off resets scales to 1 and leaves cascade 2 models-only. `[shadow-bias] reference ...`
  log once per mode change. Deko applies scales only to shadow-map draws keyed by depthSlice.
- **Flags**: `sLayerShadowDrawExtraCascades` (`0x101F89DC`) set during shadow pass under
  consistent detail so cascade 2 draws world/extra/opaque/translucent/effect/last; restored
  after.

Human-readable log:
`[shadow-filter] sun mask built-in footprint filter: mode new, near 2048 px (12 taps x 2 rows,
1.25x), middle/far 1024 px (8 taps x 2 rows, 1.50x), image 2048, 2 calls rewritten, crossfade 10%,
far crossfade off, coarse box on, receiver bias on, footprint eigen axis, normal offset off off,
diag 0x0, NNNN bytes` (variants: `coarse box off`, `far crossfade off`, `receiver bias off`).

Host tests: `runtime/tools/area_sample_test.cpp` covers config boundaries, eigen/SVD plan,
generated source shape/texture calls/normal-offset form/off config, crossfade/fail-closed,
coarse box/box5, near/coarse per-layer config+UV ratio, receiver center-depth/normal rewrite,
receiver bias floor.
Build: pinned zig C++20 (`zig c++ -std=c++20 -D_USE_MATH_DEFINES -UNDEBUG -Iruntime/src
runtime/tools/area_sample_test.cpp`). `runtime/tools/shadow_crop_test.cpp` tests slice
bounds/diameter/coverage/projection patch/grid anchor+snap/near fit holds (`ctest -R
shadow_crop`).

Known limits of the lookup/filter (do not treat as fixed):

- In shipped Default (near 2048/middle-far 1024), typical footprints at Outset failure view
  are `smax ~1.2-2.2` host texels/mask pixel. Coarse layers return fixed box for `smax<=2.17`,
  near/middle box5 for `<=4`; the eigen-axis wide kernel is above those thresholds. Remaining
  edge shimmer is screen-space mask sampling, mask-chain blur, fixed-kernel transition, or
  moving-caster coverage.
- Fixed tap count caps support at `taps+1` major (9/13) and `minorTaps+1` minor (3); extreme
  grazing/far beyond that remains under-covered (prefiltered visibility is documented research).
- P0 was removed on 2026-12-29 (no conclusive visual effect, cost performance); the old P0
  settings/debug/UI controls are gone.
- `mNoiseWidth=0` measured console 2026-12-23, dither zero; `mUse16Unorm`/D24 vs D16 remains
  open measurement question ([shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) 8.6).
- Near mode-1 light-view axes still rotate with camera view in **Current stability** and **Off**
  (`GetProjectionWithView`), so camera turns re-rasterise near map orientation there. **New**
  mode freezes those axes to the sun-axis light view and keeps the near map grid world-fixed.
- Flat/steep-angle (`surface ~90° to camera`) shimmer: the view-dependent filter, receiver
  reconstruction jitter, and 640x360 mask-grid resampling still make shadow shape depend on camera
  movement; the fundamental fix plan (camera-independent world-space filtering, stable receiver,
  band-limited visibility / higher mask resolution) is in
  [shadow-middle-far-stability-ideas.md](shadow-middle-far-stability-ideas.md) §9. Older collected
  ideas are in
  [shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md).
- Close-to-ground blocky staircasing (vanilla near magnification) addressed partially by
  static near-only 2x; dynamic near trigger and 4x near/detail map not implemented; see
  [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md).
- Far actor seam: middle/far crossfade disabled; far alignment (world casters + bias + depth
  hold) partially landed, far side hold/coverage and re-test of crossfade remain per
  [shadow-middle-far-handoff.md](shadow-middle-far-handoff.md).

---

## 5. Diagnostics and debug controls

| Control | Effect |
|---|---|
| Picture > **Shadow maps** (`switchShadowScale` 0.5/1/2) | live player option, saved |
| Picture > **Consistent shadow detail** (`switchShadowUniform` 1/0, default 1) | live player option, saved; gates near/middle crossfade, bias scaling, receiver bias, far world/extra lists; required with stability for crop/depth/near changes; toggle logs `[shadow] consistent shadow detail on/off`, invalidates shader variants |
| Dev > **Shadow mode** radio (`switchShadowMode` stability/new/off, default new; legacy `switchShadowStability` migrated 0->off, 1->new) | saved; selects Current shadow stability / New staircase motion fix / Off (game path); shared baseline in Stability and New: static near-only 2x, full-slice crop/holds/anchor, near mode-1 extent hold/grid snap/depth hold, fixed lookup boxes, receiver center-depth/normal; toggle logs `[shadow] mode ...`, invalidates variants |
| Shadow P1: final-resolution mask chain | always on in Current stability and New (inert Off); scales 160x90/320x180 mask-chain levels to 2x; old `switchShadowP1Mask` key inert, no Dev option/debug command |
| debug `shadowscale [0.5\|1\|2]` | live test, not saved |
| debug `shadowmode [stability\|new\|off]` | same as Dev radio, live not saved |
| debug `shadowuniform [0\|1]` | same as Picture A/B, live not saved |
| debug `shadowtrace [on\|off\|mark TEXT]` | diagnostic trace off by default; writes `[shadow-trace]` rows |
| env `WWHD_SHADOW_SCALE=0.5\|1\|2` | startup map scale override |
| env `WWHD_SHADOW_STABLE=0` | keep retail far fit vs mode-2 quantized |
| env `WWHD_INTERP_SHADOW_SPLIT=0` | disable 60 fps split/fade interpolation |
| env `WWHD_INTERP_CULL_ALL_CAMS=0` | restore per-pass cull camera choice |
| env `WWHD_MOD_ACTOR_SHADOW_PROOF=1` (+ `..._DRAW_FUNCTIONS=hex,...`) | mod actor shadow draw proof log `[mod_actor_shadow]` max 64 lines |

`shadowtrace` rows (`runtime/src/shadow_trace.{h,cpp}`; off = one atomic load per hook, no
picture change): `S` per active pass (layer/surface offsets, cascade count, fade/bias/
resolution, splits, environment fade/intensity, sun vectors/light params); `V` Link pos/angle/
speed and both cameras (`last_camera()` fields, shadow-layer game camera `+0x258/+0x264/+0x280
+0x7B4/+0x7C0/+0x7CC/+0x384`); `B` per `configureProjection` real-dim call (ctx, mode,
width/height, crop flag, game/need/used diameter, mapPx/nearPx/basePx, crop origin/span,
cropped matrix); `C` full-slice vs clipped-workspace crop centre/extents, full/held depth,
raw coverage ratio; `N` `mNoiseWidth` when it changes (measured 0); `M` per pass each
cascade view mode and uploaded 4x4 env matrix; `MARK/START/STOP` boundaries and wall/logic
step/pass.

Expected Default logs:
```
[shadow-map] shadow maps: near 2048, middle/far 1024, image 2048 (player 1.00x)
[shadow-filter] sun mask built-in footprint filter: near 2048 px (12 taps x 2 rows, 1.25x), middle/far 1024 px (8 taps x 2 rows, 1.00x), image 2048, 2 calls rewritten, crossfade 10%, far crossfade off, coarse box on, receiver bias on, NNNN bytes
[shadow-crop] 3B5A71CC crop side A -> B (game G, tight T, band far F)
[shadow-crop] 3B5A71CC depth span A -> B (need N, band far F)
[shadow] consistent shadow detail on/off
[shadow] stability improvements on/off
[shadow-fit] map quantize 1024 x 1024 -> 512 px (host shadow map texel grid)   (Fast/High only)
[shadow] far cascades: texel-quantized projection (tuning XXXXXXXX)
[dk] shadow map XXXXXXXX: 1.00 -> 1.00 (1024x1024 image)
[shadow-layer] shadow map clear: first N, 3 slices
```
No removed-mode `[shadow-distance]`/`[shadow-multipass]`/old crop `[shadow-fit]` lines or
removed option variants expected. Default `B`/`M` show cascade 0 mode 1, cascades 1/2 mode 2
with host map scale.

---

## 6. Addresses and offsets (retail RPX)

| Item | Address/offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `updateShadowSurface` / splits | `0x027987BC` |
| `uploadShadowEnvironment` / fades | `0x027FB678` |
| `ShadowPrePass::updateUniforms` | `0x0278FF3C` (weak stub remains) |
| cascade cull setup `updateShadowView` | `0x027C93A8`, worker child 10 `0278FEBC` |
| `agl::shadow::configureProjection` | `0x027C8270` (r3 ctx, r4 view, r5 mode, r6 `ProjectionDimensions_l*`) |
| `geometry::quantizeDown` | `0x027C81E8` |
| mode-2 crop origin/crop | `ctx+0x5A0` crop, `ctx+0x10C` diameter |
| `ShadowContext::mCroppedProjection` / `mCropOriginX/Y` / span | `ctx+0x284` / `0x5A4` `0x5A8` / `0x5AC` `0x5B0` |
| `ShadowContext` / `hdShadowView_l` stride | `0x5B4` |
| `mWorkspace.mCorners` (8×float3) | `ctx+0xAC` |
| `mTransform` / `mProjection` | `ctx+0x134` / `0x164` |
| `mCroppedAffine` / `mSecondProjection` | `ctx+0x1C4` / `0x2C4` |
| `hdShadowSurface_l::mCascadeCount` / `mpDistances` | `+0x254` / `+0x264` |
| `hdLayerShadow_c::mSurface` | `+0x610` |
| `hdLayerShadow_c::mResolution` | `+0x1BDC` (guest 1024x1024) |
| `hdShadowEnvironmentParameters_l::mMatrices` / `mDistances` / `mFadeParameters` | `+0x74` / `+0x174` / `+0x1D4` |
| `mCascadeScales` / `mBiasParameters` / `mDepthBias` | `+0x1E4` / `+0x1F4` / `+0x204` (unverified consumers) |
| `hdShadowView_l::mMode` | `+0x7C` |
| caster polygon offset (`mFadeDistance` / `mDistance`) | `layer+0x1B9C` / `0x1B98` (3/80) |
| `sLayerShadowTuning` 18-float block | MEM2 `0x10100000..0x10200000`; `mOtherMode` at `base+0x4A` |
| `sLayerShadowDrawExtraCascades` | `GD(0x101F89DC)` |
| `hdShadowCamera_l` height fields | `+0x280` / `+0x7CC` |
| `kFixShadowCam` guest slot | view 0x30 + projection 0x80 (`mem::fixed_slot`) |

---

## 7. Historical documentation index

Historical/research pages are retained as records (removed modes/options described there
are not current unless this page says so):

- [shadow-stabilization-plan.md](shadow-stabilization-plan.md) — active stop-at-each-gate
  plan and acceptance/status.
- [shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md) — flat/90°
  surface shimmer: collected untested ideas + prioritized new directions.
- [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md) — receiver
  center-depth/normal root cause, fix, verification and moving-thin-caster follow-up.
- [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) — consolidated
  middle-pass/crop/hold/depth/bias/grid stability research + implementation record (merges
  former middle-pass-plan).
- [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) — original Wii U pipeline/source
  review, mask semantics, v2 filter record, open questions.
- [shadow-far-edge-waves.md](shadow-far-edge-waves.md) — grazing footprint trace, filter-width
  experiments, LOD/prefilter fallback directions.
- [shadow-near-middle-detail.md](shadow-near-middle-detail.md) — near/middle detail mismatch
  root causes and options A-G.
- [shadow-near-middle-implementation.md](shadow-near-middle-implementation.md) — crossfade/
  tight-crop implementation, split-slot bug, bias follow-up, range guard.
- [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) — close-ground magnification
  analysis, N1-N10 directions, static/dynamic near resolution design+verification.
- [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md) — near gradient blur design,
  triggers/dynamic resolution interaction, padding uniform path.
- [shadow-middle-far-handoff.md](shadow-middle-far-handoff.md) — middle/far handoff analysis,
  failed crossfade disposition, far alignment proposal+landed pieces.
- [shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) — removed
  Shadow details modes/settings/layouts history + Low single-pass GPU research (merges former
  shadow-distance-plan).
- [shadow-multipass-rewrite.md](shadow-multipass-rewrite.md) — removed four-cascade plan,
  review and implementation notes.
