# Close-to-ground blocky shadow staircasing: directions and review

Status: **research and design record (2026-12-23; updated 2026-12-28)**. Player confirmed on
Outset reference save: camera close to ground -> ground shadow very blocky with visible
staircasing. **Vanilla issue** (remains with Dev **Shadow stability improvements** off and
**Consistent shadow detail** off). Sharpening **Shadow maps: High** (2x all maps) helps,
validating map-texel magnification. Static near-only 2x is implemented under stability; dynamic
trigger/blur not. Related: [shadow-system.md](shadow-system.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[shadow-near-gradient-blur.md](shadow-near-gradient-blur.md) (blur design),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md) (density/ideas),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md) (grazing footprint history),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (pipeline/review),
[shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md) (collected
flat/steep ideas). Test scene: Outset village/beach, camera lowest reachable height over ground
between Link and camera; no sea/title, no screenshots.

## 1. Confirmed / ruled out

- Stability off does not remove blockiness; consistent detail off too, so crossfade/bias scaling
  and range guard not cause.
- High maps helps -> near map texel magnification leading hypothesis.
- Remaining alternatives (older fixes, acne/mask) checked §2.3.
- Current footprint filter bypasses `smax<=2` magnified; coarse 3x3 box only middle/far under
  stability; near has no magnified-case filter.

## 2. Why close-to-ground camera makes shadow blocky

### 2.1 Magnification regime

Shadow map one depth per texel, compare sampler bilinear 2x2 PCF. Screen->shadow Jacobian J has
singular values `smax/smin`. `smax>2` = minified (filter widens along major footprint axis,
grazing/far waves). `smax<=2` = magnified (one shadow texel covers several mask/screen pixels);
single 2x2 bilinear compare of binary depth fields has 0.5 contour following texel grid ->
staircase; mask blur softens corners not grid period. Close camera reduces world size of ground
pixel moving near ground from ~1 texel/pixel into magnified regime; chase height direct control.

### 2.2 Cascade numbers at failure case

Default ranges: near `[30,middle]`, middle `[middle,far]`, far `[far,14000]`; `middle=clamp(2.5*
boom - 4*heightAdj,300,1000)`, `far=middle+clamp(2.5*(middle-30),500,2500)`. Low camera
`heightAdj` rises -> `middle=300`, `far=975`. Near mode1 rectangle; middle/far mode2 squares.

Outset trace (`build/verify_next2.log`, `hd_height=60`, middle~420, far~1395):
- near rect `cp[0]~0.002140`, `cp[5]~0.004326` -> side ~934 x ~462 world, ~0.91 x ~0.45 world/
  texel (anisotropic);
- middle mode2 side ~3286 at [420,1395] -> ~3.2 world/texel (game live square; stable side
  ~1.06x);
- low-camera min [30,300]/[300,975]: near diameter ~707 (mode2 equiv ~0.69 units/texel), middle
  diameter ~2296 (~2.24 units/texel).

Flat ground footprint per 960x540 mask pixel at distance d, camera height h, FOV60:
`footprint = ((h^2+d^2)/h) * 2*tan(30°)/540` world units. With h=60, near texels (0.91,0.45):

| d | footprint/mask px | near texels/px X/Y | shadow texel on screen px X/Y |
|---:|---:|---:|---:|
| 30 | 0.16 | 0.18/0.36 | ~7.6/3.8 magnified |
| 50 | 0.22 | 0.24/0.48 | ~5.6/2.8 magnified |
| 75 | 0.33 | 0.36/0.73 | ~3.7/1.8 magnified |
| 100 | 0.48 | 0.53/1.07 | ~2.5/0.9 X magnified, Y 1:1 |
| 150 | 0.93 | 1.02/2.06 | filter active (minified) |
| 200 | 1.55 | 1.70/3.44 | filter active |
| 300 | 3.34 | 3.66/7.39 | filter active |

Ground between camera and Link (~d30-100 at low camera) magnified 2-6x in near cascade, exact
blocky staircasing regime. At h=60 middle starts d>=300 where ground footprint ~3.3 world/mask px
larger than its ~2.2-3.2 texel => minified/filtered; middle secondary if camera looks down more
steeply/band smaller. At h=30 near ground magnified more (~4.7-9.5 screen px per texel at
d30..50). Exact camera height at failure should be traced; table is model.

