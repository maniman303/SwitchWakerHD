# Middle/far shadow handoff: abrupt change between middle and far cascades

Status: **middle/far mask crossfade disabled (2026-12-25; `kTransVersion` 33; updated
2026-12-28)**. Records symptom, source/trace findings, failed crossfade experiment
(`kShadowFarCrossfadeBand=0.25f` originally gated by **Shadow stability improvements**), and
why it was bad in execution: blending middle/far by view depth slid shadows on cliff walls as
camera distance changed and removed far actor shadows near split. Current cliff stability fix
is absence of depth-based blend; middle/far back to game hard split until far cascade aligned
with middle in content, crop, bias (§6). Earlier far full-slice centre/depth patch under
stability remains; far world caster lists + middle bias scaling landed later under consistent
detail, far depth hold under stability; far side hold/coverage and crossfade re-test remain.

Reported symptom (player, handheld, 2026-12-25):
> "The change is still too fast between middle and far. The bushes change very drastic with
> very lit in far and suddenly much darker in middle. I don't mind a change, but this change
> must be spread over a bigger distance, like a gradient."

Related: [shadow-system.md](shadow-system.md),
[shadow-stabilization-plan.md](shadow-stabilization-plan.md) (Gate 4),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md),
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md).

## 1. Baseline: what is already fixed

2026-12-25 change excluded far/actor cascade (surface view index 2, mask layer 2) from
**Consistent shadow detail** stability crop/depth updates and limited mask receiver-plane bias
to layers 0/1 (`interp_fx.cpp` `hook_027C8270`, `area_sample.h`). Removed large artificial
on/off difference:
- far crop side/depth span/normalized caster bias/mask lookup game's values in both option
  states (aside always-on host texel snap, far texel-quantized projection, footprint filter,
  coarse box stability floor);
- middle still gets option crop/hold/depth-span/bias work matched to near world caster bias.

Built/deployed/player-checked; remaining complaint game's own middle/far handoff changes too
abruptly especially lit-vs-dark bushes.

## 2. Findings

### 2.1 Cascade selection hard per-pixel switch at far split

Mask counts threshold values `uf_remappedPS[1..3].x` (cascade distances arbitrary slot order)
exceeded by receiver view depth -> one cascade matrix/layer: count0 near matrix `uf[6..9]` layer0;
count1 middle `uf[10..13]` layer1; count>=2 far/actor `uf[14..17]` layer2. No game blend. Port
mask rewrite adds smoothstep only around first split near/middle `kShadowCrossfadeBand=0.10`
layers0/1; layer2/second split untouched by design. At far split (`far` split e.g. ~1395 normal
Outset layout; splits `30/420/1395/14000`) one pixel switches wholesale middle -> far lookup.

### 2.2 Far cascade intrinsically coarser and differently biased

At 1024 (`Original`), from cascade geometry and `shadowtrace` `B`/`C` rows
(`build/shadow-hold-trace-after.log`, normal band):

| Quantity | Middle (cascade1) | Far/actor (cascade2) |
|---|---:|---:|
| Band | [middle,far] ~[401,1330] | [far,14000] ~[1330,14000] |
| Game crop side | ~3129 world (diameter) | ~32,938 world (diameter far slice) |
| Game world texel/host texel | ~3.1 world | ~32.2 world (**~10x coarser**) |
| Effective crop/depth option state | stability side/hold ~4467 side, ~4871 depth span | game values after exclusion (side ~32.9k, depth ~17.6k) |
| Caster bias | scaled to match near world reach option on | game units3 slope80 normalized; huge depth span/texel => several-times larger world offset than middle |

Far square sized by far plane 14000 not band -> spends most 1024 texels very distant depth.
Same normalized 3/80 over ~17.6k depth span/~32-unit texels produces much larger world caster
offset than middle (and far more than near-matched middle bias). On bush in far self/contact
shadow heavily peter-panned/missing so far reads **very lit**; just inside far split middle has
fine ~3-4 world texels and small contact bias resolving bush self-shadow reads **much darker**.

