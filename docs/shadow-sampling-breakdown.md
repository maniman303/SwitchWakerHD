# Sun shadows: original pipeline review, lookup filter history and open questions

> **Historical document (investigation 2026-12-03, updated through 2026-12-28).** All Shadow
> details modes (Continuous/Continuous+/Detailed), Shadow filtering levels, Shadow fit and
> Shadow passes described here were removed. Current system is Default-only plus Picture
> **Shadow maps**; see [shadow-system.md](shadow-system.md). Headers/tests such as
> `shadow_distance.h` and `shadow_fit.h` referenced below no longer exist.

Status: original 2026-12-03 investigation through 2026-12-22. Early sections 1-7 record
original measurements/experiments; §5 B0 is the consolidated record of the v2 overlapping-tap
Shadow filtering lookup (levels later replaced by the fixed built-in filter); §8 is original
Wii U shadow code review and Switch/recomp/deko3d interaction. Current far-edge artifact
evidence/trace/remaining fallbacks in [shadow-far-edge-waves.md](shadow-far-edge-waves.md);
crop/host-grid/deadband history merged into
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md). Current system
reference: [shadow-system.md](shadow-system.md).

## 1. Pipeline in one page (original)

- **Shadow map**: three D16 depth layers one per cascade, rendered from sun, one mip. Cascade0
  near mode1 light fit; cascades1/2 cropped mode2 with origin `geometry::quantizeDown` on map
  texel grid (when `mCropEnabled`).
- **Casters**: cascade2 model list only; cascades0/1 also grass/trees/wood (animated foliage
  near two).
- **Shadow mask**: G of 960x540 light buffer (scales internal res). Pixel gathers 2x2 scene
  depth, rebuilds receiver/normal/cascade, moves receiver along normal `20*(1-|N.L|)^9` world
  units, transforms into cascade map, reads depth-compare array `sampler2DArrayShadow` one layer/
  cascade (game sampler linear so hardware 2x2 PCF). Two compares weighted0.8/0.2, UVs dithered by
  screen-space hash radius `0.01*uf[19].x` (game penumbra). Mask blurred in place, shrunk240x135,
  blurred/enlarged480x270; lit materials read that level.
- **Texel scale**: world ~100 units/metre; Detailed near pass3395 units over3584-4096 texels;
  10m screen pixel ~1unit.
- **Two contexts**: one shadow context per surface TV/GamePad each own matrices.

## 2. The behaviour (player tests, original animated-caster shimmer)

| Observation | What it says |
|---|---|
| Only thin silhouettes (trees, grass) boil; broad inanimate shadows do not | caster matters through frequency of shadow edge |
| Stable while Link stands even while casters sway; freezing wind sway changes nothing | not animated map content/sway interpolation |
| Walking toward/away boils it; left/right does not | pattern anchored to map not screen |
| Closer worse than far, very close stops | distance-dependent sampling change |
| Happens within one cascade not seam | not cascade transition/fade |
| Middle cascade at least as bad as near one | two mechanisms or cascade-independent |

## 3. What was measured (original)

Hook on `agl::shadow::configureProjection` (`0x027C8270`) logged per cascade projection/sec while
walking: origin in map texels and clip-per-world-unit scale. Details: read arguments **before**
call (decompiled clobbers r3-r12; earlier read after wrote snap into random object/logged pointer
as mode); key by context **and** mode (TV/GamePad each context; cascade0 mode1, 1/2 mode2).
Over 30-pass windows during walk at boiling distance:

| Cascade | Origin (texels) | Scale | Verdict |
|---|---|---|---|
| 0 mode1 | `-3288.294..-3288.294` all windows | `0.000291578763..` **drift 0.0 ppm** | **completely static**: same grid every frame |
| 1/2 mode2 | steps whole texels (`-2412..700`) | `5.17e-05..9.80e-05`, **drift ~0.9-4.3e6 ppm** (up to ~1.9x/s) | **resampled continuously**: fit size follows camera |

So near cascade map provably frame-stable for static casters; middle/far re-rasterized at
changing size as soon as camera moves. Measured split earlier "hold layout" attempt lacked: hold
only pinned near band already stable.

## 4. What was tried and ruled out (original)

- Footprint-filtered lookups (3/5 taps around tap along footprint), dither removed, normal offset
  replaced by receiver-plane depth bias: all compile/change look, none removed boil.
- Linear compare filtering for depth-compare samplers: game sampler already linear (`mag linear`);
  no-op.
- Cascade projection origin snap: measured unnecessary—origin does not move (§3) (later host
  map-scale bug found/separately fixed, see stability-ideas doc).
- Holding normal stage layout: pins near band already stable; didn't help.
- Anisotropic/grazing-footprint filter (`rewrite_shadow_aniso`): built on misreading tests;
  removed.
- Freezing foliage sway: animation not cause; removed.
- Reading context after call/keying only mode: instrumentation bugs not findings.

**Note 2026-12-03:** near/middle self-shadow not normal offset. Game one shadow-map polygon
offset `3/80` all cascades normalized depth; world reach scales texel so coarse suppresses self-
occlusion while fine resolves. In Low near objects cascade1 world bias several times near pass
(why Low near clean besides4x map; see
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md)). Normal-offset
discussion about shimmer (per-pixel position jump) separate—do not conflate.

## 5. Possibilities that remain

### 5 B0. Widened lookup (v2 fixed filter; currently built-in always-on)

