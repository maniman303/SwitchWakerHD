# Sun shadow detail mismatch and pop-in between near and middle cascades

Status: **analysis and implementation record (2026-12-22; updated 2026-12-28)**. Console was
offline during original analysis. Reviewed implementation (tight mode-2 crop + windowed hold,
near/middle mask crossfade) is behind Picture **Consistent shadow detail**
(`switchShadowUniform`, default on) and recorded with the split-lookup bug fix in
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md). Later changes:
bias normalization implemented ([shadow-system.md](shadow-system.md)); dither measured
`mNoiseWidth=0`; stable full-slice crop/holds + receiver fix + box5 in
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) and
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).

Related: [shadow-system.md](shadow-system.md) (current reference),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (original code review),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) (crop side/
host-texel snap/crop hold/deadband history, merged),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) (removed
layout research), [shadow-multipass-rewrite.md](shadow-multipass-rewrite.md).

## 1. Executive summary

Near/middle detail jump is sum of independent multipliers turned into pop by hard per-pixel
cascade switch:

1. **Texel density jump at shared split:** both cascades 1024x1024, but middle projection sized
   by far end of its band; split formula makes far ~3.3-3.4x middle => ~3.4x linear (~12-16x
   area) resolution jump.
2. **Different projection modes:** near mode 1 tight light-axis rectangle (anisotropic, no
   square crop); middle/far mode 2 square side = frustum slice 3D diagonal (wastes ~10-50% linear
   vs tight footprint).
3. **Hard per-pixel cascade switch:** mask counts thresholds, picks one matrix; no internal
   crossfade; split lines sweep across stationary objects as camera/boom/height changes.
4. **Caster depth bias normalized not world-space:** one polygon offset (`3/80`) all cascades;
   middle larger depth span/coarser texel gives larger world shift, changing self-shadow/contact
   at handoff.
5. **Thin foliage/bush casters lose coverage in middle:** leaf/twig 1-2 near texels wide becomes
   sub-texel in middle; alpha cutouts vanish/merge; hardware PCF turns leaves into blobs.
6. **Dither/filter response units differ:** dither in normalized shadow UV world radius scales
   with crop extent (later measured 0); middle magnified at seam bypasses `smax<=2` filter; tap
   caps 8/12 etc don't fix extreme grazing.
7. **Mode-2 crop side recomputed every shadow pass:** band changes resize map, re-rasterize
   casters, temporal boil (addressed by 2026-12-22 tight crop + hold and later stable holds).
8. **60 fps split interpolation disagrees with culling job:** draw uses interpolated splits,
   worker `027C93A8` culls exact 30 Hz bands -> caster missing near moving edge; A/B
   `WWHD_INTERP_SHADOW_SPLIT=0`.
9. **D16 precision/span differs by cascade:** secondary to resolution/bias; quantify before
   changing format.
10. **No cascade-specific caster LOD/cull difference for near/middle:** both draw same model/
    world/effect lists (rules out caster-set difference; cascade 2 models-only separate).
11. **Split motion + camera-derived middle/far:** amplifier sweeping discontinuities over
    surfaces.

Dominant issue (1)+(2)+(3), amplified by (4)-(6). Fixing one reduces jump but doesn't unify
detail; promising combination: density-preserving crop/projection, per-cascade bias/softness
normalization, mask crossfade, optionally selective middle resolution/new cascade. Near/middle
detail mismatch and pop are also driven by map resolution, not only seam.

## 2. Current Default pipeline details (as analysed 2026-12-22)

### 2.1 Ranges/split selection

`calculateShadowRanges` (`hd_layer_shadow.cpp:455-571`, tuning block `0x101F8994`):
```
height = camera->mHeight + camera->mHeightOffset - 70
heightAdj = clamp(-height * 2, -100, 900)
middle = clamp(|eye-target|*2.5 - 4*heightAdj, 300, 1000)
far = middle + clamp((middle-30)*(2500/1000), 500, 2500)
near = 30; depth = 14000
```
`far/middle` always ~3.3-3.4. Near band `[near,middle]`, middle `[middle,far]`, far `[far,depth]`
models-only originally. Demo/event cameras override ranges with hard-coded small values; those
layouts switch at fixed edges.

### 2.2 Projection modes

`drawShadowPass` assigns cascade0 mode = `mFirstMode?1:0` (retail mode1); cascades1/2 mode =
`mOtherMode?0:2`; retail `mOtherMode=1` -> mode0 fit. Port `stabilize_far_cascades` sets
`mOtherMode` (`base+0x4A`) 0 => cascades1/2 use mode2 quantized cropped projection.

