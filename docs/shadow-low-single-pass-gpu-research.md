# Removed Shadow details modes and Low single-pass GPU research (historical)

> **Historical document (removed 2026-12-22).** All Shadow details modes (Default /
> Continuous / Continuous+ / Detailed) and the associated Shadow filtering, Shadow fit,
> Shadow passes and shadow-distance code/options were removed. The current system is
> Default-only plus the Picture tab's **Shadow maps** option. See
> [shadow-system.md](shadow-system.md) for the current reference. Headers/tests such as
> `shadow_distance.h` and `shadow_fit.h` referenced below no longer exist.
>
> This page merges the former `shadow-distance-plan.md` (removed modes/settings/layout
> history) with the Low single-pass GPU cost research.

Related: [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (mask/pipeline/filter),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) (crop hold,
host-texel grid, current stability work),
[shadow-multipass-rewrite.md](shadow-multipass-rewrite.md) (removed four-cascade plan),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md) (grazing footprint experiments).

---

## 1. Removed Shadow details setting and layouts

**Shadow details** was saved as `switchShadowDistance`; choices **Default / Continuous /
Continuous+ / Detailed**. Default is the game's own three-cascade distances. The earlier
**Shadow passes** option was tried and removed; its layout became Continuous. **Shadow
filtering** (0 off, 1-5 footprint-aware anisotropic taps 8/12/16/20/24 with strength
1.00/1.25/1.50/1.75/2.00) and Dev **Shadow fit** (off/quantize/tight) were removed later;
the fixed built-in footprint filter replaced them. Removed debug/raw commands:
`shadowdistance`, `shadowfilter`, `shadowfit`; `switchShadowDistance`,
`switchShadowFiltering`, `shadow_pass` keys no longer read. **Shadow maps** (`switchShadowScale`
0.5/1/2) survived as a player option that multiplied the mode factor.

| Setting/mode (historical) | What it did |
|---|---|
| **Default** | Game's own cascade distances (pixel-identical), map 1x. |
| **Continuous** (formerly Low) | Removes near pass: cascade 1 covers `[near, far]` (near + middle lengths); map **3.5x**; cascade 0 draws skipped (~third fewer shadow draws); merged cascade cropped to tight footprint and held. |
| **Continuous+** | Continuous with merged band one game near length longer (`far` + 970, ends beyond game far; actor band keeps length and moves out); map **4.5x** (4608 at maps 1x, ~127 MB) to keep density. |
| **Detailed** (formerly Very high) | Near pass 3.5x game's near pass (3x + 0.5x); middle/actor lengths kept, shifted out; middle/far seam 5850; maps **4x** (4096, ~100 MB). |
| **High** (removed earlier; saved "high" read as Default) | Near pass 1.5x, middle/actor lengths kept; seam 3910; map 1.5x. |

Layouts at normal 30/1000/3425/14000 camera (historical):

| Mode | near | middle | far | depth | map |
|---|---:|---:|---:|---:|---:|
| Low | 30 | 30 | 3425 | 14000 | 3584 (3.5x) |
| Default | 30 | 1000 | 3425 | 14000 | 1024 |
| High | 30 | 1485 | 3910 | 14485 | 1536 (1.5x) |
| Very high | 30 | 3425 | 5850 | 16425 | 4096 (4x) |

Band-length density (relative only; mode-2 square is 2-4x band length, see §1.1):
Default 0.95 / 2.4 / 10.3 units/texel (near/middle/actor). Low: merged ~0.6 at 4x; High near
0.95, middle 1.58, actor 6.9; Detailed near 0.83, middle 0.59, actor 2.58. World pass lengths:
Low near 0 / middle 3395 / actor 10575; Default 970/2425/10575; High 1455/2425/10575;
Detailed 3395/2425/10575.

Game shadow facts that remain true (full current pipeline in [shadow-system.md](shadow-system.md)):
three-cascade D16 array 1024x1024, `mCascadeCount=3`, `mResolution=1024x1024`, initial
`mCascadeDistances=(1400,1600,3900,4100)`, `mCascadeScales=(0.5,2,4,2)`,
`mBiasParameters=(1.25,1.75,0.001,0.0001)`, `mDepthBias=-0.2`; ranges `middle =
clamp(2.5*|eye-target| - 4*heightAdjustment,300,1000)`, `far = middle + clamp(2.5*(middle-30),
500,2500)`, `near=30`, `depth=14000`; cascades 0/1 draw world+actors+effects, cascade 2
models only; one normalized-depth caster polygon offset (`3/80`) applies to all cascades so
world reach scales with texel and depth span; `mCascadeScales`/`mBiasParameters`/`mDepthBias`
consumers unverified and not the mask's normal offset (mask uses `20*(1-|N.L|)^9`); `mBlend=0.45`
unused.

