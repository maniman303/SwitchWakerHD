# Shadow stabilization plan: stop-at-each-gate

Status: **active plan (updated 2026-12-28)**. Each gate stops as soon as the player confirms
the current situation is good enough; further work starts only for a specific residual
artifact. Current reference: [shadow-system.md](shadow-system.md). Research/implementation
records: [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md),
[shadow-near-gradient-blur.md](shadow-near-gradient-blur.md),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md),
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md),
[shadow-middle-far-handoff.md](shadow-middle-far-handoff.md), and the collected untested/new
ideas for the remaining flat/90° foreground in
[shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md).

## Course correction after Dec 23-25 fixes (why visible impact stayed small)

Earlier fixes (crop/near-fit/depth-span holds, far depth hold, fixed constant-bias reference
with D16 receiver floor, crossfade/consistency work) fixed **shadow-map-state** problems:
grid/scale drift, projection breathing, self-shadow acne, cascade consistency. Verified in
traces (cp0/cp5/cp10 single-valued during turn) but they did not change dominant edge artifact:

1. **Most anti-aliasing bypassed in shipped Default.** Default Original now near 2048/middle
   1024/far 1024. At Outset middle side ~4466.7 => middle texel ~4.36 world units. Captured
   failure view world footprint ~9.7 units per 960x540 mask pixel (4.21 host texels on old
   4608 map at side 10623.7); at Default 1024 that is `smax=2.23` (good angle ~1.16). Coarse
   box applies `smax<=2.5`; footprint kernel only extreme grazing; near single compare
   `smax<=2`. v2 filter was validated at 4.21 texels/px on removed 4608 maps; shipped Default
   sits mostly in magnified/box regime.
2. **Remaining artifact was screen-space sampling/reconstruction, not map drift.** Mask is
   960x540 over 1280x720 depth; original used 2x2 gather farthest-of-four depth and normal
   `20*(1-|N.L|)^9` up to 20 units (~4.6 middle texels), so reconstructed receiver
   position/normal jumped as camera moved even with static map. Robust own-depth/own-normal
   (`wwhdOwnDepth`/`wwhdOwnNormal`) existed only for optional depth-aware blur twins.
3. **Instrumentation saw only CPU-side projections.** `shadowtrace` logs projections/crops,
   stable but cannot see mask receiver reconstruction/active filter branch/screen aliasing;
   changes were bundled/judged as a whole.

### Pivot outcome (2026-12-25)

Diagnostic ablation removed afterward. Result: mask 960x540 vs scene depth 1280x720 => mask
pixel centers at fractional depth-texel phases 1/6, 1/2, 5/6 repeating every three pixels.
Game paired one corner of 2x2 `textureGather` quad with center ray `R0` (other corners with
offset rays) and used farthest depth for `R2i.z`. At grazing angles a depth-texel step is
tens of world units, so receiver lookup slid several shadow texels along view ray in a
screen-fixed 3-pixel pattern swept by moving world edge. Filter-kernel, normal-offset and
resolution ablations changed little at steep angles (middle-2x helped top-down view only);
base `R4i.x` fix alone left corner-vs-center mismatch. Fix `rewrite_shadow_receiver`:
bilinear center depth from exact 3x3 `texelFetch` neighborhood, rebuilt matching normal,
under Dev **Shadow stability improvements**. Details:
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).

## A/B gating rule

Every stabilization change sits behind a Dev-tab option for in-game A/B: existing **Shadow
stability improvements** (`switchShadowStability`, default on, behind Show developer options,
debug `shadowstability [0|1]`), or a new Dev checkbox only if it must be tested separately.
Turning it off restores prior behavior. No player-facing option for stability fixes; changes
must not be always-on outside the Dev switch. **Decision 2026-12-25:** use existing shared
options, no extra checkbox — stability changes (map resolution, mask lookup/filter, receiver
reconstruction, crop/holds) under **Shadow stability improvements**; continuity changes
(crossfade/bias) under **Consistent shadow detail**. Current crop/depth work also requires
**Consistent shadow detail** (`stability = shadow_uniform() && shadow_stability()` in
`hook_027C8270`); `shadowstability 0` disables it.