`configureProjection` (`agl/ShadowProjection.cpp`):
- **mode0**: `fitProjection` around workspace bounds, no origin quantization, shimmers low-res.
- **mode1** (cascade0): skip fit, project 8 workspace corners, tight axis-aligned rectangle
  `[minX,maxX]x[minY,maxY]` to `[-1,1]`, depth bounds to `[-1,1]`; no square crop/origin
  quantization; x/y scales can differ (`cp[0]!=cp[5]`).
- **mode2 + mCropEnabled** (cascades1/2): `radius=mWorkspace.mDiameter/2`, square side
  `mDiameter` centred on projected bounds center; translation snapped via
  `geometry::quantizeDown(translate, dims->mWidth/2)`; port `hook_027C8270` substitutes host map
  dimensions so snap is whole host texels.

Workspace corners = camera frustum slab `[d0,d1]` transformed to light space. For vertical FOV
60/16:9, far-plane opposite-corner distance ~`2.354*d`; mode2 square side ~`2.354*d1`; mode1
rectangle max extent bounded by same diagonal but usually smaller, short axis much shorter
(anisotropic).

### 2.3 Resolution arithmetic

For 1024 host map at band ending `d1`: middle texel `S2/N ≈ 2.354*d1/N` isotropic; near texel
`W1/N,H1/N` where `W1,H1 <= 2.354*d1`, often ~1.7-2.1*d1. At split `d1=middle`:
`middle/near ratio ≈ (2.354/c1)*(far/middle) ≈ (1.0..1.4)*3.3 = 3.3..4.7x linear`, area ~11-22x.
Typical `middle=420, far=1395, N=1024`: middle ~3.2 world units/texel, near <=0.97 likely
0.7-0.9 in light-projected rectangle => middle edge immediately 3-4x blurrier/thicker. Fast/High
scale both; ratio unchanged.

### 2.4 Hard per-pixel switch

Decompiled mask (`build/mask_gl/239a8daca05e5fd9_ps.glsl`): lines 133/147/153 compare `-R2i.z`
against `uf_remappedPS[1..3].x`, sum; line 354 writes layer `roundEven(R0i.w)`; lines 216-326
select matrix blocks A `uf[6..9]`, B `[10..13]`, C `[14..17]`. Only blend is game's 0.8/0.2 dither
weight and far fade `uf[18]`; no blend between internal cascades/maps. Environment near/far fade
ranges (`+0x1D4`: near width 200; far width `middle-near` ~390 normal, <=970 max) at outer
boundaries of whole shadow range, not near/middle. `mBlend=0.45` stored in
`constructLayerShadow` but unused. Consequence: rock/bush straddling moving split rendered in
two maps in one frame; split line moves with camera/boom; pixels flip hard.

### 2.5 Caster bias

`drawShadowPass` lines 719-722: reset bias, `setShadowDepthBias(mFadeDistance=3)`,
`setShadowDepthSlope(mDistance=80)`, apply, one `drawShadowSurface` all cascades, reset. Deko
`draw.cpp` translates `units=3`, `slope=80/16=5` to `dkCmdBufSetDepthBias {units,0,slope}` when
front offset enabled. Projection depth scale `scaleZ=2/depthSpan`; normalized bias becomes
~`offset_norm*depthSpan` world along light; slope scales with projected depth gradient (grows
with coarser texel). Middle larger depth span/3-4x texel => larger bias than near, shifting edge/
contact and suppressing self-shadow at seam. `mDepthBias=-0.2` and bias params consumers not
fully verified; do not assume they compensate.

### 2.6 Receiver normal offset, dither, filter

- Normal offset mask lines 190-214: `20*(1-|N.L|)^9` world units along reconstructed normal;
  world-space shared by cascades; interacts with resolution/bias on rough/sloped/foliage.
- Dither lines 330-392: screen hash [-1,1]; offset `0.01*mNoiseWidth*dither` normalized shadow UV;
  second compare 1.5x offset. World penumbra radius scales with cascade world extent (middle 3-4x
  if nonzero). Actual retail `mNoiseWidth` was open; later measured **0** console (`N` row), so
  dither zero in this build.