### 2.3 Other mechanisms ruled out before resolution fix

1. **Shadow-map magnification silhouette (primary):** block size follows map texel size
   anisotropic near (0.91 x 0.45), halves at High maps.
2. **Ground self-shadow/acne:** ground caster in cascades0/1; wrong bias could give blocks not
   following silhouette, changing with sun/ground angle; check bias/normal probe not blind change.
3. **Receiver normal reconstruction/normal offset:** noisy normal gives scene-depth-texel blocks,
   not shadow-map texel; check reconstructed normal/offset magnitude and clamp/disable probe.
4. **Mask resolution/blur chain:** blocks stay screen-fixed when map scale changes; lower
   probability; compare block size vs shadow texel footprint.
5. **Older always-on fixes:** host origin snap/far mode2 only move/quantize grid; footprint
   filter inactive `smax<=2`; none explains magnified blockiness.

## 3. Review of earlier attempts

| Direction | What it does | Why cannot fix close-ground magnification |
|---|---|---|
| Stability crop/hold/depth/near snap (`79ad3cd`,`df12cfd`) | stabilizes map grid/scale/depth/near translation | changes where/when sampled not texels per magnified pixel; player confirmed issue with them off |
| Footprint filter (`area_sample.h`) | widens PCF support when `smax>2` | inactive magnified; widening blurs staircase costs near sharpness |
| Coarse-layer 3x3 box (`df12cfd`) | softens magnified middle/far | only middle/far gated stability; near not covered |
| Mipmaps/anisotropic filtering | prefilter minified maps | magnification reads mip0; anisotropy minification only; compare sampler no aniso anyway |
| Dither normalization | match penumbra world radius | `mNoiseWidth=0` console (`N` row) => no effect |
| Split/crop layout hold | keeps band/crop fixed | changes coverage/density not near texel count; wide layout previously worse |
| Blind normal-offset reduction/bias | changes receiver/caster offsets | may fix acne/patch branch not silhouette magnification; measure first |
| Temporal jitter/accumulation | averages sub-texel samples over frames | ghosting motion, reprojection cost, 30/60fps interaction; not first-line |

## 4. New fix directions (ordered impact/cost for close-ground near-shadow)

### N1. Near-cascade-only higher resolution / near detail map — recommended first experiment

Give cascade0 more texels without doubling 3-layer array: separate near shadow map 2048x2048
D16 (4x near texels) while middle/far stay 1024, or separate small near detail map covering short
distance around camera/Link (512/1024 over ~100-200 units). Near texel world size drops from
~0.45-0.91 to ~0.23-0.46 (2x map) or ~0.1-0.2 (detail) => magnified block period on screen drops
proportionally (h=60,d=50: ~3-6px -> ~1.5-3px at 2x or ~0.7-1.5px at 4x).

Cost/risks: near pass depth-only draws 4x pixels (16x for 4x); shadow pass was ~0.8-1.5 ms
total earlier, near draws world+actor+effect lists => measure with `perf_test.py` stock clocks.
Memory separate 2048 D16 ~8 MiB (near layer currently 2 MiB of 6 MiB array), 4096 ~32 MiB.
Renderer/shader: mask samples one `sampler2DArrayShadow` all layers; separate near map needs
second sampler/branch in mask or per-layer resolution support; footprint filter baked
`mapPixels`, dither world-width (inert `mNoiseWidth=0`), `shadow_bias.h` per-cascade texel metric
assume same map width; must become per-layer if near map differs. `raw shadowscale 2` (High) all
3 at 2x is quickest validation of resolution cause: if 2x all removes/halves blockiness N1
validated; if still shows, resolution alone not enough.

Review: most direct if diagnosis near-map magnification. Near-only 2x cheaper than High and
prototype to cost first; do not assume cheap, measure. Separate detail map N1b can be denser for
little memory but needs fourth pass/cull or separate caster list and mask branch/blend, second
step if near-only 2x insufficient.

### N2. Rectangular mode-2 crop for middle/far (zero GPU, low-risk companion)