### 1.1 Why Low's near field looked clean and the density caveat

Low's near objects were drawn in cascade 1, not cascade 0. Three things at once made it clean:
the 4x map density; the near fade moved to the near plane (`f[0]=near`, shadows ~30-230 units
dimmed); and cascade 1's **world-space caster depth bias** (normalized 3/80 × coarse span/texel
pushes casters several world units while fine near pass pushes a fraction, so near pass
self-shadowed leaves). Low had no near/middle seam because cascade 0's band was empty. Fade
**widths** stayed game's own (200/970); scaling them with the pass made near transition ~1050
wide and looked blurred (Eden, 2026-12-03). Density tables are relative: mode 2 crops to the
slice far-plane diagonal (2-4x band length); actor crop sized by 14000 far plane; square loses
~a third texels vs tight side.

Continuous+ math: normal camera Continuous merged band 30/30/3425/14000 (3395 long, 3584 texels
at 3.5x). Continuous+ adds one near length 970 -> `30/30/4395/14970` (4365 long, actor 10575
moved out); map factor `3.5 * 4365/3395 = 4.5x` (4608, ~127 MB); tight crop far plane grows
4395/3425 = 1.2832 so 4.5x lands within 0.2% of Continuous density. Low's split transform:
`s[1]=s[0]` (30/30/3425/14000); fade near start = near plane, far start = original far -
farWidth (width 970). Cascade 0 draws skipped in `hook_02737D54`; its layer cleared once then
skipped. B actor-quarter map was tried and reverted: quarter draw viewport and mask uv quarter
land on opposite corners on deko (big moving horizon shadow); separate-texture B1 needs second
sampler, not worth it for models-only far.

### 1.2 Could middle be as detailed as near?

Middle draws same geometry and registers as near, but normalized depth offset gives much larger
world-space caster bias. Density has two variables: band length and map size. Shrinking middle
band is only in-layout density gain (Continuous removes seam and gives cascade 1 whole band at
4x: uniform coarse grain). Raising map scale: 4x = 4096 (~100 MB), 8x = 8192 (~400 MB) too
costly. Fourth cascade impossible in game data (3 matrices/slices/depth array).

### 1.3 Removed code notes (historical)

Removed: `runtime/src/gfx/shadow_distance.h` (`ShadowDistance` enum/splits/fades transforms),
`renderer` `shadow_distance`/`set_shadow_distance` (`WWHD_SHADOW_DISTANCE` env), settings row
`switchShadowDistance`, UI text in six languages, debug `shadowdistance`, test
`shadow_distance_test.cpp`; `shadow_fit.h`/`shadow_fit_test.cpp`; `rewrite_shadow_multipass`
and per-mode mask key; hooks `027C9AFC`, `027F1088`; pass-through stubs `02736390`,
`02737D54`, `027984FC` remain only because current `build/gen` calls them (remove after next
translation). `shadow_distance.h` unit tests checked split/fade transforms and setting names.
Distance/fade hooks (`027987BC`, `027FB678`) remain for 60 fps split/fade interpolation.
`hook_02737D54` skip of cascade 0 was for Continuous; do **not** skip shared
`drawShadowList`/`027F1088` (scene pass also calls it -> no shadows and missing eyes).
`__attribute__((weak))` `f_027C8270_orig` stays because `build/gen` translated without hook
can link; hook `02736C10` logs once if missing.

### 1.4 Removed Passes setting history

Shadow passes (Default/Low) skipped cascade 0 draw lists (`027F1088`) and let cascade 1 cover
`[near,far]`. It removed near bush self-shadow pop and a third of shadow draws, but with
cascade 1 over ~3400 units on a 1024 map near shadows sat ~2 texels (~6.6 units) from their
caster; sampling with near 0.5 offset made every receiver sample its own texel depth (whole
world darkened); 1.5x maps halved displacement but cost ~50% more shadow pixels. Re-added as
Low/Continuous with 4x maps.

### 1.5 Animated-caster shimmer finding (historical, later superseded)

Reported after High/Very high: while Link walked/ran shadow edges buzzed; standing still was
stable; inanimate shadows stable. Player isolated it to **animated casters** (trees, grass):
stable while standing even if objects sway; noisy when moving. Ruled out cascade grid:
cascade 0 mode 1 origin not quantized; a test build snapped cascade 0 origin and held a normal
band, changed nothing; middle cascade (already snapped) shimmered too. Shape: far edges boil,
near edges stable; walking toward/away boils, across not; close worse than far; freezing wind
sway changed nothing -> per-pixel position jumps as camera moves. Seam near/middle separately
blended different texel/bias renderings. Area-sample fixes (Gaussian taps, gather rays)
remained; dither rewrite small/not in tree. Later root cause/fix: the mask lookup binary flip
and v2 footprint filter ([shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) §5 B0),
then receiver center-depth fix and fixed box5 ([shadow-system.md](shadow-system.md)).