- Built-in footprint filter (`area_sample.h`): rewrites both compares to `wwhdShadowWide`; at
  `smax<=2` single game compare. Middle magnified near seam (e.g. mask pixel ~`420*0.002138`~
  0.9 world vs middle texel ~3.2 => `smax~0.3`), so bypasses; edge width ~6.4 world vs near ~1.6.
  At grazing/far `smax>2` line up to taps cap (8/12 at 1024/2048), support 9/13 host texels.
  Later coarse box/box5 addresses magnified coarse regime.

### 2.7 Live crop size

Mode2 `mWorkspace.mDiameter` recomputed from current band each pass; every resize re-rasterizes
map and changes world texel size ("breathing"). Old `shadow_fit.h` hold removed 2026-12-22 then
reduced follow-up restored tight crop/hold; current stable full-slice crop/holds in
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md).

### 2.8 60 Hz culling mismatch (port-specific; still open)

`hook_027987BC` blends `surface.mpDistances` only when `g_in_shadow_pass && split_blend_on()`
and records values to restore after `drawShadowPass`; next pass worker cull job reads restored
30 Hz values. `interp.cpp:1085-1133` `shadow_cascades_launch` copies step's exact camera view/
projection into `mem::kFixShadowCam` on record/40 fps blended record passes; hook `027C93A8`
points worker r5/r6 there; still chooses/reads 30 Hz splits, not interpolated draws. On 60 fps
blended pass (t<1) receiver selection/projections use interpolated splits/fades while cull uses
exact 30 Hz; caster near band edge can be culled from interpolated map, missing/pop at seam.
`WWHD_INTERP_SHADOW_SPLIT=0` clean A/B. Log `[interp] shadow cascades: camera ... not taken from
exact camera` once if exact camera path failed (separate cull-camera inconsistency).

## 3. Root cause table

| # | Cause | Where confirmed | Effect | Confidence |
|---:|---|---|---|---|
| 1 | Band-width texel density jump (~3.3-3.4x far/middle + shared N) | decomp `calculateShadowRanges`/projection math | middle 3-4x coarser immediately after split; edges snap sharp/blurry | Certain, primary |
| 2 | Mode1 tight rect vs mode2 3D-diagonal square (waste/anisotropy) | `configureProjection`, `drawShadowPass`, trace cp | middle loses 10-50% linear; sampling shapes differ | Certain, primary |
| 3 | Hard per-pixel switch, no internal crossfade; split sweeps | mask GLSL, ranges; fade only outer | visible seam line; objects pop when seam crosses | Certain, primary |
| 4 | Single normalized caster offset 3/80 -> world bias scales with depth range/texel | bias setup, deko draw, Low notes | edge offset/shape jump, contact/self-shadow changes | High, magnitude measured later |
| 5 | Middle can't resolve thin foliage alpha cutouts | same lists cascades0/1; 3-4x texel ratio | leaves/branches vanish/merge; bush shadow shape pops | High, primary for bushes |
| 6 | Dither world radius scales with extent; middle magnified; filter bypass/cap | mask GLSL, filter, projection math | middle edge wider/noisier at seam; grazing cap waves | High; dither later measured 0 |
| 7 | Mode2 crop side live per pass | hook/history | middle detail breathes/boils while moving | Medium-high (addressed by holds) |
| 8 | 60 fps split interp vs exact cull job | split hook restore; interp cull exact camera | missing casters near moving band edges only >=60/40 fps; A/B env | Medium, port-specific, open |
| 9 | D16 precision/depth span differs by cascade | `is_shadow_map` format5/D16, depth scale | depth compare jitter/acne difference at seam | Low-medium; quantify first |
| 10 | No cascade-specific caster LOD/cull for 0/1 | `drawShadowCascade` same lists; cascade2 models-only | rules out caster-set difference near/middle | Certain (negative) |
| 11 | Split motion + camera-derived middle/far | ranges, 60 fps blend | amplifier sweeps discontinuities | Certain, amplifier |

Notes: `mCascadeScales`, `mBiasParameters`, `mDepthBias` not source of main resolution
difference (consumers unverified); mask normal offset explicit `20*(1-|N.L|)^9`; `drawShadowCascade`
same lists cascades0/1; cascade2 models-only separate far-handoff pop; both TV/GamePad surfaces
have own `ShadowContext` per cascade stride `0x5B4`, fixes must be per context.

## 4. Ways to unify detail (ordered effort/risk; verdicts at time)

Every option evaluated against 30 fps 1280x720 at stock 1020 MHz CPU/384 MHz GPU, no console
verification at time.