Mode2 crop forced square of slice diameter; actual light-plane footprint anisotropic: side-lit
view (yaw ~100°, pitch ~-11°) full-slice extents ~2874 x 1626 vs square side ~3286. Patching
`mCroppedProjection` rows0/1 with per-axis held extents (full-slice bounds, 1.06 margin,
hold/headroom/anchor in `shadow_crop.h`) gives ~1.2x denser texels one axis, ~2x other for
middle/far at zero GPU. Reduces magnified middle/far blockiness when camera looks at middle
ground, general middle coarseness. CPU-only; risk orientation churn of extents: hold must use
rotation-invariant per-axis bound or coarse ladder/headroom else resizes return. Fully
rotation-invariant rectangle uses max-over-yaw width per axis (`shadow_crop_yaw_width` old),
tighter than 3D diameter but not as tight as instantaneous rectangle; measure both. Doesn't fix
near cascade already rectangular mode1. **Still unshipped** (flat ideas PREP-2).

### N3. Sub-texel silhouette reconstruction in mask (edge-fit PCF) — research prototype

Instead of bilinear interpolation of four binary compares, sample small neighborhood of shadow
compares for magnified near pixels (3x3/4x4 hardware compares), build local binary inside/outside
pattern for receiver depth, estimate local edge line (gradient/Sobel/least-squares/marching
squares), compute fractional coverage at receiver sub-texel position. Straight caster edge drawn
smooth sub-texel line rather than grid-aligned staircase without map memory increase.

Cost/risks: 9-16 texture compares per magnified near pixel (near cascade, `smax<=2`; near region
fraction of screen); shader cost measure. Binary neighborhood noisy thin foliage, alpha cutouts,
overlapping casters, corners; line fit can round corners/crawl if not weighted carefully; multiple
caster depths mean "inside" differs per receiver depth (binary compare handles, line fit across
different depth layers ambiguous). Fail closed/fallback to game compare for non-smooth
neighborhoods. Review: genuinely different sharpness-preserving magnification attack; research-
grade risk; prototype after N1 establishes resolution hypothesis and if near-only 2x too costly/
not sharp enough. **Still untested** (flat ideas PREP-3).

### N4. Screen-space contact/near-field ray-marched sun shadow — promising complement higher cost

In mask, receivers in near band (or only camera close to ground), march few steps from receiver
toward sun in screen space using scene depth/normal buffers, accumulate occlusion. Uses screen
resolution so visible near casters (Link, nearby rocks/bushes) crisp without shadow-map texel
staircase. Blend with shadow-map result (contact darkening or mask layer fading with distance).

Risks: per-pixel ray march (8-16 steps, maybe only near band) on 960x540 pass; depth-buffer-only
occlusion misses casters outside screen/behind camera, self-occlude without bias; thin foliage/
alpha cutouts not in depth buffer; blending double-darken/halos. Review: real complement for
"shadow between Link and camera" because casters on-screen, does not replace map for off-screen
casters, not free. Prototype only if N1/N2 insufficient or perf budget allows; keep near-field
overlay not replacement. **Still untested** (flat ideas PREP-17).

### N5. Coverage/MSAA shadow map (multiple sub-texel depths per texel) — reviewed not preferred

Store 2x2 depth samples per texel (or resolve 2x2 MSAA depth target into four channels) and
average four compares in mask = effectively 2x resolution each axis for silhouette coverage at
4x depth storage and 4 compare fetches/lookup. Same class as 2x map N1 but more shader work and
no hardware compare support for multisample resolve; dominated by N1. Reject unless per-layer
resolution impossible in deko and single packed map easier.

### N6. Prefiltered shadow visibility/moment shadow map (VSM/EVSM/MSM) — powerful heavy

Render caster depth moments into filterable RG16F/RGBA16F target (or separate near-only), filter
bilinearly/trilinearly, reconstruct smooth visibility in mask; filtered moments continuous so
edges don't show binary texel staircase at any magnification. Cost/risks: extra render target
format/pass, memory bandwidth, light bleeding overlapping casters/thin foliage, precision/artifact
tuning; large renderer change for problem N1 may solve cheaper. Review: real technique too large/
risky for first attempt Switch; fallback only if resolution/reconstruction fail. **Still
prepared fallback** (flat ideas PREP-8).

### N7. Receiver-side bias/normal-offset branch — cheap if acne not silhouette