### 2.3 Far cascade draws models only; bushes/foliage can be missing

`hd_layer_shadow.cpp drawShadowCascade` draws world/extra/opaque/translucent/effect/last for
cascades0/1, cascade2 models only (port did not enable `sLayerShadowDrawExtraCascades` then).
Any bush/foliage/world caster not in model list absent far map -> far lookup lit while same bush
drawn/self-shadowed middle. Even model actor bush subject to §2.2 ~10x coarser/larger bias
suppressing self-shadow toward lit. Root of "very lit far vs suddenly much darker middle":
content gap + resolution/bias gap switched at one depth by hard layer threshold.

### 2.4 Existing fades not big-enough cross-cascade gradient

Two game fades exist, neither middle/far lookup blend:
- **Mask shader far-fade term** (`R1i.y` lines356-361/404): `clamp((-viewDepth - uf[18].x)*
  uf[18].z)` added to selected layer weighted compare. Depth-based fade to lit applied after one
  layer selected; does not sample other map. Parameters `ShadowPrePass mFarFadeStart/mFarFadeEnd`
  constructor defaults 100/1000; actual stage values not measured on console then. Cannot recover
  other cascade content/bias.
- **Environment/material fades** (`drawShadowPass` lines666-690 writes `mFadeParameters[0..3]`):
  normal trace `efade=[420/0.005,1005.1/0.0026]` i.e. far fade starts1005.1 width~390 ending far
  split1395.1 (width `middle-near`, max~970 max layout); view-depth material fades not middle/
  far map blend; observed transition still abrupt reads as pop.

Historically widening port near/far fade bands tried removed Continuous/Low modes; scaling near
fade ~1050 units made shadows globally blurred ([shadow-low-single-pass-gpu-research.md]),
not clean solution.

## 3. Options considered

### A. Extend mask crossfade to middle/far seam (recommended then; later disabled)

Reuse proven near/middle crossfade machinery: `wwhdShadowProject`, `wwhdShadowWideD`,
unconditional dual projection/derivative setup, same dither offsets (`q1/q2 - baseUv`), alternate
range guard (`wwhdAltIn`), write both `R3i.x`/`R0i.x` preserving game `0.8*R3i.x+0.2*R0i.x+
farFade` tail. Add second smoothstep band around far split (median of thresholds:
`max(min(t1,t2),min(max(t1,t2),t3))`):
- `Tfar=median(t1,t2,t3)`, `Hfar=max(2.0, kShadowFarCrossfadeBand*Tfar)`,
  `wFar=smoothstep((depth-(Tfar-Hfar))/(2*Hfar))`;
- primary layer1 blend toward layer2 with `wFar`; primary layer2 blend toward layer1 with
  `1-wFar`; layer0 untouched by band guard weights `[0,1]`.
Band width: near/middle ±10% first split (~84 units at 420). Far seam bigger content difference;
recommend start `kShadowFarCrossfadeBand=0.25f` half-band ±25% Tfar: at Tfar~1395 ±349 ~700 world
total (1046..1744 ~2.5x old390 material far fade, 8x near/middle absolute). Internal constant no
UI tune 0.15-0.30 console visual. Gating: put behind Dev **Shadow stability improvements** alone
not consistent detail: keeps middle/far independent of uniform; A/B rule requires Dev option;
mask key already includes stability/uniform; bump `kTransVersion` 30->31 and invalidate
variants on toggle (backend already does).

Required details/pitfalls:
1. Third projection/derivatives: add cascade2 `uf[14..17]`; all three projections/derivatives
   unconditional before per-pixel branch (derivatives divergent undefined GLSL); extra matrix
   dots + derivative pair every mask pixel; measure frame/profile.