## Decision rule for every gate

1. **Player check:** player confirms appearance in affected situations (no agent screenshots).
2. **Technical check:** logs/traces show targeted instability gone, 0 failed shaders, stock
   clocks (CPU 1020 MHz, GPU 384 MHz, memory 1331 MHz), no regression below 30 fps at
   reference scene.
3. **Gate:** **good enough -> STOP**; do not implement remaining gates. Otherwise continue
   only to gate matching remaining artifact. Default outcome is **stop**.

## Current baseline (after depth-span fix + receiver/fixed-box work, 2026-12-25/28)

- `shadow_crop.h`, `interp_fx.cpp`, `shadow_crop_test.cpp`: depth-span need = projected 3D
  diameter (rotation-invariant at fixed band); consecutive-low shrinking, headroom ladder
  (depth 1.5 headroom/90 steps; side 1.25/45); near mode-1 x/y extent hold (1.0 headroom).
- Host tests `shadow_crop: ok`, `area_sample: ok`; offline DKSH compile of mask 0 failures.
- Console: scripted Outset rotation/walk went from 18 `[shadow-crop]` before depth fix to 5
  after load; trace 84 `B` rows cp0/cp5/cp10 one unique/context; 0 failed shaders; stock
  clocks. Shadow clear 2048x2048 ~0.8-0.9 ms; shadow 2048x2048 ~1.8-2.8 ms.
- Mask variants verified on console (36327 bytes, 0 failed), receiver rewrite applied; player
  confirmed static/cliff shadows good enough after receiver-grid fix but palm/grass shadows
  still change with animation/walk; fixed `wwhdShadowBox5` (near/middle `smax<=4`) + duplicate
  compare reuse (`kTransVersion` 41) deployed. Remaining follow-up if thin animated shadows
  still change: caster-rasterisation/alpha-coverage component.
- **P0 flat/steep-angle build (2026-12-28, `kTransVersion` 42):** implemented analytic
  receiver-plane footprint (NEW-1), fixed map-axis bounded kernel (NEW-2/3), per-tap receiver
  bias (NEW-4); gated by the existing Dev **Shadow stability improvements** switch. Deployed
  to console (`crc32 ok`), mask `40500 bytes` compiled once (3893 ms, 0 failed) and stability-
  off A/B variant `35292 bytes` compiled (1264 ms, 0 failed), restored on. Offline DKSH/UAM
  compile both variants 0 failures; host tests `area_sample: ok`, `shadow_crop: ok`. Single-boot
  stock-clock reference perf: lava 28.25, windfall 30.00, dragonroost 29.80 fps. Console left
  in Outset village; **player visual approval pending** (flat/90° shimmer + no regressions). The
  whole P0 group has one Dev A/B toggle, **Shadow P0: flat-angle stability** (`switchShadowP0`,
  `shadowp0 [0|1]`), default on and inert while stability is off; future priority groups get
  one toggle each.
- **P1 stability group: FAILED and reverted (2026-12-28).** Implemented NEW-6, PREP-2,
  PREP-1 middle/far 2x, NEW-7, PREP-9, PREP-13 and PREP-14 behind `switchShadowP1`; player
  reported it made the flat/right-angle shadow waves worse. All P1 code, tests, toggle and
  docs were reverted to `2c8d5747` (P0 baseline, `kTransVersion` 42) and redeployed (Outset
  village 28.58 fps, stock clocks). Perf was fine (Outset 28.33 on vs 28.52 off); the failure
  was visual. Likely mechanism: P1 raised shadow-map texels per 960x540 mask pixel (middle/far
  2x, tighter crop) without matching world-space filter support, amplifying mask undersampling/
  moire; split interpolation removal also risked seam motion. New root-cause hypothesis and
  diagnostic order (full-res mask, mask-chain bypass, normal-offset ablation, world-scale
  filter invariance, direct shadow sampling) are in
  `docs/shadow-flat-surface-shimmer-ideas.md`. No further P1-style resolution/crop/kernel
  group until the mask sampling path is diagnosed.