If diagnostic §2.3 blocks are ground self-shadow/acne rather than caster-silhouette magnification,
adjust near caster bias (per-cascade world slope/units extending `shadow_bias.h` to near) or mask
normal offset/slope term. Low-cost zero-GPU but not magnification fix. Review: diagnostic first;
do not change bias/normal offset blindly (earlier near/middle work calibrated those; game values
look-defining). Partly covered later by receiver fix/fixed reference; normal-offset ablation
little change at steep angles.

### N8. Dynamic cascade layout/extra near detail cascade — larger layout change

Lower near split 300 minimum when camera low, or add short 4th contact cascade around camera/Link.
Lowering `middle` also lowers `far` (`far` tied to middle), so world/foliage beyond new `far` fall
into models-only far cascade and disappear unless cascade2 draws world (extra draws); 4th cascade
needs another shadow pass/mask layer. Separate small detail map N1b cheaper same idea. Review: do
not lower splits alone; trades blockiness for missing world shadows; detail map/near resolution
preferred.

### N9. Perspective/trapezoidal shadow map (non-uniform texel allocation) — reject for port

Perspective light projection/trapezoidal/light-space perspective mapping concentrates texels near
camera/ground instead of uniform slice; targets magnification without more total texels. Classic
PSM/TSM artifacts (caster clipping behind light, projection aliasing, cascade seams) and large
projection/cull/mask rewrite; not justified for one close-ground case on 30fps Switch. Reject
unless future generalized shadow map redesign (flat ideas PREP-21).

### N10. Temporal jitter/accumulation — reject for now

Jitter near map origin/projection or PCF taps per frame and accumulate temporal buffer to raise
effective resolution. Ghosting motion, reprojection/history cost, 30/60fps interpolation, moving
foliage; not clean fix; likely trades staircasing for temporal artifacts. Reject primary.

## 4a. Dynamic near-pass-only resolution based on camera height (investigation 2026-12-23)

Player High maps result + desire not pay High cost everywhere: keep default map allocation for
middle/far, switch **only near cascade** between 1x/2x depending camera close to ground. §4a.1
checks current renderer assumptions; §4a.2 recommended mixed array; §4a.3 separate target; §4a.4
trigger/hysteresis; §4a.5 cost/review; §4a.6 static near-only 2x implemented+verified.

### 4a.1 What renderer assumes

One guest GX2Surface whole shadow map: 1024x1024 D16 <=3 slices; `is_shadow_map` recognizes;
`wanted_scale_uncached` one Surface::scale from player factor (`0.5/1/2`), sets
`render::shadow_map_pixels()`; guest thinks 1024; deko draw scales guest viewport/scissor by
`g_drawScale=target->scale` all slices; mask rewritten guest pixel shader samples one
`sampler2DArrayShadow`, UVs from `uf[6..17]` (`mSecondProjection*mTransform`), footprint filter
bakes `mapPixels` and `1/mapPixels`; crop hook uses global `mapPixels` for mode2 origin snap and
mode1 near translation snap; `shadow_bias.h` scales middle bias using near/middle half-side
ratio assuming same map width (cancels); trace logs one `mapPx`; clear whole image per slice
(`bind_whole`); cull/splits independent resolution.

### 4a.2 Recommended shape: fixed max-size array + per-layer effective scale

Allocate shadow array once at max needed resolution (2x = 2048 near switch) and give each slice
effective render scale <= allocation:

- Allocation image 2048x2048x3 D16 (24 MiB; +18 MiB over default 6 MiB). Player Shadow maps
  factor still multiplies base (Original1x/Fast0.5x/High2x); at High no dynamic change. At
  Original middle/far 1024, near 1024 or 2048.
- Draw: `depthSlice==0` host viewport/scissor scale `nearScale` (1 or2) instead of array
  `target->scale`; slices1/2 `baseScale` (1 at Original). Guest viewport full 1024 square;
  rendering at scale1 writes 1024 region in layer lower-left; game projection unchanged; only
  host viewport scale changes. Existing set_viewport/scale_scissor take scale argument; choose
  per depthSlice for shadow targets, keep g_drawScale/cache keys correct.
- Mask lookup: if layer content occupies effectiveScale/allocScale of texture, mask samples
  `uv*ratio` and filter derivatives scaled same: near `nearScale/allocScale` (1.0 near2048 in
  alloc2048, 0.5 near1024); middle/far `baseScale/allocScale` (0.5 at Original in 2048 array).
  Footprint kernel can keep `texels=allocPixels` baked and receive scaled derivatives or use
  `effectivePixels=1024*effectiveScale`, PCF footprint measured real texels.