2. Alternate range coverage main correctness risk. `wwhdAltIn` rejects outside `[0,1]` (added
   after missing shadow line on slopes). Far map slice `[far,14000]` crop crop/bias game's after
   exclusion: receiver just closer than far split (middle side) projects far depth `<0` -> far
   alt rejected; without fallback middle-side blend weight silently 0 hard step returns. Middle
   map held depth span enlarged ~2.5-3x slice depth can cover receivers beyond far split but crop
   side/extent/cull slice may not cover whole band or contain casters beyond slice; if middle alt
   rejected far side cannot retain middle darker world/self-shadow -> bushes stay lit gradient
   lost. Two workable approaches: one-sided fallback fade (simplest low GPU): primary layer1 if
   far alt out range (expected just before split, far lit/missing) blend toward far layer
   effectively lit result over band instead of raw middle; keep regular alt blend where valid
   actors present far map; match weight both sides meet split; verify slopes/actors trace/player.
   Or extend far projection depth range only (keep far crop side/casters/bias ref): include band
   before far in far map projected z range so far alt valid depth middle-side pixels, compensate
   far normalized bias scale if span changes; allows symmetric lookup blend world+actor small
   extra math.
3. Blend weighting/missing world casters: far sample for bush/world receiver lit/less shadowed
   because caster not in far map; blend intentionally makes middle-side shadow lighten toward far
   lit look; far side cannot recreate shadow far map never drew. Do not "fix" forcing far micro-
   detail; gradient desired outcome.
4. Existing far fade `R1i.y` and env far fade untouched; crossfade before `0.8/0.2+farFade`
   tail. Check weights don't double-fade overly washed (band starts1046 overlaps material far
   fade[1005..1395]).
5. Range guard test shape; fail-closed rewrite; `area_sample_test` third projection/derivatives,
   median extraction, far band smoothstep, alternate layer1<->2, fail-closed cases.
Cost: only far band pixels extra alternate 2 compares like near/middle; unconditional third
projection/derivative all mask pixels; 960x540 already accepted near/middle pattern; verify stock
clocks/perf; if third derivative costs too much consider branchless select/helper but derivatives
uniform.

### B. Widen existing fade-toward-lit band only (fallback if A too invasive)

Implement just middle-side fade-to-lit fallback from A (smoothstep `Tfar-B` to `Tfar` using
receiver depth already in mask, no alternate samples/extra projection/derivatives), gated
stability. Pros minimal shader cost no map coverage/range issues guaranteed spread for lit-vs-dark
bush case. Cons intensity fade not real content crossfade cannot blend actor shadow detail/bias;
changes shadows before split. Treat phase1/fallback if A perf/range unacceptable.

### C. Draw world casters in cascade 2 during fade (costlier alternative)

Enable world/extra/opaque/... lists cascade2 (or hook same option) so bushes/foliage real shadows
in far too; combined far resolution/bias differ and extra draw cost large (cascade2 models only;
world lists increase shadow draws already over half frame draws forest views). Gate4 "draw world
casters during fade" direction; pursue only if A/B cannot hide content gap or actor/far shadows
visibly wrong; not recommended first fix.

### D. Do not globally widen environment fade bands

`mFadeParameters` scaling tried removed Continuous/Low made whole transition look blurred (near
fade ~1050 Eden; [shadow-low-single-pass-gpu-research.md]); affects more than middle/far seam
(materials/near shadows) not clean fix. If existing far fade vehicle change only mask far-seam
weight/band not global material fade.

## 4. Recommendation (then)

Implement Option A middle/far mask crossfade mirroring near/middle:
1. `kShadowFarCrossfadeBand=0.25f` internal constant, `far_crossfade_fraction` arg default0 keep
   existing tests; pass from `shaders_dk.cpp` when `shadow_stability()` on; log far crossfade25%;
   bump `kTransVersion` 30->31.