---

## 2. Low/Continuous cost model and techniques

The historical question: keep one uniform world pass at 3.5x/4x maps; bring GPU cost down
without losing near sharpness/uniformity/pop-in. Constraints: one world pass (no near/middle
seam); same near units/texel and cast-edge detail; crop held/world-anchored, no per-frame
resize; near fade/caster bias behaviour preserved.

Cost model for merged cascade 1: `N` = map width (4096 at 4x cap), `S = 2*b*K` mode-2 crop
side (`b` band far edge, `K = tan(fov/2)*sqrt(1+aspect^2)` ≈1.18 at 60°/16:9, so `S≈2.36b`),
`t=S/N` world units/texel, `L=3` layers. Per frame: clear `L*N^2*2 bytes` (D16); world raster
`≈(N/S)^2 * world area`; actor raster `≈(N/S_actor)^2 * actor area` (`S_actor = 2*14000*K`
huge); culling casters within `b`; mask sampling screen px * taps * cache lines (4x map working
set 16x). Examples `N=4096`: normal 30/1000/3425 -> `S=8070`, `t=1.97` units/texel, 100 MB;
test camera middle 420/far 1395 -> `S=3292`, `t=0.80`. 100 MB clear ~3 GB/s write before
raster. Measurements to make: `[dk] shadow map`, `[hitch]` draws, profiler draw count, fixed
view frame time with `perf_test.py`, clear bytes/draws or frame time with clear skipped.

### A. Do not clear the unused layer — implemented (2026-12-03)

Cascade 0 layer was cleared then draws skipped (one third of 4096 clear ~33 MB/frame for a
layer only <30 units could select, where near fade already zero). `surfaces.cpp`
`clear_depth_stencil` drops slice 0 for shadow maps in Low; layer cleared once after mode/scale
change (clear value 1.0 = lit), skipped every frame; state per shadow map (`s->addr`) TV/GamePad
independent. Log `[shadow-layer] Low: cascade 0's map layer is not cleared (NxN, unread)` plus
first three clear lines. Eden 2026-12-03: game clears one layer per cascade (`first 0/1/2, 1
slice each`), skip logs after fresh clear, map 4096x4096, 0 errors, 30 fps; clear CPU
~0.9 ms/s (fast clear), win ~33 MB/frame bandwidth. Risk: none; layer reads only below near
split where fade zeroes shadow; fresh clear leaves 1.0 lit.

### B. Actor layer smaller map — tried and reverted (2026-12-03)

Array shares one `N` across layers. In Low layer 0 unused; layer 1 needs 3.5x density; layer 2
actor crop `2.36*14000 ≈ 33,000` units, at 3584/4096 resolves ~8 units/texel; 1024 -> 3584/4096
costs 12-16x clear/actor raster for marginal gain. Quarter actor form rendered into top-left
quarter (viewport/scissor, mask matrix 0.25 x/y rows, scissored clear) failed on Eden: scaling
draw `mShadowMatrix` reduced world shadows; corrected viewport quarter put draw and mask uv
quarter on opposite corners on deko (one big moving horizon shadow). Reverted: renderer flag,
Dev checkbox, `raw shadowactorquarter`, viewport override, clear scissor, environment matrix
scaling removed. Original B1 (separate actor depth texture 1024/2048 + world 4096, mask samples
two textures) not implemented; needs second texture binding/mask rewrite.

### C. Tight crop to footprint and hold — implemented (2026-12-03)

Mode-2 crops far-plane diagonal `2.36b`, not light-axis footprint. `shadow_fit_tight_side`
computes square containing 8 slice corners in light space; measured ~1.3x texels/unit (~0.87
diagonal linearly). Continuous merged cascade cropped to tight side, held by existing
windowed-peak/ladder hold; map factor 3.5x (was 4x) so 1x maps = 3584 instead of 4096 (~23%
smaller, same near density when tight ratio ≤0.875). Verified Eden: tight side 1463.9 vs game
1925.9 (0.76x), held 1512.3, map 3584, 0.42 vs 0.47 u/texel (~10% finer), 30 fps. Later
stability work changed hold/side again (see stability-ideas doc). Refinement researched:
rectangular/rotated crop to capture anisotropic footprint; map resolution square/baked, later.

### D. Spend the texels by view distance (distance warp) — research only