- Runtime ratio without variant churn: mask declares unused 16-byte uniform
  `uf_fragCoordScaleCompatPadding` immediately before `uf_tex0Scale` (same padding
  `area_sample::rims_offset` finds for Vulkan rims; mask body doesn't read). Deko could write
  per-layer ratios there during uniform packing like Vulkan writes rims weight: one mask variant,
  no retranslation/compile on near scale change. Alternative two baked variants per near scale
  with variant bit + `invalidate_shader_variants()`; simpler source but possible first-switch
  translate/compile hitch + cache entries. Padding path preferred if uniform writer added.
- Depth compare/layer selection/bias: layer projection/depth values unchanged; only UV/derivatives
  scaled. `shadow_bias.h` metric must include effective map width (slope world reach scales with
  side/mapPixels; same mapPixels cancelled near/middle before, with near2048/middle1024 middle
  scale must use real per-layer widths). Compensate near slope scale by 2 for world bias or
  accept slightly smaller near bias (calibrate/test; later code compensated nearPixels/1024).
- Origin snap: mode2 host-texel snap uses middle/far effective width (1024) not allocation
  (2048); near mode1 translation snap uses near effective width (1024/2048). Hook needs
  per-layer/context effective width rather than single `render::shadow_map_pixels()`; easy to get
  wrong -> half-texel origin drift in trace `B` rows.
- Clear cost: clearing 3x2048x2048 every frame ~4x default clear (~0.4-0.6 ms measured default);
  clear only active `1024*effectiveScale` rect each slice if deko clear can set viewport/scissor,
  or clear layer0 rect + layers1/2 1024; don't pay 2048 for middle/far. Separate near target
  also avoids clearing unused array texels.
- Filter/key: `shadow_filter_config(mapPixels)` currently 8 taps/1.0 at1024, 12/1.25 at2048;
  fixed 2048 allocation either bake 2048 filter all layers (more taps/strength on middle/far) or
  per-layer config helper (more shader code). Former small extra cost; latter work. Footprint
  support correct either way because derivatives in real texels.

### 4a.3 Alternative separate near shadow map

Keep existing 1024x1024x3 array middle/far and add separate 2D/1-layer array near 2048x2048.
Pros independent resolution/clear/filter config, middle/far untouched, near resize/clear separate.
Cons mask needs second sampler (near2D/array vs middle/far array), deko draw second shadow target/
descriptor binding cascade0; rewritten mask `textureUnitPS1` currently one sampler; invasive vs
padding-uniform path. Dynamic near scale still needs runtime UV ratio if 2048 texture rendered
1024 high. Verdict: consider only if mixed-array filter/clear trade-offs awkward or 4x near map
wanted. (Static near-only 2x instead uses one 2048 array mixed-resolution rows.)

### 4a.4 Camera-height trigger and hysteresis

- Source of "camera height": game shadow camera `mHeight` (`+0x280`)/`mHeightOffset` (`+0x7CC`);
  `calculateShadowRanges` uses `height=mHeight+mHeightOffset-70`; trace `V` row logs
  `hd_height`. Outset bench trace `hd_height=60` (middle~420) while camera eye ~90-100 units
  above Link. Before threshold capture trace at actual failure view confirm whether
  `hd_height/mHeightOffset` falls when camera close ground or relevant is live eye height above
  ground/Link (`eye.y-ground.y`/`eye.y-target.y`). If `mHeight` fixed camera param not live
  height, use live eye/target height or collision-adjusted offset; do not guess.
- Threshold/hysteresis: switch near2x below height threshold, back1x only above higher threshold
  with gap (hysteresis) + minimum dwell (e.g. 30 logic steps) so bobbing/shake can't flap; latch
  decision once per logic step (30 Hz), not per rendered pass (60fps step not alternate 1x/2x).
- Player scale interaction: define dynamic target relative Shadow maps choice. Simple policy
  `nearEffective = max(baseScale, min(2, baseScale*2))` when camera low, else `baseScale`. At
  Original1x high1x/low2x; High2x always2x; Fast0.5x low1x (cheaper High). Wants not forced High
  for near ground; Original gets High near resolution only while low.
- Transition appearance: near texel size 1x<->2x changes edge sharpness and near world slope bias
  (halves unless compensated); hysteresis avoids frequent toggle but crossing still changes look
  in one frame. Choose thresholds where near ground already leaving magnified regime (1x side
  acceptable); consider holding near bias world reach constant across switch; test transition
  visually player. No crossfade between resolutions without two maps; don't add unless pop
  objectionable.

### 4a.5 Cost/review

| Item | Cost/effect |
|---|---|
| Memory | 2048x2048x3 D16=24 MiB vs default6 (+18) mixed array; separate near2048 ~8 +6 array=14 MiB (+6) |
| Shadow fill | near slice 4x pixels only when low; middle/far unchanged1x. High renders all3 at4x and is ~17-20% slower busiest; near-only dynamic well below High but measure |
| Clear | fixed array clear ~4x; must clear active regions or separate near target else saving lost |
| Mask | few ALU per pixel UV ratio; no extra taps unless 2048 filter used all layers |
| CPU | one height read/hysteresis per logic step; few uniform values per mask draw |
| Risk | moderate renderer plumbing (per-layer viewport scale, uniform padding writer, effective map width for snap/bias/filter), transition pop threshold, clear cost if naive |

Verdict best-matched dynamic solution to High maps result: extra texels only near and only low,
without touching middle/far density/requiring player High. Prototype order: 1) static near-only
2x (no trigger) allocate 2048, near2048/middle/far1024 with UV ratio/effective widths validates
visual + measures fill/clear without dynamic state, easier A/B vs High; 2) add camera-height
trigger/hysteresis once static works, verify transition/trace fields/thresholds; 3) measure
stock-clock `perf_test.py` Outset near high/low vs Original/High; if near-only 2x not sharp enough
lowest camera consider 4x near (32 MiB) or N3; if clear/fill costly separate near target/restrict
update near; 4) keep Dev A/B scope unchanged unless new resolution option added; document dynamic
near gating.