2. Third cascade projection `uf[14..17]` UV/depth derivatives unconditional alongside near/middle.
3. Extract `Tfar=median(uf[1..3].x)`, smoothstep weight around Tfar, blend layer1<->2 with same
   dither offset transfer/range guard; middle-side fallback toward lit/far look when far alt out
   of range (expected before far split game-exact far slice bounds) so gradient continuous at
   split for bushes/world casters; verify trace alt layer valid where both maps contain caster.
4. Gated `shadow_stability()` alone so toggling consistent detail leaves middle/far identical;
   `shadowstability 0` old hard far seam A/B.
5. Tests/verification: `area_sample_test` median extraction, far band smoothstep, layer1<->2 alt
   sampling, range fallback, fail-closed; `shadow_crop_test`; native NRO; console logs
   `[shadow-filter] ... far crossfade 25%`, 0 failed, stock clocks; player visual check walk past
   middle/far boundary Outset bushes + `shadowstability 0/1` A/B; perf/frame-time check extra
   samples/derivatives.
Expected: mid-distance bushes remain shadowed middle and progressively lighten toward far lit over
~700 world instead of dark->lit one step; existing near/middle crossfade/far cascade values stay.

## 5. Implementation and deployment (2026-12-25)

Implemented/deployed first version:
- `area_sample.h`: `kShadowFarCrossfadeBand=0.25f`; `rewrite_shadow_area` takes
  `far_crossfade_fraction` default0; generates third projection (`uf[14..17]`) + derivatives,
  median far split `wwhdTF`, smoothstep weight `wwhdWF`, follow-up far-side-only layer1/2 via
  `WideD` shared dither offsets: middle-side pixels (layer1 depth<Tfar) untouched middle map; far-
  side pixels (layer2) blend middle->far over `2*band*Tfar` just past Tfar. Replaces earlier
  centered band/middle-side fade-to-lit fallback faded valid middle world shadows toward lit over
  ~1700-unit band; on cliff wall band swept along wall as camera distance changed making shadow
  move top-to-bottom/bottom-to-top. Near/middle crossfade generation unchanged when only near band
  enabled.
- `shaders_dk.cpp`: passes `kShadowFarCrossfadeBand` when `shadow_stability()` on (independent
  uniform), logs far crossfade25%, bumps `kTransVersion` 32.
- Tests: near-only, far-only, both bands, invalid-fraction cases; `area_sample: ok`,
  `shadow_crop: ok`. Real mask rewritten both bands 1024/2048; offline DKSH compile 1/1
  `failed:0` both sizes. NRO built/deployed (`crc32 ok`, game restarted, debug server answered);
  player verification pending.

## 6. Middle/far under Consistent shadow detail: analysis and proposed fix (2026-12-25, after stability fix)

**New approach implemented (2026-12-25, gated Consistent shadow detail):** instead of fading
differently-populated maps, make far map contain missing shadows and match caster bias to near/
middle world reference:
- `hook_02736C10` sets `sLayerShadowDrawExtraCascades` (`GD(0x101F89DC)`) 1 for shadow pass while
  `render::shadow_uniform()` on, so cascade2 draws world/extra/opaque/translucent/effect/last
  lists like 0/1 (bushes/foliage/terrain shadows exist far map).
- `update_shadow_bias_scales` scales slice2 under uniform: initial near.span/far.span +
  near.texel/far.texel*basePixels/1024; follow-up (2026-12-25 #2) far caster bias uses **middle
  slice normalized scale** not near/far ratio because ratio put far normalized depth offset below
  D16 quantization floor -> unshadowed far surfaces partial self-shadowing light darkening over
  everything far, disappeared moving into middle. Receiver-plane bias now also runs far layer
  (`if (wwhdReceiverBias)` layers0/1/2) to protect footprint slopes with scaled caster bias;
  `kTransVersion` 34.
- Far mask crossfade stays disabled (`far_crossfade_fraction=0`); with both maps carrying same
  casters/aligned bias hard seam much less visible without depth fade. Re-test bushes/far false
  shadows/draw count/perf (far now draws world lists consistent detail on).

**Disposition (2026-12-25):** far mask crossfade **disabled** shipped shader (`shaders_dk.cpp`
passes 0, `kTransVersion` 33) after player reported cliff-wall shadow still slid camera distance
and many far shadows gone. Failed idea as implemented not just formula bug:
- **Bad idea:** any view-depth smoothstep between middle/far maps moves blend boundary across
  slanted/vertical surface when camera distance changes. Maps don't contain same casters (far
  models-only; cascade1/2 cull actors own bands) and don't share crop/bias, so blend weights
  change shadow presence/position along wall instead of softening seam. Stability off removes
  crossfade (and far crop patch) made symptom vanish identifying crossfade trigger.