### 4.1 Free same-pass options

#### A. Make middle/far projection tight instead of diagonal square

1. **A1 use mode1 for cascades1/2**: same tight rectangle; saves ~10-40% linear long axis, more
   short; removes mode mismatch, both anisotropic. **Complication:** mode1 no `quantizeDown`;
   without host origin quantization walking grid crawl returns; need quantize projection x/y
   translation to `2/mapPixels` (hook `027C8270` or after configure) for every cascade, ensure
   cull uses same; also depth range tight and bias still needs scaling. Implement via runtime
   mode override before `updateShadowSurface` consumes it; test `M`/`B` rows. **Not implemented**
   (deferred due offline origin/cull risk; mode2 tight side chosen).
2. **A2 keep mode2, shrink square to tight footprint side** (`max(extentX,extentY)*1.06` +
   windowed hold): preserves mode2 quantized origin; tested math from removed `shadow_fit.h`;
   square isotropic; ~1.3x area gain (~10-15% linear typical). Margin 1.06 for dither/normal
   offset. Better long-term deterministic quantized side/deadband. **Implemented then evolved
   into stable full-slice 3D-diameter side holds** (see stability-ideas doc).
   **Verdict A:** cheapest quality gain; reduces density mismatch 1.2-1.5x linear, not enough
   alone.

#### B. Normalize caster bias per cascade (constant world-space)

Use per-cascade scale on polygon offset registers/deko draw so world caster displacement equal
near/middle. Directions: match middle down to near (preserves near contact, risks middle acne);
match near up to middle (cleaner near, risks peter-panning/contact loss); middle ground calibrated
on far-edge/near-grazing; scale slope separately from constant. Implementation: hook
`02737D54` receives `info` with `mIndex` at `+0` can set current-cascade marker, or deko-side
scale in `draw.cpp` (only shadow-map draws; thread-local/per-surface handoff; per-context TV/
GamePad). **Verdict B:** high value shape/offset, free GPU, needs calibration/acne checks; later
implemented via `shadow_bias.h`/atomics and fixed reference.

#### C. Normalize receiver dither/filter softness across cascades

- Dither: scale offset per selected cascade by `nearExtent/thisExtent` or inject per-cascade
  noise uniform; needs mask rewrite before two compare calls, careful derivative handling, test
  shape/key/version. Later measured `mNoiseWidth=0` => closed/inert.
- Filter softness: footprint-aware width good band-limiting, but magnified middle hardware 2x2
  gives ~2 middle texels (~6 units) blur vs near ~1.6; cannot sharpen middle by filtering.
  Reduce near via E2 or raise middle resolution via F2; do not blindly widen middle filter.
- Normal offset world-space shared; leave alone unless rough-normal artifacts measured.

#### D. Mask crossfade at internal near/middle split

Standard CSM stabilization: near threshold compute blend weight over small world/depth band,
sample both cascades with same screen dither offsets, mix results. Fixes hard line/temporal
pop; does not fix middle lower resolution; with different bias/dither can ghost double edges or
dark/light band unless normalized. Band width 10-20% split or fixed 50-150 units; too wide
doubles cost/ghosts two casters. Implementation: need receiver depth `-R2i.z`, thresholds uf[1..3],
weights; `rewrite_shadow_area` expects exactly 2 texture calls; add 4 calls/helper; derivatives
must be outside divergent branch; options (a) inside helper (b) per-cascade helper/calls (c)
band branch (d) precompute both UVs + filter helper; bump `kTransVersion`, variant key, offline
compile. Keep extra sampling inside band branch; measure Maxwell warp divergence.
**Verdict D:** strongest low-cost pop-in fix; medium shader complexity; later implemented
`kShadowCrossfadeBand=0.10`, split slot bug fixed (see implementation doc).

### 4.2 Same layers, different split allocation (no new pass/renderer)

#### E1. Move near/middle split outward (reduce detail on near)

Moving `middle` closer to `far` reduces `far/middle` but mode2 square dominated by band far
plane (`far`), so moving middle barely increases middle detail; mainly coarsens near until texels
approach. Zero renderer/pass cost; split hook `027987BC` and fade `027FB678`; loses crisp near
bush/rock detail. Cheap A/B to quantify "middle too blurry" vs "near too sharp"; not recommended
final.

#### E2. Render near at lower effective resolution / blur near by distance