### 4a.6 Static near-only 2x implemented (point 1, 2026-12-23)

Implemented in working tree (then shipped):
- `renderer.h/cpp`: `shadow_base_map_pixels()`, `shadow_near_map_pixels()`,
  `set_shadow_layer_pixels()`, `shadow_layer_scale(layer)`; `shadow_map_pixels()` remains
  allocation/image width.
- `surfaces.cpp::wanted_scale_uncached`: shadow maps `base=min(playerScale,2)`,
  `near=shadow_stability()?min(2,base*2):base`, allocation `max(base,near)`. At Original1x
  stability on: image2048, near2048, middle/far1024; stability off: image1024 all1024; High2x
  all2048; Fast0.5x on near1024/midfar512 (off all512). `wanted_scale` memo key includes
  stability bit so toggling rescales/logs. Sets three widths, logs `[shadow-map] shadow maps:
  near 2048, middle/far 1024, image 2048 (player 1.00x)`, invalidates shader variants when any
  width changes.
- `deko/draw.cpp`: shadow-target draws use `render::shadow_layer_scale(depthSlice)` for host
  viewport/scissor scale, middle/far render1024 into lower-left sub-rect of 2048 layers while
  near fills2048.
- `area_sample.h` + `shaders_dk.cpp`: `rewrite_shadow_area` takes separate coarse filter config
  and UV ratio; generates `wwhdShadowKernelNear`/`Coarse` with own taps/strength/effective
  texels; scales middle/far sample UV by `basePixels/allocPixels` (`wwhdCoarseUvRatio`); near
  2048 config 12 taps/1.25; middle/far 1024 config 8/1.0. Mask variant key mixes alloc/base/near
  widths; `kTransVersion` 29.
- **Receiver-plane depth bias** under consistent detail: `wwhdShadowReceiverBias` computes
  receiver shadow-space depth gradient per effective texel from footprint Jacobian and depth
  derivatives, subtracts `min((|gu|+|gv|)*radius,0.005)` from compare depth; crossfade alternate
  samples carry explicit alt projection depth derivatives. Baked on with Consistent shadow
  detail; off A/B keeps game's larger caster bias.