- **P1 replacement (2026-12-29): final-resolution mask chain, on by default.** Full 2x
  primary mask failed the perf gate (Dragon Roost 29.91 -> 20.49 fps, Outset village
  28.38 -> 20.44, GPU ~24 -> ~48 ms), so **Shadow P1: final-resolution mask chain**
  (`switchShadowP1Mask`, default on, inert while stability is off; debug `shadowp1`) keeps
  the primary 640x360 pass and scales only the 160x90/320x180 downsample levels to 2x, so
  lit materials sample a 640x360 mask instead of 320x180. Stock-clock toggle at Outset
  village: 27.92 -> 27.80 fps (-0.12 +-0.05, -0.4%), GPU ~25.6 -> ~26.8 ms. Player visual
  check pending. The old `switchShadowP1` key stays inert.
- **Far cascade side hold (2026-12-29):** the far/actor cascade's crop side was the last
  live camera-derived map state (`mDiameter` changed with camera boom/height/far split as
  the player moved, re-rasterising the far map every frame and making static shadow
  staircases crawl). Under the stability switch it now uses the same rotation-invariant
  diameter ladder hold and host-grid anchor/snap as middle; no GPU cost. Follow-up walk
  trace showed the remaining movement: depth projection translation `cp[11]` changed
  continuously (~3-6 D16 LSB per step) while x/y stayed locked. Added
  `shadow_crop_snap_depth_translation` (snap depth translation to whole `2/65535` clip-z
  steps) for near and mode-2 cascades; zero GPU cost. Player visual check pending.

---

## Gate 0 — Verify current depth-span fix good enough

**Goal:** Confirm deployed baseline needs no further shadow work.
**Player check:** walking/running edges stable enough; turning in place stable enough;
close-ground blockiness and middle acne acceptable.
**Gate:** Yes -> STOP. No -> note remaining artifact (turn shimmer, contact-edge breathing,
close-ground blocks, seam pop, 60 fps pop, flat/steep-angle shimmer) and start matching gate.

---

## Gate 1 — Near mode-1 fitted scale stability

**Trigger:** turning/band changes still shimmer or near re-rasterisation; trace near
`cp[0]`/`cp[5]` changes.
**Work:** hold near fitted x/y extent with same ladder/headroom/consecutive-low policy as
crop side; preserve coverage, whole-texel translation snap, depth-span diameter hold; tests.
**Status (2026-12-25):** implemented and console-verified (`shadow_crop_patch_projection_xy`,
`shadow_crop_apply_x/y`, near hook path); gated by **Consistent shadow detail** + Dev
**Shadow stability improvements**; near headroom 1.0 tight ladder. Held fit at Outset
1024 x 608.9 for 977.1 x 597.2 need (vs game live ~988 x 582). Host tests pass; NRO
built/deployed. Scripted Outset rotation (~356°): 409 `B` rows, near and middle
`cp0`/`cp5`/`cp10` one unique value each, 0 failed shaders, stock clocks. `shadowstability 0`
A/B: near `cp0`/`cp5` 54/53 unique values, `[shadow-filter] ... far crossfade off, coarse box
off`. Far `cp10` then changed 82 unique (later mostly fixed by far depth hold); revisit only
if far shimmer reported. Player visual check pending.
**Gate:** near scale held across normal walk/turn; no `[shadow-crop]` near churn; no clipping;
player accepts. Yes -> STOP. If no, continue Gate 2 if edge/contact breathing, or re-evaluate
resolution for staircasing.