Half-res near layer/mode2 square (wastes 1.3-2x texels, removes anisotropy) or depth-dependent
minimum blur footprint in mask: at receiver depth r, desired blur world width ≈ middle texel size
(`f*2.354/N`), near loses detail only approaching seam. Shader clamp footprint at depth-scaled
floor selecting wider taps even `smax<=2`; increases near tap cost, deliberately throws away
resolution. Lower-res near map cheaper fill but per-cascade target sizing. **Verdict:** useful
softness equalizer with crossfade; preserve close-up sharpness; not "most beautiful" alone.
Not implemented.

#### E3. Shrink world shadow range (`far`)

Lowering `far` improves middle crop density at cost of losing world shadows beyond new far
(cascade2 models-only); could combine third world cascade/far-actor retention. Not a detail
unification fix alone; don't silently regress world range.

### 4.3 Add real detail to middle

#### F1. Raise global Shadow maps scale (2x)

2048 maps both cascades 2x denser; 3-4x ratio remains; only shifts both finer. Near gets less
visual benefit already near mask-pixel resolution. UI reports ~17-20% slower busiest views;
memory ~25 MB for 3 D16 layers at 2048 vs ~6 MB at 1024 plus 4x fill/clear. Part of "High"
player setting, not solution alone.

#### F2. Selective higher resolution for middle cascade (per-layer resolution)

Direct add detail on medium without new pass/draw count. Target near1x(or lower)/middle2x(maybe
2.5x)/far0.5-1x; normal layout middle 2x lowers seam ratio ~3.5-4x -> ~1.7-2x, combined tight
crop/bias/crossfade close.

Approaches:
1. **Single larger array with quadrants (recommended prototype):** allocate `2048x2048x3`
   (~25 MB) but render near/far into 1024 quadrant (viewport/scissor scaled) while middle uses
   full 2048. Mask scales UV for near/far by 0.5, middle full UV; per-cascade filter config uses
   effective texel width. Preserves guest 3-layer array/matrices; only host target scaling,
   clear region, viewport, mask sampling/filter per-layer aware. Clear could restrict to used
   quadrants or accept full clear; measure. Memory +19 MB vs Default; fill rises only middle
   (~+1/3 shadow raster at 4x plus clear); CPU draw submission unchanged; cheaper than High or
   new cascade/pass; lets 30 fps realistic in CPU-bound views. Substantial deko+mask change
   affects `shadow_map_pixels` global/filter key (must become per-cascade), trace mapPx,
   `is_shadow_map`/resize, `draw.cpp` viewport/scissor, filter helper.
2. **Separate textures per cascade/atlas:** flexible but needs replacing single sampler2DArrayShadow
   with separate samplers/atlas, larger renderer change.
3. **Guest surface size metaprogramming:** guest physically renders 1024x1024x3; deko imitates
   per-layer resolution only in host renderer/shader; can't get different res from guest API.

Complications: filter assumes one `render::shadow_map_pixels()`; per-layer needs shader key
including layer/config; UV scaling changes world dither radius (account if nonzero); viewport/
scissor quadrant orientation must match mask UV (later actor quarter failed opposite corners on
deko; verify); clear cost full 2048 ~4x unless quadrant clear/custom; memory tight budget. **Verdict F2:**
likely best quality/perf if deko complexity accepted; implement after A/B/D to see if tight crop
+crossfade enough. **Status later:** static near-only 2x landed (near 2048/middle-far 1024 in
existing 2048 allocation); ablation showed middle-2x helped top-down/flat view only (diagnostic
removed); selective middle 2x still unshipped idea in flat-surface ideas PREP-1.

#### F3. Alpha-test/coverage preservation for foliage casters

Independent of map resolution: downsampled alpha-tested leaves lose coverage in middle/far;
bias alpha test threshold lower for shadow casters in coarse cascades (conservative coverage,
thicker/complete shadows), separate alpha-test LOD/conservative rasterization. Reduces bushes
vanishing/merging in middle; changes shape/thickness; needs foliage A/B. Cannot fix rocks; not
substitute for resolution/unification; targeted follow-up. Still untested (flat ideas PREP-9).

### 4.4 More cascades / reallocating existing three layers

Three layers/matrices exist; third layer far actor-only `[far,14000]` is key resource for world
pass without extending engine.

#### G1. Reclaim cascade 2 as third world+actor cascade