Mask lookup is screen-space resample of map; game shape **binary**: two compares weights0.8/0.2
UV dithered by static screen hash, each 2x2 hardware bilinear step. Thin caster leaf/grass blade
1-2 texels wide; receiver sub-texel position changes (walking/turning/camera smoothing) coverage
flips full/empty not moving fraction. Two jumps per texel travel = boil; on every cascade because
mask resamples.

Port rewrite `rewrite_shadow_area` (deko GLSL; historical Shadow filtering option removed later;
current built-in config/filters in [shadow-system.md](shadow-system.md) §4). Important correction
from source review: **bilinear shadow PCF is triangle kernel radius1 host texel**, overlapping
taps must be spaced **<=1 host texel**, not2. v2 helper measures receiver pixel shadow-UV
footprint from dFdx/dFdy of undithered base UV (`R127i.z/w`), clamped `taps+1` host texels, then:
- game single 2x2 compare when sigmaMajor<=2 host texels (near shadows stay sharp);
- else support `W1=2+strength*(sigmaMajor-2)` host texels (continuous at2), average `taps` fixed
  centers along major footprint eigenvector spaced `d1=clamp((W1-2)/(taps-1),0,1)` texels;
  `d1<=1` radius1 bilinear PCF triangles overlap; total support `(taps-1)*d1+2` capped `taps+1`
  when `d1=1`;
- sigmaMinor>2 repeat line `minorTaps` rows perpendicular with `W2`, `d2`; at `smin=2+` rows
  collapse no transition pop.

| Historical value | Taps major | Minor rows | Strength | Max line support |
|---|---:|---:|---:|---:|
| 0 | - | - | - | game own lookup untouched (fastest default then) |
| 1 Low | 8 | 2 | 1.00 | 9 host texels |
| 2 Medium | 12 | 2 | 1.25 | 13 |
| 3 High | 16 | 2 | 1.50 | 17 |
| 4 Very high | 20 | 3 | 1.75 | 21 |
| 5 Extreme | 24 | 3 | 2.00 | 25 |