---

## Gate 2 — World-space caster-bias reference

**Trigger:** edges/contact shadows breathe/shift while orbiting/band changes, or trace bias
values vary with orientation.
**Goal:** scale caster bias against fixed world-space reference, not near live span/texel.
**Status (2026-12-25): implemented and deployed, visual confirmation pending.** Gate 2 fixes
only **constant polygon-offset term** with world-space span reference
(`kShadowBiasReferenceSpan=790`) under `shadow_stability()` (off = near-relative A/B). **Slope
term** stays geometry-derived (`nearPixels/1024`, near/middle texel ratio × `basePixels/1024`):
fixed slope dropped middle/far slope 0.149 -> 0.089 at band far 3425 and caused terrain-angle
acne. Constant-term D16 deficit covered receiver side: `wwhdShadowReceiverBias` adds 2-LSB
D16 floor (`2/65535`) in normal/degenerate paths (`kTransVersion` 35). Console check: mask
32285 bytes compile once 1796 ms 0 failed; bias logs fixed constant units + geometry slope
(`near 1.683/2.000`, `middle/far 0.546/0.162` boot band); 0 failed shaders, stock clocks;
tests pass; NRO build/deploy. Far depth hold retained (all contexts cp10 one unique over
turn trace). Player visual check pending.
**Gate:** `[shadow-bias]` scales constant across orbit/walk fixed band; no acne/peter-panning;
player confirms edge/contact stability. Yes -> STOP. No -> continue Gate 3 (seam pop) or
Gate 4 (far handoff).
**Result if stopped:** shadow edge offset/contact stability fixed zero GPU cost.

---

## Gate 3 — 60 fps split/cull alignment

**Trigger:** at 60/40 fps casters pop/vanish at moving near/middle or middle/far edge.
**Goal:** worker cull job sees same interpolated splits draw pass uses.
**Work:** pass interpolated splits to cull path or cull union of before/after bands; A/B
`WWHD_INTERP_SHADOW_SPLIT=0` console.
**Gate:** no band-edge caster pop in blended passes; `WWHD_INTERP_SHADOW_SPLIT=0` shows no
residual gap. Yes -> STOP; no -> Gate 4 only if far handoff remains.
**Result if stopped:** 60 fps split edge pop resolved CPU-only cost.

---

## Gate 4 — Far actor handoff

**Trigger:** distant foliage/tree/wood shadows still appear/vanish/change abruptly at
middle/far split.
**Observation (2026-12-25):** after excluding far cascade from consistent crop/depth/bias
changes and deploying, player reports transition still too fast: bushes very lit in far and
suddenly darker in middle; spread over bigger distance like gradient. Trigger met; findings/
crossfade plan in [shadow-middle-far-handoff.md](shadow-middle-far-handoff.md).

**Status (2026-12-25):** far mask crossfade implemented (`kShadowFarCrossfadeBand=0.25f`,
gated by Shadow stability improvements), built/deployed; host tests/offline compile/NRO pass;
player check pending. **Follow-up:** player reported cliff-wall shadow moving top-to-bottom
when closer and bottom-to-top when farther, present stability ON only, gone with stability
OFF either Consistent detail setting. Root cause: view-depth blend moves boundary across
surfaces as camera distance changes; maps don't hold same casters (far models-only, cull bands
different) or crop/bias; centered band faded valid middle shadows toward lit and slid along
wall; far-side-only made far read missing middle map, dropping far actor shadows and still
sliding. **Disposition: middle/far mask crossfade disabled in shipped shader
(`far_crossfade_fraction=0`), `kTransVersion` 33;**
[shadow-middle-far-handoff.md](shadow-middle-far-handoff.md) §6 records failure and far
alignment solution (hold/bias/caster content) before safe blend can return. Earlier far
full-slice patch stays (draw/lookup consistent). Host tests pass; rebuild/deploy pending
confirmation cliff shadows fixed and far shadows return.