- `interp_fx.cpp`: mode2 origin snap uses `shadow_base_map_pixels()`; near mode1 translation snap
  uses `shadow_near_map_pixels()`; `update_shadow_bias_scales` keeps game's 1024-map world bias
  (slice0 slope scale `nearPixels/1024`, slice1 1024-reference side ratio × `basePixels/1024`);
  first console build included map width in texel metric halving middle slope at Original -> acne
  (fixed by receiver-plane bias + compensation).
- `shadow_trace.cpp`: `B` rows add `nearPx`/`basePx` beside `mapPx`.

Checks: `shadow_crop: ok`, `area_sample: ok` incl near2048/coarse1024/ratio0.5 generated-source
case; offline real mask rewrite 2048 near+1024 base compiled `compiled 1/1; failed: 0 in
glsl_to_deko, 0 in uam` (39,585-byte DKSH); native NRO `built build\switch-dk\wwhd.nro`. Dynamic
near-resolution trigger and near gradient blur later prototyped and removed 2026-12-23: static
near-only 2x worked better and blur no visible effect; static build remains.

**Console verification (2026-12-23):** deployed (`crc32 ok`). Boot log
`[shadow-map] shadow maps: near 2048, middle/far 1024, image 2048 (player 1.00x)`,
`[dk] shadow map 218FC800: 1.00 -> 2.00 (2048x2048 image)`, three per-slice clears,
`[shadow-filter] sun mask built-in footprint filter: near 2048 px (12 taps x 2 rows, 1.25x),
middle/far 1024 px (8 taps x 2 rows, 1.00x), image 2048, 2 calls rewritten, crossfade 10%,
coarse box on, 30208 bytes`; new mask variant compile once 1608 ms 0 failed. At Outset failure
view (`warp 0`; trace `V` `hd_height=60`, fov60, near/middle split419.99), `B` rows mapPx=2048
nearPx=2048 basePx=1024; GPU pass samples shadow clear2048x2048 ~0.8-1.1 ms and shadow2048x2048
~0.3-1.2 ms (sampled noisy; previous 1024 clear ~0.2-0.3 ms so whole-image 2048 clear costs
~+0.6-0.8 ms depth compression on). View ran 29.6-29.7 fps at ~3017-3467 draws stock clocks
(CPU1020/GPU384/memory1331); in-game sample not controlled perf verdict. Variant checks:
`shadowscale 2` -> near/mid/far2048, image2048, filter12x2/1.25 both, 1 compile2308ms 0 failed,
`[shadow-fit] map quantize 1024x1024->2048`; `shadowscale 0.5` -> near1024/midfar512/image1024,
filter8x2/1.00 both, 1 compile1831ms 0 failed, quantize->512; returning Original reused cached
variant 0 compiles. `shadowstability 0` logged `[shadow-filter] ... coarse box off, 30201 bytes`,
1 compile2182ms 0 failed; restoring on reused cached variant. Saved settings Original, stability1,
uniform1. After bias fix deployed, log `[shadow-bias] applied to shadow slice 0: scale units
1.000, slope 2.000 -> units 80.000, slope 6.000`; middle restored 1024-reference (`0.386/0.141`
at Outset vs halved `0.070` before); game left Outset Original near-only2x. Subsequent
receiver-plane bias build (`[shadow-filter] ... coarse box on, receiver bias on, 32031 bytes`,
1 mask compile1795ms 0 failed) to remove residual middle acne on lit surfaces; player visual
confirm pending.

Known cost/behaviour to watch:
- Clear path still clears whole 2048x2048x3 every frame (`bind_whole`; deko depth clear no
  rect/scissor form) => ~4x Default unless depth compression helps; measure before keeping.
- Bias regression found/fixed 2026-12-23: first build included layer map width in bias texel
  metric halving middle slope at Original (0.141->0.070) causing lit middle self-shadow acne
  (noisy/web patterns flickering in motion); `update_shadow_bias_scales` now keeps game's
  1024-map world bias: slice0 slope scale nearPixels/1024 (2.0 Original), slice1 1024-reference
  side ratio × basePixels/1024 (middle returns previous, High/Fast keep 1024 world bias).
  Visual confirmation pending at time.
- Middle/far render lower-left 1024x1024 sub-rect of 2048 layers; at sub-rect upper/right edge
  sampler can blend last rendered texel with cleared neighbour outside sub-rect (clamp-to-edge
  image edge not sub-rect edge); cascade fade expected cover; verify outer edge/crossfade seam.