At traced bad angle `smax=4.21`, level1 uses 8 overlapping taps across4.21 texels (spacing0.316),
level3 across5.315 (strength1.5), level5 across6.42; higher levels visibly widened kernel instead
of doing nothing. Near pixels still one compare. Extreme footprints beyond `taps+1`/minor
`minorTaps+1` documented residual for LOD/prefilter fallback B; no sparse/unbounded taps. Dithered
`p.xy`, layer, compare depth (game 20-unit normal offset), 0.8/0.2 blend remain game's; shape/
shading game's. Helper receives base UV separately because dithered `p.xy` must not drive
derivatives. `raw shadowfilter 0-5` switched level live (removed); mask variant per value first
use compiles once. Texel **baked at translation** from `render::shadow_map_pixels()` (array width
follows Shadow maps/distance factors); `textureSize` not known given by console translation and
literal cannot be wrong; shader key includes width/level; kernel change bumps `kTransVersion`.
**Implementation record 2026-12-22:** files `area_sample.h`, `shaders_dk.cpp`, `renderer`,
settings/overlay, `area_sample_test.cpp`; host tests `area_sample: ok`, `shadow_fit: ok`; real
mask rewrites at4608 levels1-5 sizes21999-22000 bytes hashes `5d18bb6ae137e01d`,
`9b71402758807c3d`, `ff879b117a499bcf`, `6d1753636b042bf9`, `7e0d172f853f5751`; all compiled
offline `compiled 1/1; failed:0 in glsl_to_deko, 0 in uam`, read-back OK (uam47/59/69/140/269
ms); NRO built/deployed; live visual/perf pending then. Earlier v2 review had no design changes
after review (former standalone plan consolidated). **Earlier history replaced:** v1 footprint
filter 2026-12-22 spaced taps2 host texels, `n=ceil(smax/2)` caps12..32; review found 2-texel
spacing gap and at smax4.21 every level `n=3` (level3==level1). Earlier fixed box kTransVersion10
also 2-host-texel spacing taps x taps grid (level1..5=2..6 taps/side, 4..12 host-texel boxes,
4/9/16/25/36 compares/compare) blurred near globally/under-covered grazing (measured4.21 vs2.19
bad/good angle far-edge §2.3). **Two earlier kernels wrong (do not repeat):** 5-tap cross half
pixel footprint; 3x3 over whole footprint; each scaled taps by dFdx/dFdy shadow uv and corrected
tap depth along receiver plane. Neither changed picture; where map magnified (near close) footprint
smaller than texel so every tap inside one texel filter=game; where minified (middle/far) footprint
many texels, taps one footprint apart sparse - undersampling aliases as much point sample. Fixed
box texels compromise shifts problem; footprint-aware v2 overlapping taps spaced<=1. (Footprint-
scaled versions also dropped game 20-unit normal offset for slope bias risking acne; box/current
filter keep game's.)

### 5 A. Middle/far cascades map side (historical; later fixed)

Fit resized every frame (§3) so every texel resampled camera moves; where texel ~screen pixel reads
boiling, same any thin caster. Candidates cheapest first:
1. **Hold split** normal layout pinned30/1000/3425/14000 — tried/measured/removed2026-12-03:
   scale drift ~1.9e6ppm -> 0.0 in most windows, but console visibly worse; turning off improved
   quality/reduced boil; reason layout itself holding middle1000/far3425 spreads fixed map over
   larger slice than game camera-following layout -> every texel more world coarser shadows more
   shimmer not less. Do not re-add wider/wide layout; if quantize size, quantize around game layout
   never widen.
2. **Quantise fit size** round cropped radius up coarse step so scale changes rare steps keeps HD
   camera-following splits. Implemented later in `shadow_crop.h`/`hook_027C8270` (see merged
   stability-ideas doc): mode2 crop side `mWorkspace.mDiameter` (far plane diagonal) recomputed
   every pass; held per context windowed peak ladder never below slice need; tight holds slice
   footprint; cascade0 mode1 untouched. Later superseded by rotation-invariant 3D diameter side +
   full-slice holds.
3. **Fixed cascade regions** BlueWake 1250/5000/20000 whole-texel moved: most radical/stable loses
   HD adaptive fit.
4. **Whole-texel stepping crop origin** already game mode2 behavior; remaining error size not
   origin.

### 5 B. Near cascade receiver side (original hypotheses; later receiver center-depth/normal fix)

Map stable so change must in what mask asks of map — rebuilt receiver. Evidence order:
1. **Normal offset on non-planar ground:** lookup moves up to20 units along normal rebuilt per
   pixel from 2x2 depth gather; sound on plane jumps on bump. HD did same `20*(1-|N.L|)^9`, no
   receiver slope term, but HD ran854x480 matching depth buffer while port rebuilds normal at
   internal res same stencil covers smaller world step rougher normal. BlueWake needed slope term
   (10-20 texels bias grows surface turns from sun) for same reason; slope-scaled depth bias added
   to HD normal offset (not replacing) first thing to try. Later receiver rewrite + ablation
   reported normal-offset little effect at steep angles.
2. **Receiver world position from depth:** BlueWake #491 infinite far plane put island8000 units
   ahead hundreds too far shade itself blocks; fix pass camera finite far plane. Distance-dependent
   position error looks "worse mid distance gone close", so mask near/scale/far inputs/depth scale
   worth checking vs camera projection.
3. **Wider normal stencil:** if1 cause but slope not enough, normal rebuilt from4x4 depth
   neighbourhood (GatherRays fix already rewrites rays feeding it). Later receiver rewrite uses3x3
   texelFetch plane center+neighbors.
4. **60 fps interpolation** not involved reported tests (30fps mode).
5. **Mask chain blur** HD own (`44B3AB00`, taps0/±1.3636, weights5/17,6/17), HD mixes quarter-size
   blurred copy weight includes near-camera term(60-70); if port mix weight/chain sizes differ
   sharp map texels show through where HD would blur; compare chain targets HD description §7.
   (Port chain matches; later mask/receiver/fixed box work.)

## 6. How to measure again (historical recipes)

- `configureProjection` (`027C8270`): read args **before** call; r3 `ShadowContext` (verified dump:
  bounds0x374, planes0x420, mCropEnabled0x5A0, size0x5B4), r4 `&context->mView` (`ctx+0x304`), r5
  mode; `mCroppedProjection` `+0x284`; x translation row0col3 `+0x290`, y `+0x2A0`; x scale
  row0col0 `+0x284`; one texel `2/mapPixels` clip units; port map width `1024*ShadowMaps*
  distanceFactor` (see surfaces.cpp). Capture both sticks frame light buffer/shadow maps
  `captures/<frame>/`; diff consecutive frames separates map-side vs mask-side.
- BlueWake docs `docs/HD_SUN_SHADOW_MAP.md`, `status/WWHD_SKY_AND_LIGHT_2026-10-30.md` record HD
  bias/terrain mix/fixes.
- Log lines carrying evidence then: `[shadow-distance] <mode> split ...` once per mode change;
  `[shadow-distance] <mode> fade ...`; `[render] shadow filtering N ...`. Temporary hook logged
  projection origin texels/scale drift over30 passes (`0.0 ppm` static; ~1.9e6ppm cascades1/2
  walking pre-hold); hook/`[shadow-grid]`/`[dev] WWHD_SHADOW_GRID` removed2026-12-03; recipe
  reproduces numbers §3.

## 7. What BlueWake's HD-look port knows

- Cascade regions move whole texels "so edges don't crawl" (`docs/HD_SUN_SHADOW_MAP.md`); regions
  fixed size 1250/5000/20000 (four times previous) no per-frame resize.
- HD bias measured: lookup moved `20*(1-|N.L|)^9` along normal no receiver slope term; casters
  depth biased constant3 slope80. Port mask exact same not missing HD scheme.
- HD cascades follow camera including shake (`runtime/host/src/hd_look.c`, `hd_cascade_splits`),
  frozen split not HD design—fixed size with snapped origin is.
- HD terrain mix: quarter-size map shadow copy × `10*(1-|N.L|)^9`, blurred taps0/±1.3636 weights
  5/17,6/17 (port `44B3AB00`), mixed `w=clamp(blur fade+blurred graze+near-camera60-70)`,
  `shade=0.5*(2s)^e`, `e=mix(4->2 from545 over200,1,w)`.
- BlueWake #491 ("shadows no longer flicker when hit shakes camera", "rock walls no vertical
  stripes moving with camera", "sailing toward island no dark blocks waterline up") fixed finite-
  far-plane reconstruction, receiver slope term rough depth normals, caster-side slope bias.

## 8. Original-code review and Switch/recomp/deko3d interaction (2026-12-22)

### 8.1 Summary findings

1. Original game not modern filtered shadow map: renders1024x1024 D16/D24S8 depth array, 960x540
   screen-space mask two hardware depth-compare PCF lookups weights0.8/0.2 at screen-hash dithered
   UVs, tiny screen Gaussian + half-res mip blur materials sample. Low-res map+PCF/dither/blur
   tuned together.
2. Switch port changes sampling regime: Continuous+ same guest code renders4608x4608 host pixels
   (4.5x) while guest projection/crop/mask stay guest coords. Mask pixel covered ~1 shadow texel
   Default covered4.21 host texels/pixel at captured bad angle Continuous+. Hardware2x2 compare
   magnification-style PCF; no mip chain/Aniso on compare sampler -> minification aliasing
   waves/bumps grazing.
3. First anisotropic filter active not silently dropped: live log diagnostic build
   `[shadow-filter] sun mask: level 3 max 20 taps, 2 calls rewritten, 19538 -> 22157 bytes,
   GLSL 4cc02f16ae617e1b`; generated GLSL matched offline rewrite; problem kernel/levels not call.
4. Previous filter 2-host-texel spacing mathematically wrong for bilinear shadow PCF. Standard
   hardware depth-compare linear returns bilinear interpolation of four binary comparisons:
   effective reconstruction kernel **triangle radius1 texel** (one texel weight1 center, neighbors
   weight0.5 midpoint, zero next center). Taps spacing2 texels disjoint/nearly touching triangles;
   at texel-aligned receiver phase 3-tap line-2/0/+2 weights1/3 every other texel and **zero**
   texels between. Need spacing **<=1 host texel** partition-of-unity. Affected old fixed box/v1.
5. All levels1..5 same kernel at captured failure footprint: `n=ceil(smax/2)` with smax4.21 all
   `n=3`; level cap only changes pixels footprint>2*cap. Changing Shadow filtering1->3 at moderate
   bad angle **exactly no effect** by construction matching player report; levels need affect blur
   strength/width continuously not only truncate extreme.
6. Original correctness limits real: mask two compares screen-hash dithered normalized shadow UV;
   mask blurred screen space only. Works1024 map footprint~1 texel; at4.5x host res same UV dither
   same screen space but each sample sees much higher-frequency map detail. Original no shadow-map
   LOD/mip/prefilter path (section4 `filterDepthTexture`).
7. Open value not guess: actual retail `ShadowPrePass::mNoiseWidth`/mask uniform `uf_remappedPS
   [19].x` dither amplitude and actual `mUse16Unorm` runtime value not found decompiled source
   (§8.6). Earlier "~1% map" assumption from0.01 literal not measured. Confirm before tuning
   dither. (Later `mNoiseWidth` measured0 console 2026-12-23.)

### 8.2 Original pipeline from decompiled sources

#### 8.2.1 HD shadow layer/cascades

`hd/hd_layer_shadow.cpp`: `constructLayerShadow`/`initializeLayerShadow`: mCascadeCount3,
mResolution1024x1024, mDistance80, mFadeDistance3, mBlend0.45 (unused), mCascadeDistances initial
(1400,1600,3900,4100), mCascadeScales(0.5,2,4,2), mBiasParameters(1.25,1.75,0.001,0.0001),
mDepthBias-0.2; actual per-stage tuning `sLayerShadowTuning` data. `drawShadowPass` (02736C10):
pass2 builds 3 matrices from view/proj and surface mpViews, configures renderer, sets light dir;
pass0 calculates ranges, writes mpDistances/per-view mMode, updates shadow surface (recomputes
cropped projections), prepares/finalizes surface, copies matrices/distances/fade params to env,
applies shadow depth-bias state, draws shadow surface. `drawShadowCascade` (02737D54): every
cascade models; cascades0/1 (or `sLayerShadowDrawExtraCascades` flag) also world/extra/opaque/
translucent/effect/last; cascade2 models-only normal path. Depth bias state around shadow
surface: `setShadowDepthBias(layer->mFadeDistance)` and `setShadowDepthSlope(layer->mDistance)`,
reset; used by shadow-map draw caster-side not receiver constant offset.

#### 8.2.2 ShadowMap depth texture/compare/filtering

`include/agl/ShadowMap.h`, `agl/ShadowMap.cpp`: default create512, hdLayerShadow
`setShadowResolution`1024; `setExtent` align8. `allocateDepthTexture`: `format=mUse16Unorm?
ShadowDepthFormat_D16:ShadowDepthFormat_D24S8` (default mUse16Unorm0 in generic create) allocates
2D-array (or2D single layer) `shadow_map_depth` via DynamicTextureCache one mip optional HiZ.
**Observed port:** `is_shadow_map` matches `format==5` -> `formats.cpp` maps depth Z16/D16. Live
console shadow map D16; constructor default0 overridden data or surface reports HWFMT16; mark
observed-live not explained constructor alone. `configure`: `mDepthSampler` modes[3..5]=6,
tail3 (compare enable), border from sShadowClearColor, `mCurrentTexture=&mDepthSampler`; sampler
mask `sampler2DArrayShadow textureUnitPS1` (or filter sampler if filtering active).
`finishLayer` invalidates depth expands depth buffer GX2ExpandDepthBuffer if HiZ invalidates
sampler selects current. `agl/ShadowFilter.cpp` `ShadowMap::filterDepthTexture` (02796F74): alloc
ShadowFilterFormat0x26 color tex, copies/filters each layer with `cShader_vsm` shader horizontal/
vertical blur into mFilterTexture. **No callers found decomp** (only declaration/definition/
release/destructor refs) appears dead/unused (or vtable/data indirect not decompiled). Mask reads
raw depth map hardware compare no ready prefiltered path re-enable; future LOD/prefilter should
not assume old VSM/color-filter wired live.

#### 8.2.3 Projections modes0/1/2

`agl/ShadowProjectionFit.cpp fitProjection` (027C7598): mode0 fits ortho light projection around
workspace bounds incl slope-aware near/far fitting complex matrix. `agl/ShadowProjection.cpp
configureProjection` (027C8270): copies context projection optionally combines fit mode0; computes
workspace bounds via `aglShadowProjectWorkspace`; **mode2 & mCropEnabled:** radius=mWorkspace.
mDiameter*0.5; square crop side mDiameter centred projected bounds center; computes mCropOrigin/
Span; correction scaleX=2/width scaleY=2/height scaleZ=2/depth translateX=-(upper+lower)/width
etc; snaps translation `geometry::quantizeDown(translateX, dimensions->mWidth/2)` and Y. mode0/
non-crop no quantize; mode1 cascade0 no square crop. `GeometryMath.cpp quantizeDown` (027C81E8):
`floor(value*subdivisions)/subdivisions` negative trunc correction; guest width1024 -> snap step
2/1024 clip = one guest texel. **Port change:** `hook_027C8270` substitutes `render::
shadow_map_pixels()` into dimensions around original so snap whole host texels; at1024 no-op;
also temporarily replaces mDiameter with held crop side then restores (early shadow_fit history;
current envelope see system/stability docs). `agl/ShadowView.cpp` rebuildVolume/setPerspective/
setView frustum slice corners; `ShadowViewport.cpp` prepareLayer clears/sets viewport/scissor
1-texel margin depth first slice; `ShadowBoundsCollection.cpp collectProjectedBounds` (027C9AFC):
combined bounds from first/second, configureProjection, composes mSecondProjection from
mCroppedProjection*mTransform plus clip-to-texture; port hook027C9AFC pass-through not hook list
(removed); trace records configureProjection inside027C8270.

#### 8.2.4 Shadow mask/prepass (960x540)

2112-byte PS44D3BF00 hash239a8daca05e5fd9 after gather-rays rewrite = AGL ShadowPrePass primary
shader not HD-only. `include/agl/ShadowPrePass.h`/`ShadowPrePassConstruction.cpp` defaults:
mEnabled1,mLinearOutput1,mResolution0,mBlurType0,mBlurWidth0,mBlurRepeat1,mNoiseWidth0.0,
mEdgeCutoff0,mEdgeThreshold0.5,mEdgeRange0.1,mStaticDepth0,mDecalAo0,mFarFade0,mFarFadeStart100,
mFarFadeEnd1000,mGenerateNormals0,mDepthToNormalBlur0,mNormalShadowRatio0,mNormalShadowMultiplier1,
mMipBlur0,mMipBlurReduce0,mMipBlurWidth0,mMipBlurRepeat1,mCombineSsao0,mSsaoDirectDraw0. Actual
game values data/code outside found setters; strings in parameter tree but no direct writer in
decompiled sources (§8.6). `ShadowFrameSetup.cpp`/`ShadowPrePass.cpp`/`ShadowRenderPass.cpp`:
ensureOutput receives light-buffer dims applies mResolutionScale (set1.0) for mResolution1/2
halves/quarters; live port mask target960x540. prepareFrame allocates shadow_prepass_light_buffer
format10 or29 when some params on + alternate/temp + half-size mip targets/buffers when
mMipBlur!=0; configurationVector stores1/width,1/height. primary shader bound depth sampler/
normal sampler/optional decal/extra; buffer0 view/proj/transforms/vectors/near/depth/noise/fades/
colors, buffer1 config+second noise, buffer2 edge low/high. `ShadowRenderPass::render`: primary
mask into light buffer; if mBlurType!=0 width<6 separable blur repeated horizontal/vertical passes
(drawShadowBlurredSampler, 1.36-texel 3-tap Gaussian port notes), width>=6 paired shader path;
combine SSAO if mCombineSsao, mEdgeCutoff; if mMipBlur!=0 applyMipBlur (`ShadowMipPass.cpp`) copies/
scales half/quarter, blurs, optional upsample back to primary; this shrink240x135/blur/enlarge
480x270 chain described; that level materials sample. **Noise/dither** not separate postprocess;
baked into two compare UVs per-screen-pixel hash; mask screen blur only averaging of noise.

#### 8.2.5 Decompiled mask shader semantics (`build/mask_gl/239a8daca05e5fd9_ps.glsl`)

Exact post-gather-rays rewrite source (hash filename); port Fix::GatherRays adds `wwhdGatherRay`,
`rewrite_shadow_area` runs after.
- Inputs textureUnitPS0 scene depth gathered2x2 (`textureGather(textureUnitPS0,0.0001+
  passParameterSem3.xy)` line81), textureUnitPS1 `sampler2DArrayShadow` shadow maps, varyings
  passParameterSem0..3. Uniforms `uf_remappedPS[20]` (each ivec4 float bits) + `uf_tex0Scale`
  added gather-rays rewrite for upscaled depth.
- Reconstructs view-space receiver position/normal from gathered depths, own view ray R0
  (passParameterSem0), offset rays R1/R2 (Sem1/2). Port `rewrite_gather_rays` divides ray offsets
  by `uf_tex0Scale` when depth buffer upscaled vs console; at internal1.0 `uf_tex0Scale==(1,1)`
  helper returns rays unchanged.
- Cascade selection compares positive view depth `-R2i.z` against three thresholds from
  `uf_remappedPS[1..3].x` (three cascade distances no fixed slot order — only count used), counts
  in `R0i.w` (0..3), branches three 4x4 shadow matrices (`uf[6..9]`, `[10..13]`, `[14..17]`):
  count0 matrixA, count1 B, count>=2 C. Hard per pixel no game crossfade.
- Normal offset: `dot(normal, uf[4].xyz)` -> `1-|N.L|` (lines190-208) -> power `uf[5].x` ->
  multiply20 `PV0ix` line210 -> move receiver along normal `R0i.x/y/z=PV0ix*normal+base`
  lines212-214; `R2i.w` retains `(1-|N.L|)^exp` later mask B scaled `uf[5].y` line405.
- Shadow lookup base UV `R127i.z=R1i.x/R0i.z`, `R127i.w=R1i.y/R0i.z` lines344-349 (`R1i` projected
  receiver, `R0i.z` w). Depth compare ref `R127i.y=R1i.z/R0i.z` clamped `clampFI32`, copied to
  `R3i.w/R0i.w`. Dither lines329-392 screen-space pseudo-random hash from `R3i.xy` (initial
  passParameterSem3.xy) through sin/fract large frequencies giving per-pixel [-1,1]; offsets
  `0.01*uf_remappedPS[19].x*dither` shadow UV; compare1 (`R3i.x/y`) `(base_u+offA,base_v+offB)`;
  compare2 (`R0i.x/y`) `(base_u+1.5*offB,base_v+1.5*offA)`; layer `roundEven(R0i.w)` selected
  cascade layer earlier; depth ref copied both. Two `texture(textureUnitPS1,vec4(...))` hardware
  compare calls lines395-396 only shadow-map reads; mask output `0.8*sample1+0.2*sample2` + far-
  fade term (`uf[18].x/.z` and `-R2i.z` lines356-361,400-405). Output passPixelColor0=vec4(R4i.x,
  R4i.y,R4i.z,R4i.x): R4i.x=1.0 compiled variant AO/constant, R4i.y=weighted shadow compare+far
  fade (G), R4i.z=uf[5].y*R2i.w normal softness (B), R4i.x again alpha.
- Game dither not small antialias jitter: penumbra noise. Amplitude screen px `0.01*uf[19].x /
  (d(shadowUV)/d(screenpx))`; dUV/dpixel≈footprint/map width; at traced bad view smax4.21 host
  texels at4608 dUV/dpixel≈4.21/4608=0.000914; `uf[19].x≈1` dither radius ~11 mask pixels must
  check real uniform value before reasoning. 0.01 explicit shader; uf[19].x not measured until
  later0.

#### 8.2.6 Original code correctness limits

- **No mip/LOD/aniso compare sampler:** shadow depth texture one mip, GX2 compare linear PCF only.
  At magnification/near1:1 fine; receiver footprint several texels hardware compare point-samples
  minified map.
- **Fixed1024 map + screen-space dither/blur tuned together:** console mask pixel world size and
  1024 texel keep typical grazing footprint ~1 texel; two-compare dither+small screen Gaussian
  approximate soft edge; code no scale-independent penetration/blur assumes guest map/res canvas.
- **Cascade2 models-only** drawShadowCascade: world shadows vanish far fade unless game enables
  sLayerShadowDrawExtraCascades; original pop-in source far distances separate from mask aliasing.
- **filterDepthTexture unreferenced** decomp: do not assume VSM prefilter path exists.
  mMipBlur/mBlurType ShadowPrePass blur light buffer not shadow depth map.
- **Hard per-pixel cascade selection** three thresholds no blend; split-layout change exposes map
  density/bias differences thresholds; Continuous merged modes remove near/middle seam leaving
  far/model seam.
- **Mode2 crop origin quantization** only one guest texel when guest dimensions=map width1024;
  port fixes host-scaled maps via027C8270; without it4.5x map snaps fractional host texels grid
  re-phases walking (merged stability doc; fix in tree trace showed working).
- **mWorkspace.mDiameter crop side** camera frustum slice diagonal/footprint; port tight side+hold
  optimization not original; changes crop world size/UV unit world distance so any filter/dither
  formula using UV aware crop side/map width/mask resolution.

### 8.3 Switch recomp/deko3d interaction

Guest code immutable recompiled not instruction-emulated; `build/gen` runs PPC game natively on
ARM; port hooks set guest functions (projection027C8270, splits027987BC, cascade draw02737D54,
pass02736C10). `decomp/` reference only never edited. GPU commands intercepted deko3d replayed
Maxwell. Guest surface sizes scaled host policy surfaces.cpp without telling guest: shadow map
1024 -> wanted_scale_uncached factor (historical modes factors; current near-only2x rules
system doc); is_shadow_map format5/Z16 width/height1024 slices<=3 mips<=1; render/viewport/
scissor scaling deko/draw.cpp; render::set_shadow_map_pixels records host width for shader baking;
guest still thinks1024/clip coords, port hooks/shader variants explicit divergence only
configureProjection dimensions/crop side, old shadow_fit/distance, area_sample rewrites. Shaders
translated runtime Cemu Latte decompiler -> GLSL; deko glsl_to_deko+uam compile Maxwell DKSH; mask
20 ivec4 uniform slots integer bit-cast arithmetic; samplers recreated GX2 words descriptors.cpp.
Compare-sampler mapping: compare sets `DkSampler.compareEnable=true` maps DEPTH_COMPARE_FUNCTION
to `DkCompareOp_Never+function`; mag/min linear when GX2 linear; no anisotropy compare samplers
maxAnisotropy condition excludes compare/nonzero compare; one mip LOD0. Hardware behavior Maxwell
bilinear PCF D16. D16 format mapping `formats.cpp` depth HW format0x05 -> `DkImageFormat_Z16`;
is_shadow_map depends format. Shader variant key cache: deko/shaders_dk.cpp translate keys sun
mask by host map width and filtering level (then); changing map scale/filter new variant;
kTransVersion11 invalidated old translation records; new rewritten source changes GLSL hash
offline cache miss console compiles once. area_sample rewrite_shadow_area only shadow-map lookup
rewrite deko path; rewrite_gather_rays fixes mask ray spacing upscaled depth. Why port Continuous+
exposed original weakness: at1024 Default footprint~shadow texel; original2x2 PCF+dither/blur
hides lack minification filter; Continuous+ host map4608 while world footprint per mask pixel
unchanged now4.21 host texels; hardware compare no LOD/aniso; extra detail turns to aliasing/moire
grazing. Port/guest resolution mismatch not simply WiiU shaders broken (original also hard PCF/
dither limitations/models-only far, but not4.5x minification regime).

### 8.4 What first footprint-filter implementation got wrong

Implementation proven live diagnostic log (§1.3). Concrete defects:
1. Tap spacing2 not<=1: bilinear PCF triangle radius1; taps-2/0/+2 weights1/3 every other texel at
   texel-aligned phase gaps/zeros between, only6-texel contiguous half-texel phase. Dither varies
   phases result not clean band-limited box. Old fixed boxes claim2-texel spacing gap-free wrong.
2. Level only cap and traced footprint all levels identical: `n=clamp(ceil(smax/2-0.001),1,
   maxTaps)=3` levels1..5 at smax4.21; only radii far above4 hit cap. Player level1->3 saw same
   kernel. Cap table12..32 also nominal coverage2n; with1-texel-spaced overlapping taps max support
   only n+1 texels, cap semantics redo.
3. Support width discrete steps if tap count ceil constant spacing: changing tap count adds/removes
   tap full weight visible blur steps/pops camera moves. Vary support continuously footprint (or
   weighted outer taps/blended weights) avoid jumps threshold/line-grid boundary.
4. 2D fallback same spacing problem (capped axis-aligned grid2-texel spacing arbitrary nu x nv
   reduction) discontinuity smin>2 line/grid. Ideal eigenbasis proper2D tent/box overlapping
   spacing continuous smin=2.
5. Leaves game UV dither untouched; actual amplitude uf[19].x unknown (§8.6); before changing
   measure. Footprint filter at minimum band-limit each dithered sample correctly overlapping taps
   footprint. If dither amplifies high-freq map detail scaled/damped dither coarse maps or
   prefiltered map separate A/B not blind.

### 8.5 Corrected filter direction (design notes, implemented as v2 §5 B0; later built-in)

- Keep Shadow filtering0 untouched game source/lookup fresh default.
- Compute same2x2 Jacobian J=mapPixels*[d(baseUv)/dx,d(baseUv)/dy] from undithered base UV,
  singular values/orientation; keep derivative length clamp silhouettes.
- **Overlapping bilinear-PCF taps spaced<=1 host texel.** Desired support W>=2 along axis n>=2
  taps centers `(i-(n-1)/2)*d`, `d=min(1,(W-2)/(n-1))`; each PCF tap radius1 triangle total
  support `(n-1)d+2=W` while d<=1 constant/partition-of-unity no gaps. W=2 collapse one point =
  single2x2 compare; branch one texture call footprint<=2 cost/continuity. W>n+1 cap d1 central
  supported width covered outer undercovered documented residual LOD/prefilter eventual fix extreme
  not blind more taps.
- Support width continuous footprint strength-controlled e.g. W1=2+strength(level)*max(0,smax-2)
  continuous; strengths1.00/1.25/1.50/1.75/2.00 so higher levels actually soften grazing/far
  shadows keeping smax<=2 one sample. Cap per level limits tap count with spacing1 support cap
  n+1 choose caps perf budget: 8-tap/line level2x reads old2-tap line at traced spot half old
  fixed4x4 box approaches true box not sparse comb.
- **2D extreme footprints** prefer eigenbasis axes e1 major/e2 perpendicular widths W1,W2 sample
  n1 x n2 taps spacing d1,d2<=1; n2=1 while W2<=2 transition continuous W2=2 rows collapse center.
  Total taps<=level cap; when capped spacing1 accept undercoverage extreme isotropic. Avoids old
  rotated footprint overshoot line->grid pop.
- Fixed tap count vs adaptive density: fixed n per level continuous d smooth kernel deformation no
  tap-count pops; adaptive n=ceil(W-1) d=(W-2)/(n-1) cheaper small footprints but changes weights
  discontinuously n increments (2-tap±0.5 ->3-tap -0.5/0/+0.5 center weight0.5->~0.66); optimize
  blend weights boundary or fixed n for smax>2 measure console before choosing.
- Helper undithered base UV derivatives, each compare own dithered p.xy sampling; keep fail-closed
  parsing/tests, shader key map width+level, bump kTransVersion source changes, tuning one place.
- After unit tests/uam/DKSH compile console at traced bad angle: level1 vs3 visibly different; near
  shadows sharp; steep edge-on square improves;30fps/clocks. Extreme grazing footprints remain ->
  prefiltered shadow-map path coverage/visibility mips or min/max/variance depth mips not fixed
  wider boxes/sparse taps. Compare sampler cannot hardware mip/aniso as-is descriptors excludes
  compare; averaging depth is not visibility; mip path must designed depth compare (min/max or
  PCSS/PCF) tested thin casters/seams.

### 8.6 Open questions / evidence still to collect (do not guess)

1. **Actual mNoiseWidth/uf_remappedPS[19].x value.** Constructor default0; no direct setter found
   decomp (data/binary config possible); shader hash×0.01*uf[19].x. Later measured **0** console
   2026-12-23 trace N row; earlier "1% map" inference not verified. Dither closed.
2. **Actual shadow map format/mUse16Unorm runtime.** Port detects format5 Z16/D16 while generic
   constructor mUse16Unorm0 D24S8. Confirm parameter HD layer/getter sets; whether D24S8 vsD16
   matters at Continuous+ depth ranges (D16 quant ~0.07 world over4636-unit ortho depth likely too
   small multi-texel waves but verify before changing). Still open.
3. **Real ShadowPrePass parameters HD scene:** mBlurType,mBlurWidth,mBlurRepeat,mNoiseWidth,
   mMipBlur,mMipBlurWidth,mMipBlurRepeat,mNormalShadowRatio,mNormalShadowMultiplier,mRegion/
   Resolution. Constructor defaults mostly0; live behavior blur/mip chain visible GPU passes means
   game overrides from data not located decomp text. Runtime capture/log parameter block/uniforms
   settle. (NoiseWidth later0.)
4. **Whether ShadowMap::filterDepthTexture truly dead retail** or indirect call not in decomp. No
   callers found; mask samples raw depth in practice. Do not revive VSM-style depth filtering
   without checking original semantics (filters depth color-like ShadowFilterFormat texture; mask
   sampler2DArrayShadow wiring larger renderer change).
5. **Original vs port crop-side numbers tested layout:** confirm mWorkspace.mDiameter game vs need
   tight footprint vs use held trace exact Continuous+ cascades; ensure held/tight crop not
   clipping receiver sampling and UV-space dither/blur analysis actual crop side. (Later full-slice
   stable crop covers.)
6. **Hardware PCF verification:** 1-texel tent radius standard bilinear shadow comparison OpenGL/
   D3D/Maxwell. If doubt after offline/source verify minimal known-array shader test Switch/deko3d
   single-texel-step response rather than visual A/B; keep1-texel spacing rule.

### 8.7 File/reference index

- Original game decomp (read-only): `hd/hd_layer_shadow.cpp`/`.h`; `agl/ShadowMap.cpp`/
  `include/agl/ShadowMap.h`, `agl/ShadowViewport.cpp`, `agl/ShadowFilter.cpp`; `agl/
  ShadowProjection.cpp`, `ShadowProjectionFit.cpp`, `ShadowBoundsCollection.cpp`,
  `GeometryMath.cpp`; `agl/ShadowUniformUpdate.cpp`, `ShadowView.cpp`, `ShadowGeometry.cpp`,
  `ShadowRenderPass.cpp`, `ShadowMipPass.cpp`, `ShadowFrameSetup.cpp`,
  `ShadowPrePassConstruction.cpp`, `include/agl/ShadowPrePass.h`; `hd/hd_layer_3d.cpp`/
  `hd_render_layers.cpp`.
- Port: `runtime/src/gfx/area_sample.h` (`rewrite_gather_rays`, `rewrite_area_taps`,
  `rewrite_shadow_area` + tests); `deko/shaders_dk.cpp` (translation, key, kTransVersion, filter
  log); `deko/surfaces.cpp` (map scaling, is_shadow_map, log); `deko/descriptors.cpp` compare
  sampler, `formats.cpp` Z16; `deko/draw.cpp` viewport scaling/depth bias state;
  `interp_fx.cpp` crop/hooks; `area_sample_test.cpp`, `tools/switch/dksh_cache/translate.cpp`.
  (Old `shadow_fit.h`/`shadow_distance.h` removed; current `shadow_crop.h`/`shadow_bias.h`.)
- Captured artifacts: `build/mask_gl/239a8daca05e5fd9_ps.glsl` (mask after gather-rays rewrite),
  `..._aniso.glsl` v1 rewrite, `build/rewrite_mask.cpp`, `build/rewrite_mask_levels.cpp`,
  `build/shadowtrace-session.log` (3015-step trace standing orbit4585-4845), live log excerpt
  2026-12-22 02:21 `[shadow-filter] ... level3 max20 taps, 2 calls rewritten, 19538->22157 bytes,
  GLSL 4cc02f16ae617e1b`.
- Docs: [shadow-far-edge-waves.md](shadow-far-edge-waves.md), this page, merged crop/grid history
  in [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md).