- **Bad execution 1 (centered, commit2ce4df0):** middle-side fallback faded valid middle world
  shadows toward lit over `Tfar±25%` (~1712 world) guaranteeing moving shadow boundary on any wall
  crossing band.
- **Bad execution 2 (far-side-only follow-up):** moving blend far side made receivers just beyond
  Tfar read middle map, but cascade1 does not draw far actors (outside cull band), far actor
  shadows disappeared near split; far-side fade still slid for surfaces in band.

Far full-slice coverage patch (`farCoverage`) not cause of sliding shadow: draw/lookup consistent
stays enabled; made earlier cliff edge pop "better, not fully fixed". Middle/far handoff back to
game hard split vanilla until far cascade aligned middle caster content/crop/bias per solution
below; only then safe mask blend re-introduce (or hard split made invisible matching map content/
bias).

Following analysis records cascade connection, near/middle consistency model, fix middle/far.
Numbers Outset cliff trace step3030 stability on.

### 6.1 Current cascade geometry/numbers (Outset cliff trace step3030)

Splits `[30,1000,3425,14000]`; near map2048 px, middle/far1024 effective. Both middle/far mode2/
same hook but different policy:

| Quantity | Middle (cascade1 `3B5A71CC`) | Far/actor (cascade2 `3B5A7780`) |
|---|---:|---:|
| Band | [1000,3425] | [3425,14000] |
| Effective map | 1024 of 2048 alloc | 1024 of 2048 alloc |
| Game crop side (`mDiameter`) | 7811.177 | 31924.148 |
| Side written (`used`) | **9741.984** held; need8279.854=1.06*7811.177, 1.25 headroom ladder | **31924.148** game diameter no hold/margin ladder |
| Full-slice extents | 7399.047 x 2629.250 | 30239.703 x 11376.156 |
| Crop centre | full-slice centre world-fixed host grid | full-slice centre world-fixed host grid |
| Depth span written | **8933.439** held; full slice depth7618.281 diameter need8279.854 | **31135.859** exact full-slice depth no hold/headroom |
| Clipped-vs-full centre offset | 5.953,8.031 | 2.656,22.875 |
| World units/texel | 9741.984/1024=**9.51** | 31924.148/1024=**31.18** (3.3x coarser) |
| Draw lists | models+world+extra+opaque+translucent+effect+last | **models only** |

Recent far full-slice patch (`farCoverage`, `hook_027C8270`) active both option states whenever
`shadow_stability()` on: centres far unclipped slice, holds light-space depth span on rotation-
invariant diameter need (1.5 headroom/90-step window, 2026-12-25), scales normalized constant
bias by `game_depth/held_depth` preserve game world constant bias after span change. Far side
stays game `mDiameter`; far cascade side/bias-to-near normalization excluded; slice2 uses middle
normalized scale under consistent detail. Gate2 fixes constant world-space caster bias term
under stability with 2-LSB D16 receiver floor; slope term geometry-derived so terrain slopes not
self-shadow. Far `cp10` stays held single-valued across turn trace (2026-12-25).

### 6.2 What Consistent shadow detail fixed near/middle