Change `drawShadowCascade` so cascade 2 draws world/extra/opaque/translucent/effect/last (set
`sLayerShadowDrawExtraCascades` `GD(0x101F89DC)` or hook `02737D54`). Splits three world bands
`[30,s1,s2,far]` with cascade2 `[s2,far]` rather than `[far,14000]`; depth/split array has four
values `[near,middle,far,depth]`: use `depth=far`, override `mpDistances`/fade in
`hook_027987BC`/`027FB678`/mask uniforms to fade at new far instead of 14000. Equal ratios
`r`: `s2=r*s1`, `far=r*s2=r^2*s1` => `r=sqrt(far/s1)`, `s2=sqrt(s1*far)`. Keeping current near
`s1=middle` e.g. 420/far1395 gives `s2≈765`, `r≈1.82`: near unchanged, middle band much finer
(extent765 vs1395), far world band keeps old middle texel size; seam ratios ~3.4x -> ~1.8x;
larger `s1` drops near detail/unifies further to ~1 factor. Cost: cascade2 currently models-only;
world lists add world casters to one more pass; total shadow draw count rises (~20-40% more
shadow draws typical; measure); CPU draw submission significant at 30 fps; GPU fill+layer
unchanged; cull job already has 3 contexts. Far actor shadows beyond old far disappear (only
far actor shadows over distant scenery/water lost); fourth layer/pass keeps them. Moderate
implementation: hooks already intercept splits/fades; force cascade2 lists/gate; set `mpDistances
[3]`/far fade/mask uniforms consistently; cull job same splits; trace. **Verdict G1:** strong
candidate if perf allows; solves density ratio across surfaces without renderer/shader target
complexity, cost extra world draws + loss far actors. Note later cascade2 world lists were
enabled under consistent detail **without** reclaiming far band (keeps far actor range), so G1's
full change (moving far world band) remains open; flat ideas PREP-11.

#### G2. Full four cascades (three world + far actor)

Use engine extended to 4 cascades as removed Continuous+ did: 4 guest shadow views/splits/
layers, mask selects four matrices, cascade3 models-only far actors `[worldFar,14000]`. Prior
implementation/logs in [shadow-multipass-rewrite.md](shadow-multipass-rewrite.md), deleted
source in git history (`05fae7d^`), hooks `02736390`, `027984FC`, `0278FF3C`, `02737D54`.
Quality: split `[30,far]` into three world bands ratio ~2 and keep far actors; with dense split/
tight projection near/middle seam ~1.5-2x; combined crossfade/bias normalization visually
smooth. Cost: one extra pass/layer, extra shadow draws (cascade3 models-only similar current
cascade2; extra world pass cost), 4-layer 1024 ~8 MB, mask four-branch rewrite/DKSH invalidation,
guest hooks/retranslate, extra view/projection/cull state per TV/GamePad, history of far-fade/
cull bugs. CPU draw submission likely bottleneck at 30 fps; measure. Risk: prior four-cascade
mode removed with shadow options; reintroducing fixed default bigger regression surface, needs
re-translating `build/gen` (console offline; prep locally); keep old code reference, simplify one
layout no per-mode/user option, retest far fade/cull exact camera/4-layer key/filter integration/
GamePad. **Verdict G2:** cleanest final architecture if perf holds; high effort/risk; only after
G1/F2/crossfade measurements show remaining pop unacceptable.

#### G3. Merge near+middle into one world cascade (old Continuous idea, fixed)

One world cascade `[30,far]` + far actor; removed Continuous 3.5x maps; uniform density across
world band, no near/middle seam/detail mismatch. Needs ~3584^2x3 D16 (~77 MB) at Original or
4.5x extended (~127 MB), substantially more shadow fill; previous docs cost and user removed
mode; not recommended unless quality dominates performance; only way to make seam mathematically
absent without multiple passes.

### 4.5 Secondary ideas evaluated/rejected