Only way to keep near density with much smaller `N` in one cascade is distance-dependent
texel size: a projective 4x4 (perspective/trapezoidal/LiSPSM-style) in place of affine light
projection; same matrix in draw and mask keeps them consistent. Math: with view distance `d`,
orthographic maps `u=P*p`, texel `t=S/N`; PSM centred at camera gives `u = u0 + (p-c)*f/(n_z·p)`,
`w=(n_z·p)/d0`, `texel_world(d) ≈ t0*d/d0` (density fine near d0, grows with distance). Choose
`d0` at near band far edge and `f` so map edge lands on far plane footprint: `t(d)=t0` near,
`t0*far/near` far; needed `N` set by near part. Realistic target 2-4x near share at same `N`,
or `N/2-N/3` at same near density, if blockers cleared. Savings same class for clear/raster;
pop-in needs warp parameters quantized/held like crop side; not uniform `z` bias.

Blockers to research: (1) **mask homogeneous divide** — game matrix affine; PSM depth z/w;
check whether mask divides by w (`build/mask_orig.frag` / rewrite); if not, shader needs one
divide; (2) **depth precision/bias** — D16 over perspective z compresses far; caster polygon
offset normalized depth world reach varies across warp, bias may need warp-aware correction;
(3) **projected footprint/cull** — light near plane/casters behind camera; light frustum must
contain whole merged band, perspective centre too close clips casters behind camera;
(4) **configureProjection** builds correction on affine projection; replacing means writing
`mCroppedProjection`/`mSecondProjection` and environment `mMatrices` ourselves; hold must act
on warp parameters not only crop side. Verdict: highest potential (4-9x map cost) and highest
risk; prototype only after A-C and with hold + mask-divide test.

### E. Static caster cache — research only

Most merged pass raster is static world geometry (terrain, houses, trees); animated casters
small fraction; map currently redrawn every frame. Idea: world-anchored static depth map
rendered once/when footprint changes + per-frame animated map; mask compares nearer of two.
Static crop fixed in world over play area; animated map uses game crop. Saving potentially
bulk of world raster; density fixed by world crop must be at least today's near (two-level
static cache realistic; effectively two maps, "single visible cascade" + cached). Seam between
cached/dynamic requires depth min in mask, not cascade cross-fade. Blockers: second static
depth sampler/mask rewrite; update policy when camera leaves cached area; memory of dense
world-anchored map. Verdict after D, not first step.

### F. Culling, submission, depth-only

Merged pass culls whole `[near,far]` radius (inherent to one pass); culling saving without
losing casters not large. Check depth-only "shadow draws without pixel shader" applies to Low
(verify on). Actor pass models-only small.

### G. Mask sampling cost

Mask is full-screen 960x540 pass with 2 compares + optional Shadow filtering box; cost scales
with screen not Low map; map size changes cache working set (4x = 16x bytes; smaller N from
C/D helps). No Low-specific mask saving.

---

## 3. Summary and recommendation (historical)

| Technique | Clear | World raster | Near sharpness | Pop-in | Risk | Effort |
|---|---|---|---|---|---|---|
| A unused layer | -33% | - | same | none | low | small — implemented |
| B actor map | ~1/4 layer 2 clear if scissor | actor 1/4 | same near; actor Default | none | high (quarter corner) | medium — tried/reverted |
| C tight crop | -23% at maps 1x (3.5 vs 4x) | same near density, less far if N drops | same or better | none (hold) | low-medium | small — implemented |
| D distance warp | 4-9x potential | 4-9x potential | same near, softer far | needs held warp | high | large |
| E static cache | large | largest | fixed by cache density | needs world anchor | high | large |

Order: A+C shipped; B reverted; D next large step behind dev flag after mask-divide question;
E research after D. Do not lower `N` uniformly (kills near sharpness); do not add second
visible cascade to merged pass (reintroduces seam); do not re-enable cascade 0 draws.

Acceptance measurements: near sharpness `t=S/N` from `[dk] shadow map`/splits at same Shadow
maps; pop-in pan test (resize only on ladder); GPU `perf_test.py compare-to` with `[dk] clocks`
stock clocks; memory `[dk] shadow map`/pool ≤ today's 100 MB.

Open questions (historical): cascade 0 layer cleared? **Answered yes**; actor layer separate
texture on deko mask?; does mask divide by w? (gate for D); actor 4x visible?; merged-hold
peak frequency; 0.5x Low trade (4x*0.5=2048 near sharpness halves).

Files/addresses: removed `shadow_distance.h`, `hook_02737D54`, `surfaces.cpp` map scale,
`shadow_fit.h`, `hook_027C8270`, `area_sample.h`, `shaders_dk.cpp`; shadow surface clear
`agl/ShadowMap.cpp` (`configureCascadeMapLayer` 0x02796B3C, `finishCascadeMapLayer`
0x02796EEC); current offsets in [shadow-system.md](shadow-system.md) §6.