Three matching consistency layers:
1. **Map geometry unclipped camera slice and held.** Near mode1 x/y fitted extents held per axis
   full-slice projected bounds (near headroom1.0, 4:1 shrink deadband over45 steps), translation
   snapped whole2048 near host texels (`shadow_crop_snap_ortho_translation`, 1+2/N margin), depth
   span held need=`max(slice.depth,slice.diameter)` same centre. Middle mode2 crop side held
   full-slice 3D diameter (`stable=1.06*diameter`) 8-step ladder1.25 headroom45-step shrink; depth
   span held same ladder (need=diameter,1.5 headroom,90 steps) centred full-slice z bounds; crop
   centre full-slice centre snapped world-fixed host grid anchored near-plane centre; both
   `mCroppedProjection` x/y/z rows and `mCropOrigin/Span` patched before `mSecondProjection`.
   Near-only2x renders near2048 middle/far1024 so near fine close-ground texels unchanged far
   option state.
2. **Caster bias same world-space reference.** `update_shadow_bias_scales` derives near/middle
   spans/texel from written `mCroppedProjection` (`cp0,cp5,cp10`), scales slice1 polygon offset
   (`set_shadow_bias_scale(1,units,slope)`) so constant term near world reach (`near.span/
   middle.span` at trace2435.5/8933.439=0.273) slope near/middle projected texel ratio incl map
   widths. Game `3/80` not left3-4x stronger middle larger depth span. Receiver-plane bias
   layers0/1 (`shadow_uniform()`), magnified near/middle tap doesn't self-shadow lit slope.
3. **Cascade selection blended in mask.** Near/middle crossfade `kShadowCrossfadeBand=0.10`,
   near split1000 band900..1100 computes both projections/derivatives unconditional, same
   normalized-UV dither offsets transferred, `wwhdShadowWideD` alternate layer, alt UV/depth
   outside `[0,1]` range-guarded `wwhdAltIn` keeps primary no lit line along split. Coarse
   footprint filtering (`wwhdShadowKernelCoarse` min3x3 box) and per-map configs make 1024 middle/
   2048 near filter comparably without changing cascade selection.

Result near/middle agree window placement, world-space shadow offset/contact, mask selection
blend, filter footprint; when boundary crosses wall both lookups compatible crossfade invisible.

### 6.3 Why middle/far still behaved like vanilla with Consistent detail ON

Four mismatches remained at far seam:
1. **Far excluded consistent geometry/bias alignment.** Option ON middle held full-slice ~9742
   side/~8933 depth near-matched bias while far game side31924/exact full-slice depth31136/game
   normalized bias: constant bias world reach ~order magnitude larger than middle (~31136 vs
   ~2438; ~3.3x larger slope reach coarser texels). Far shadows peter-panned/self-shadow
   suppressed vs middle; more detail darkens/sharpens middle contact, more untouched far reads lit/
   vanilla.
2. **Far draws model list only.** World geometry/terrain/cliff casters/extra/opaque/translucent/
   effect/last absent cascade2; any foliage/world shadow middle has no far-map equivalent -> far
   lit regardless bias/crop. Structural content gap behind "very lit far, much darker middle".
3. **Far crop/depth not held.** Far side follows `mDiameter` (scales FOV animations e.g. ~170
   world units/step FOV ramp), depth instantaneous full-slice vs held diameter; FOV/band changes
   re-rasterize/rescale far while middle fixed -> shadows at seam pop/shift relative each other.
4. **Mask gradient cannot create missing far content only fade.** After §5 stability fix middle-
   side pixels stay middle; far-side blend from middle->far over `2*25%*Tfar` (~1712 beyond Tfar)
   only while middle alternate projection in range. At far-side receiver whose middle projection
   leaves crop/depth window `wwhdAltFIn` drops blend back primary far map lit for world casters.
   With consistent detail OFF middle game crop/depth range even smaller. Also stability OFF far
   mask crossfade off entirely vanilla hard switch even consistent detail ON.