| Idea | Why might help | Why not preferred/risks |
|---|---|---|
| Fixed cascade regions (BlueWake 1250/5000/20000, whole-texel snap) | removes resize/jitter, static layout | still 1024 map per band ~4x ratio; loses HD adaptive reach; still needs crossfade/unification; fallback only |
| Global fixed wider PCF box/higher strength | smoothing binary flips | blurs near/middle in host texels/world mismatch; no resolution recovery; old tests too soft, still grazing/edge waves; adaptive loops wrecked fps; do not repeat |
| Lower whole map resolution/0.25x far map | frees memory/fill | worsens detail difference unless near reduced; not unification |
| Shadow-map LOD/mip/prefiltered visibility | soften far/grazing/extreme footprints | not near/middle density fix; average depth not coverage; compare sampler no mip/aniso path in deko; large renderer change; far-edge doc B |
| Temporal reprojection/history | raise effective resolution | ghosting moving casters/Link/cuts; 30/60 interp; not worth complexity; rejected |
| Dither/normal-offset removal | simplifies mask | dither game penumbra (measured 0 later); normal offset game look; earlier dither experiments changed look without fixing boil; measure first, normalize per cascade instead |
| BlueWake finite-far receiver reconstruction/slope bias | real original-code improvements | separate receiver accuracy; later receiver fix; doesn't equalize map texel density; don't conflate seam pop |
| Alpha-only shadow PS/caster instancing | performance not quality | could pay for F2/G1/G2 reducing draw overhead; orthogonal, no detail effect |
| Split hold fixed global layout | stops crop resizing | widened fixed map over larger slice visible worse, removed; do not re-add wide hold; tight-side/deterministic crop hold different/safe |
| Mode0 fit for far cascades + host origin quantization | retail fit orientation, avoids square waste | complex projection orientation; quantizing origin/cull/mask consistency more work than mode1+quantization; research only |

## 5. Recommended phased plan (historical; later executed in part)

### Phase 0 — measure before changing

1. Console capture `shadowtrace` `S/B/M` in rock/bush pop scene; compute per cascade projected
   world extent from `cp[0]/cp[5]/cp[10]` and host map pixels; world/texel and angular texel at
   receiver depth; near/middle ratio; crop side changes over time (`B` diamNow/used/game), resize
   count; expected caster bias from depth span (`2/scaleZ`) and 3/80 registers. Derived debug log
   (`texel_world_x/y`, `texel_angle` at split) later optional.
2. A/B `WWHD_INTERP_SHADOW_SPLIT=0` at 60 fps and `WWHD_SHADOW_STABLE=0` to separate cull-interp
   mismatch and far projection effects; check exact-camera warning.
3. Confirm whether `Shadow maps` 0.5/1/2 changes perception (ratio constant; if pop
   proportionally better/worse, note absolute resolution role).
4. Player observation (no agent screenshots) fixed rock/bush/ground view: mark near/middle seam,
   especially large rock spanning split; note pop softness (resolution/dither/filter), position/
   size (bias), leaf disappearance (thin-caster coverage), or 60 fps only (cull mismatch).

### Phase 1 — low-risk same-pass fixes

1. A+B projection/crop + bias normalization: A1/A2, then normalize caster polygon offset per
   cascade; zero extra passes, small debug/test. Expected middle detail +15-40% linear, seam
   bias/shape jump mostly removed.
2. C dither/softness: measure actual `mNoiseWidth`/`uf[19].x`; scale per cascade if nonzero;
   optional depth-aware filter floor only if near softness mismatch remains; evaluate near
   sharpness carefully.
3. D mask crossfade at near/middle threshold (optionally far later) to remove hard line/pop;
   integrate footprint filter extra samples; bump `kTransVersion`.
4. Keep `mBlend`/fade outer-only; don't confuse outer fade with internal crossfade.

### Phase 2 — real medium detail gain/new world pass (choose after Phase1 + console perf)

- GPU fill headroom but CPU tight: F2 selective middle 2x in 2048 array quadrant (+A/B/C/D);
  middle resolution ratio ~1.7-2x, no extra draws; more renderer work per-layer target/UV/filter/
  clear/keys.
- CPU draw headroom and far actors expendable: G1 reclaim cascade2 third world+actor with
  equal-ratio splits `[30,s1,s2,far]`, world lists; reuses 3-layer engine/mask; no new map;
  extra world draws; far actors beyond far lost.
- Neither enough/far actors must stay: G2 full 4-cascade simplified from removed Continuous,
  fixed layout +A/B/C/D; measure 30 fps/clocks with perf_test before restoring.

### Phase 3 — verification/safeguards

- TV and GamePad contexts (split/crop/bias per context, no state leak).
- 60/30 fps modes; interpolated splits/fades matched by cull job (Phase0-8 mismatch fixed
  conservatively: cull union before/after bands or share drawn splits, or disable blend if
  unsafe).
- Coverage margins: tight crops need margin for normal offset/dither; missing caster at screen
  edge worse than slightly larger crop.