- Camera-height trigger/hysteresis not implemented; proposed magnification-driven near gradient
  blur and trigger/transition analysis in [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md).

## 5. Review summary

| Direction | Fixes near close-ground? | GPU cost | CPU cost | Risk | Verdict |
|---|---|---:|---:|---|---|
| N1 near-only2x/4x/detail map (4a dynamic) | Direct reduces near texel block; only near/low | 4x near fill(2x) active /16x(4x); +6-30 MiB | small | per-layer shader/renderer plumbing, clear cost, transition pop | **Confirmed by High A/B; static near-only2x implemented; dynamic trigger/4x next if needed** |
| N2 rectangular mode2 crop middle/far | Helps middle/far density, not near | none | few floats+hold | orientation churn if not held | **Low-risk companion, unshipped** |
| N3 edge-fit sub-texel reconstruction | Smooth silhouette no extra texels | 9-16 compares magnified near | none | foliage/corner artifacts | Research prototype after N1 |
| N4 screen-space contact shadows | Crisp near visible casters | ray-march mask | none | occlusion/leak/cost | Complement; test if budget allows |
| N5 coverage/MSAA shadow map | ~2x resolution effect | 4x storage/fetches | none | hardware compare limits | Dominated by N1; reject |
| N6 VSM/EVSM/MSM prefiltered visibility | Smooth any magnification | extra target/pass | none | bleeding/complexity | Fallback only |
| N7 bias/normal branch | Only if acne/patch branch | none | none | look changes if blind | Diagnostic branch only |
| N8 split/detail cascade layout | Could with extra cascade/draws | extra pass | layout/cull | missing world shadows if splits lowered | Detail map N1b preferred |
| N9 perspective/trapezoidal map | Directly | none extra texels | projection/cull rewrite | artifacts/scope | Reject for now |
| N10 temporal accumulation | Averaged resolution | history buffer | reprojection | ghosting | Reject for now |

## 6. Recommended measurement/implementation order

1. Confirm resolution cause before renderer path: at failure spot (lowest camera, ground between
   Link/camera, Outset) compare `raw shadowscale 1` vs `2` (High, 2x all). If block size halves/
   disappears magnification confirmed; if not go step4. Capture `shadowtrace` (`B/M/V/C`) low
   camera; compute near/middle footprint at ground points from `M` matrices, camera FOV/aspect,
   scene depth as in [shadow-far-edge-waves.md](shadow-far-edge-waves.md) §2.3; record near
   `cp0/cp5` texel size, which layer covers blocky ground, screen-space block size.
2. Prototype near-only 2x (N1) or use High as benchmark; measure stock-clock `perf_test.py` Outset;
   near pass fill/memory increase justified vs visual gain; if near-only2x not enough lowest
   camera test N1b detail map or N3; if perf too high stop N1/N2 document limit.
3. Add N2 rectangular mode2 crop with held per-axis extents as zero-GPU middle/far companion;
   verify coverage/resize count during turns; decide explicitly same Dev switch vs separate.
4. If 2x maps don't change artifact: receiver-side branch; temporary probe/log mask normal and
   offset magnitude on blocky ground; test offset clamped/disabled and per-cascade bias probe;
   check whether block size follows shadow-map texels, scene-depth texels (2x2 gather) or mask
   pixels; choose N7 or mask-chain fix not map resolution.
5. Validation: Outset close-ground several heights/pitches; flat+sloped ground; Link/tree/bush
   shadows between camera/Link; near/middle seam; 1x/2x maps; stability on/off; consistent detail
   on/off; TV+GamePad; numeric traces only no screenshots; stock-clock `perf_test.py` any GPU/fill.

## 7. Open questions

- Exact camera height (`hd_height`) and near/middle split at player failure spot? `verify_next2.log`
  `hd_height=60` middle~420; capture at failure view pins magnification.
- Is blocky shadow near (`d<middle`) or middle (`d>=middle`)? Model predicts near low camera;
  trace/footprint decides.
- Player confirmed High helps validates near magnification; open design question dynamic near-only
  implementation 4a: live height field, thresholds/hysteresis, whether mixed-resolution array
  clear/filter costs acceptable vs separate near target.
- Near-only 2x fill cost must be measured against High ~17-20% cost busiest views; near-only
  should be cheaper; console `perf_test.py` settles.