### 6.4 Proposed solution for middle/far

Make far cascade first-class participant same consistency scheme, keeping stability far-side-only
mask gradient as selection layer:
1. **Far geometry follows middle hold policy (zero GPU).** Extend middle mode2 held crop path to
   farActor: far side need unclipped slice rotation-invariant diameter (1.06 margin or measure
   smaller sufficient far1024), hold same 8-step ladder small headroom (start1.10; far covers4x
   wider band, don't coarsen with middle1.25 unless needed), hold far depth span same diameter
   need (1.5 headroom/90 steps; **done** by 78092bbf) centred full-slice z bounds. Keep anchored
   world-fixed host-texel centre snap already added `farCoverage`. Removes FOV/band far rescales
   deterministic like middle. Keep far resolution1024 Original for now; raising2048 separate
   memory/perf trade not required seam consistency. **Status:** depth hold done; side hold not.
2. **Far caster bias matches near/middle world reference.** Generalize `update_shadow_bias_scales`
   slice2 instead of resetting (1,1); far units/slope same Metric helpers per-layer widths so
   constant world reach near/middle (`units≈near.span/far.span`, slope≈near.texel/far.texel
   adjusted map width). Remove ad-hoc `unitsScale=game_depth/slice_depth` farCoverage once held
   far depth used (or fold general formula). **Status:** partial — landed middle-normalized scale
   for far (not near/far ratio due D16 floor), plus far receiver-plane bias; exact world reach
   still larger far due span/texel but no uniform acne.
3. **Middle alternate coverage covers far-side gradient (zero GPU).** Under consistent detail+
   stability ensure middle held depth span/side contain receivers over far-side crossfade reach
   (`Tfar..Tfar+2*band*Tfar`) light space; existing middle depth headroom/diameter span extends
   ~650 light-z units past slice; measure `wwhdAltFIn` over band trace (add counter/flag if
   needed) and if short let middle hold need `max(slice_diameter,band_extended_need)` or make
   far-side blend stop at range middle valid (`wwhdWF` remapped covered range) so seam continuous
   instead jump far/lit at validity edge. Keep far-side-only gradient/range guard; do not
   re-enable middle-side fade-to-lit (caused moving cliff-wall shadow). **Not done.**
4. **If content gap still visually unacceptable add world casters cascade2 measured step.** Mask/
   geometry fixes smooth/align maps but world/foliage shadow absent far still fades to lit across
   gradient; if player still sees far too lit foliage enable world/extra/opaque/translucent/effect/
   last lists cascade2 under same option gate, measure added shadow draws/GPU time (`perf_test.py`,
   console draw counts), keep only if 30fps budget holds. Only way real far-map detail for those
   casters; gradient alone intensity fade not detail. **Status:** world caster lists landed under
   consistent detail.
5. **Gating/A/B.** Keep far full-slice centre/depth patch and far-side mask gradient under
   `shadow_stability()` only so cliff stability fix applies consistent ON/OFF. Put new far side/
   depth holds + far bias-reference scaling under `stability=shadow_uniform()&&shadow_stability()`
   same as middle holds, so consistent ON aligns all three; OFF returns middle/far game values
   while stability mask gradient still prevents hard seam. `shadowstability 0` vanilla hard far
   seam A/B. If player wants far alignment even consistent OFF gating stability alone one-line
   change but changes option off state.
   **Status:** far caster lists/bias/depth hold under uniform (depth farCoverage under stability);
   far crossfade still off.
6. **Verification.** Host tests `shadow_crop_test` far mode2 hold/anchor; `area_sample` unchanged
   far-side gradient/range coverage; offline DKSH compile real mask if generated source changes;
   native NRO; console trace B/C rows far `used`/depth held constant across FOV ramps/band changes
   no repeated `[shadow-crop]` resizes; player visual check Outset cliff/bushes consistent ON/OFF
   stability ON/OFF; perf check extra far casters only if step4 taken.