- Test scenes: close rocks hard sloped silhouettes; large rocks spanning split; bushes/foliage
  alpha cutouts; grass/tree leaves moving wind; actors near seam; water/rock walls grazing;
  camera pitch/yaw in place; Link forward/back across seam; fast run/walk; 60 fps blended passes.
- Check no acne/peter-panning after bias, no ghost double edges after crossfade, no dark/light
  seam band, no edge clipping at 1.06, no new shader translation failures (offline DKSH/UAM +
  console first-use), no DKSH/`kTransVersion` mismatch.
- Perf: stock clocks CPU1020/GPU384; compare render-thread CPU/GPU shadow pass/clear via
  `perf_test.py`; keep 30 fps at 1280x720; new test switches Dev/[dev] off by default/player
  defaults unchanged.
- Document chosen implementation in shadow-system.md and update research pages; do not
  resurrect removed player-facing options (internal Default fixes).

## 6. Open measurements that decide between options

1. Actual `mNoiseWidth`/mask `uf_remappedPS[19].x` (later measured **0** console).
2. Actual `mCroppedProjection` x/y/z scales for cascade0/1 same frame Default scene (exact
   density ratio; early traces were Continuous/Continuous+).
3. World-space displacement of 3/80 caster bias per cascade (measure static caster edge offset
   or compute from `scaleZ`+polygon offset units; confirm A/B or numeric frame compare).
4. How much reported motion pop is 60 fps only (`WWHD_INTERP_SHADOW_SPLIT=0` A/B).
5. Cost of extra shadow pass (world draw submission vs GPU fill) and selective 2x middle map on
   handheld 384 MHz profile; `perf_test.py` + clocks line.
6. Whether actual `mUse16Unorm`/D16 depth precision or `mDepthBias`/environment fields add
   second-order edge shift; likely small, measure before ignoring.
7. How much game non-Default special/demo camera ranges switch; solution must not break
   `calculateShadowRanges` special branches/fade paths.

## 7. Files and addresses used

Decomp (read-only): `hd/hd_layer_shadow.cpp`/`.h` (cascades, ranges, pass, draw lists, bias,
tuning; offsets `+0x254` count, `+0x264` distances, `+0x2C0` views, `+0x7C` mode, `+0x2C4`
shadow matrix, env `+0x74` matrices/`+0x174` distances/`+0x1D4` fades, camera `+0x258` eye/
`+0x264` target/`+0x280` height/`+0x7CC` height offset); `agl/ShadowProjection.cpp` (modes0/1/2,
square crop, quantizeDown); `ShadowProjectionFit.cpp`; `ShadowBoundsCollection.cpp` (dimensions
1024, mSecondProjection); `ShadowPlaneUpdate.cpp`/`ShadowPlanes.cpp`/`ShadowGeometry.cpp` (slice
corners/workspace/diameter/planes); `ShadowView.cpp`; `ShadowUniformUpdate.cpp` (mask uniforms);
`ShadowPrePass*.cpp`/`ShadowRenderPass.cpp`/`ShadowMipPass.cpp`/`ShadowFrameSetup.cpp`/
`ShadowMap.cpp`/`ShadowViewport.cpp` (mask params/defaults, blur/mip chain, depth D16/D24,
clear/sampler); `ShadowCameraOverride.cpp`; `build/mask_gl/239a8daca05e5fd9_ps.glsl`.

Port source: `interp_fx.cpp` (`stabilize_far_cascades`, `hook_027987BC`/`027FB678`,
`hook_027C8270`, `g_in_shadow_pass`, weak stubs removed hooks); `interp.cpp:1085-1133` exact
camera/cull worker; `fog_pin.cpp` shadow-pass fog; `gfx/area_sample.h` filter family/
`shadow_filter_config`; `deko/shaders_dk.cpp` mask key/filter log/`kTransVersion`/invalidation;
`deko/surfaces.cpp` map scale/`is_shadow_map`/resize/clear log; `deko/draw.cpp` depth-only
shadow draws, batch memo, polygon offset to deko depth bias, pass profiles; `renderer.{h,cpp}`
`shadow_map_pixels`; `shadow_trace.{h,cpp}` `S/V/B/M/C/N`; `platform/debug_switch.cpp`
commands; `deko/formats.cpp`/`descriptors.cpp` Z16/compare mapping. Evidence artifacts:
`build/shadowtrace-session.log`, `deployed-filter.log`, `split-fix.log`, `fix-far-latest.log`.
Current offsets/addresses: [shadow-system.md](shadow-system.md) §6.