**Replacement (2026-12-25/28): implemented under Consistent shadow detail (not stability):**
set `sLayerShadowDrawExtraCascades` (`GD(0x101F89DC)`) for shadow pass so cascade 2 draws
same world/extra/etc lists as middle; `update_shadow_bias_scales` scales slice 2 using middle
slice's normalized scale (not near.span/far.span which fell below D16 floor and darkened far
uniformly); receiver-plane bias runs layer 2; far geometry under stability gets full-slice
centre + held depth span (`farCoverage`); far side remains game's `mDiameter` (side hold
still proposed in handoff). Built/deployed (`crc32 ok`); player visual check and draw/perf
cost measurement pending. Far crossfade remains off.
**Work:** measure per-caster-class fade overlap; fade world casters out before far split or
draw world casters in cascade 2 during fade (measure extra draws).
**Gate:** no abrupt far handoff during walk/turn; player accepts; no 30 fps regression stock
clocks. Yes -> STOP; no -> Gate 5 only if close-ground near blocks remain.
**Result if stopped:** far shadows transition gradually; added cost documented within budget.

---

## Gate 5 — Close-ground near-shadow resolution

**Trigger:** close-ground near-shadow staircasing still visibly unacceptable with static
near-only 2x (near 2048/middle-far 1024 at Original).
**Goal:** reduce near magnification blocks without High-map cost everywhere.
**Ordered options, stop first acceptable:**
1. Confirm/measure static near-only 2x at failure view (implemented 2026-12-23; console logs/
   traces verified: map near 2048 middle/far 1024 image 2048; 0 failed; Outset failure view
   `hd_height=60`, near/middle split ~420; near clear whole image ~0.8-1.1 ms, shadow pass
   ~0.3-1.2 ms sampled; ~29.6-29.7 fps in in-game sample, not controlled perf verdict;
   High/Fast variants checked).
2. Try 4x near layer (~32 MiB) or separate near detail map.
3. Only if needed: sub-texel edge reconstruction in mask for magnified near pixels (N3).
4. Only if needed: screen-space contact/near ray-marched shadow (N4).
**Gate:** player accepts close-ground view; if new shader/resolution step added, stock-clock
`perf_test.py` no unacceptable loss. Yes -> STOP; no -> Gate 6 only if grazing/far residual.

---

## Gate 6 — Shadow clear cost (optional perf follow-up)

**Trigger:** profiling shows full 2048x2048x3 clear (~0.8-0.9 ms) meaningfully affects target
scene, or near-only 2x kept and cost needs trimming.
**Goal:** clear only active per-layer rect instead of whole allocation.
**Work:** per-layer rect clear in `surfaces.cpp`/clear path; fallback full clear where rect
unavailable.
**Gate:** clear time drops toward old 1024 class (~0.2-0.3 ms); no visual change; tests pass.
Yes -> STOP. If no, accept cost and stop unless frame time still over budget.

---

## Gate 7 — Extreme grazing/far footprints (fallback only)

**Trigger:** far/grazing views still show waves after above and player considers unacceptable.
**Goal:** add shadow-map LOD or prefiltered visibility fallback beyond fixed tap cap.
**Work:** mip/prefiltered copy or equivalent designed for compare sampler limits (one mip, no
isotropy); progressive blur with distance, near stays mip 0.
**Gate:** far/grazing aliasing acceptable; no LOD seam popping; performance measured. Yes ->
STOP. If no, document as accepted known limitation with measurements.
**Result if stopped:** fixed within budget or explicitly documented out of scope.

---

## Final deliverable for each stopped gate

- specific change kept;
- host test results and NRO/console verification;
- trace/profile numbers proving targeted artifact gone;
- player's "good enough" confirmation;
- known residual issues explicitly listed but not pursued.

**Global stop condition:** once player says current shadow stability good enough at any gate,
no remaining gates implemented.
