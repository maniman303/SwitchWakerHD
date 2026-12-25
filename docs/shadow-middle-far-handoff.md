# Middle/far shadow handoff: abrupt change between middle and far cascades

Status: **middle/far mask crossfade disabled (2026-12-25; `kTransVersion` 33, see section 6).**
This page records the original symptom, the source/trace findings, the far mask
crossfade experiment (`kShadowFarCrossfadeBand = 0.25f`, originally gated by **Shadow
stability improvements**) and why it was a bad idea in execution: blending the
middle and far maps by view depth slid shadows on cliff walls as camera distance
changed and removed far actor shadows near the split. The cliff stability fix now is
simply the absence of that depth-based blend; middle/far returns to the game's hard
split until the far cascade is aligned with middle in content, crop and bias (section 6).
The earlier far full-slice centre/depth patch under `shadow_stability()` remains.

Reported symptom (player, handheld console, 2026-12-25):

> "The change is still too fast between middle and far. The bushes change very drastic with
> very lit in far and suddenly much darker in middle. I don't mind a change, but this change
> must be spread over a bigger distance, like a gradient."

This is the remaining middle/far handoff problem, not the near/middle problem that
**Consistent shadow detail** was originally added for. The near/middle crossfade works; the
far seam still switches hard.

Related pages: [shadow-system.md](shadow-system.md),
[shadow-stabilization-plan.md](shadow-stabilization-plan.md) (Gate 4),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md),
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md).

## 1. Baseline: what is already fixed

The 2026-12-25 change excluded the far/actor cascade (surface view index 2, mask layer 2)
from the **Consistent shadow detail** stability crop/depth updates and limited the mask's
receiver-plane bias to layers 0/1 (`runtime/src/interp_fx.cpp` `hook_027C8270`,
`area_sample.h` `wwhdShadowKernel*`). That removed a large *artificial* on/off difference:

- Far cascade crop side, depth span, normalized caster bias and mask lookup are now the
  game's values in both option states (aside from always-on host texel snap, far-cascade
  texel-quantized projection, footprint filter and coarse-box stability floor).
- The middle cascade still gets the option's crop/hold/depth-span/bias work and is matched
  to the near cascade's world-space caster bias.

It was built (`built build\switch-dk\wwhd.nro`), deployed (`crc32 ok`) and checked by the
player. The remaining complaint is that the **game's own middle/far handoff still changes
too abruptly**, especially the lit-vs-dark change on bushes.

## 2. Findings

### 2.1 The cascade selection is still a hard per-pixel switch at the far split

The game's mask shader counts which of the three threshold values (`uf_remappedPS[1..3].x`,
the cascade distances in arbitrary slot order) the receiver view depth exceeds and selects
one cascade matrix/layer:

- count 0: near cascade (matrix `uf[6..9]`), mask layer 0;
- count 1: middle cascade (matrix `uf[10..13]`), mask layer 1;
- count >= 2: far/actor cascade (matrix `uf[14..17]`), mask layer 2.

There is no blend in the game shader. The port's mask rewrite (`runtime/src/gfx/area_sample.h`
`rewrite_shadow_area`) adds a smoothstep blend only around the **first split**
(near/middle), `kShadowCrossfadeBand = 0.10`, and only for layers 0/1. Layer 2 and the second
split are untouched by design of the near/middle implementation ("only layers 0/1
crossfade, layer 2/far fade is unchanged"). So at the far split (`far` distance, e.g. ~1395
world units at the normal Outset layout; splits `30 / 420 / 1395 / 14000`) one pixel switches
wholesale from the middle map lookup to the far map lookup.

### 2.2 The far cascade is intrinsically much coarser and differently biased

At 1024x1024 (`Original`), from the cascade geometry and the `shadowtrace` `B`/`C` rows
(`build/shadow-hold-trace-after.log`, normal-band trace):

| Quantity | Middle (cascade 1) | Far/actor (cascade 2) |
|---|---:|---:|
| Band | `[middle, far]` ≈ `[401, 1330]` | `[far, 14000]` ≈ `[1330, 14000]` |
| Game crop side | ~3129 world units (diameter) | ~32,938 world units (diameter of far slice) |
| Game world texel / host texel | ~3.1 world units | ~32.2 world units (**~10x coarser**) |
| Effective crop/depth in option state | stability side/hold applies (~4467 side, ~4871 depth span) | game values after exclusion (game side ~32.9k, game depth ~17.6k) |
| Caster bias | scaled to match near world reach while option on | game `units=3, slope=80` normalized depth; its huge depth span/texel gives several-times larger world offset than middle |

The far cascade's square is sized by its far plane (14,000 units), not by its band, so it
spends most of its 1024 texels on very distant depth. Same normalized polygon offset (`3/80`)
over its ~17.6k depth span and ~32-unit texels produces a much larger world-space caster
offset than the middle cascade (and far more than the near-matched middle bias). Result: on
a bush in the far cascade its self/contact shadow is heavily peter-panned or missing, so the
far result reads as **very lit**. Just inside the far split, the middle cascade has fine
texels (~3-4 world units) and small contact bias, so it resolves the bush's self-shadow and
reads as **much darker**.

### 2.3 The far cascade draws models only; bushes/foliage can be missing from it

`hd_layer_shadow.cpp` `drawShadowCascade` draws world/extra/opaque/translucent/effect/last
lists for cascades 0 and 1, but for cascade 2 only the **model list** (the port does not
enable `sLayerShadowDrawExtraCascades`). Therefore any bush/foliage/world caster that is not
in the model list has no representation in the far map at all: the far lookup at that
receiver is lit, while the same bush is drawn and self-shadowed in the middle map. Even a
bush that happens to be a model actor is still subject to section 2.2's ~10x coarser map and
larger bias, which suppresses its self-shadow toward lit.

This is the root of "very lit in far and suddenly much darker in middle". It is a content
(which casters exist in the map) difference plus a resolution/bias difference, switched at
one depth by the hard layer threshold.

### 2.4 Existing fades are not a cross-cascade gradient over a big enough band

Two separate game fades exist, neither is a middle/far lookup blend:

- **Mask shader far-fade term** (`R1i.y`, lines 356-361/404 of the decompiled mask):
  `clamp((-viewDepth - uf[18].x) * uf[18].z)` added to the selected layer's weighted compare.
  It is a depth-based fade to lit applied after one layer was selected; it does not sample
  the other cascade. Its source parameters are `ShadowPrePass::mFarFadeStart` /
  `mFarFadeEnd` (constructor defaults 100 / 1000; actual stage values not yet measured on
  console). It cannot recover the other cascade's map content or bias.
- **Environment/material fades** (`hdLayerShadow_c::drawShadowPass` lines 666-690 writes
  `mFadeParameters[0..3]`): at the normal trace layout `efade=[420/0.005, 1005.1/0.0026]`,
  i.e. a far fade starting at 1005.1 with width ≈390 units ending at the far split 1395.1
  (width is `middle - near`, max ~970 at the max layout). These are view-depth material
  fades, not a middle/map-to-far/map blend, and the observed transition is still abrupt
  enough to read as a pop.

Historically, widening the port's near/far fade bands was tried with the removed
Continuous/Low modes; scaling the near fade to ~1050 units made shadows look globally blurred
(`docs/shadow-distance-plan.md` line 144), so simply scaling the environment fade band
globally is not a clean solution.

## 3. Options considered

### A. Extend the existing mask crossfade to the middle/far seam (recommended)

Reuse the proven near/middle crossfade machinery in `runtime/src/gfx/area_sample.h`:
`wwhdShadowProject`, `wwhdShadowWideD`, the unconditional dual projection/derivative setup,
the same dither offsets (`q1/q2 - baseUv`), the alternate range guard (`wwhdAltIn`), and the
write to both `R3i.x`/`R0i.x` so the game's `0.8*R3i.x + 0.2*R0i.x + farFade` tail stays
intact. Add a second smoothstep band around the **far split** (the middle of the three
thresholds; remember the three values are in arbitrary slot order):

- `Tfar = median(t1, t2, t3)` (e.g. `max(min(t1,t2), min(max(t1,t2), t3))`);
- half-band `Hfar = max(2.0, kShadowFarCrossfadeBand * Tfar)`;
- weight `wFar = smoothstep((depth - (Tfar - Hfar)) / (2 * Hfar))`;
- for primary layer 1 (middle), blend toward the layer-2 lookup with `wFar`;
- for primary layer 2 (far), blend toward the layer-1 lookup with `(1 - wFar)`;
- layer 0/near is untouched by this band (it is selected well below `Tfar - Hfar` except in
  degenerate layouts; guard so weights stay in `[0,1]`).

**Band width:** the near/middle band is ±10% of the first split (at 420: ±42, ~84 units
total). For the far seam, where the content difference is much larger (lit vs dark foliage),
use a substantially wider band. Recommendation: start at

```
kShadowFarCrossfadeBand = 0.25f   // half-band: ±25% of Tfar
```

At the normal far split ~1395 this is ±349 units, **~700 world units total** (from ~1046 to
~1744), about 2.5x the current 390-unit material far-fade width and 8x the near/middle band
in absolute units. Keep it an internal constant (no new UI), tune 0.15-0.30 on console after
visual check. If the player wants an even longer gradient, increase the constant; no new
option or setting is needed.

**Gating / option semantics:** put the middle/far crossfade behind the Dev-tab
**Shadow stability improvements** switch (`render::shadow_stability()`) alone, not behind
**Consistent shadow detail**. Reason:

- the option was previously shown to make middle/far differ between on/off; keeping the far
  crossfade independent of `shadow_uniform()` preserves "middle/far same in off and on" as
  requested in the 2026-12-25 fix;
- the project's A/B rule requires every stabilization change to sit behind a Dev-tab option
  (`shadowstability 0` would restore the game's hard far seam for an A/B), and no
  player-facing option is added;
- the mask shader variant key already includes `render::shadow_stability()` and
  `render::shadow_uniform()`; the new generated source changes the key, so bump
  `kTransVersion` (currently 30 -> 31) and invalidate shader variants when `shadowstability`
  is toggled (already done in backend.cpp).

**Required details / pitfalls to validate while implementing:**

1. **Third projection and derivatives:** `wwhdShadowProject` currently builds only cascade
   0 (`uf[6..9]`) and cascade 1 (`uf[10..13]`). Add cascade 2 (`uf[14..17]`). All three
   projections and their `dFdx/dFdy` (xy and z) must be evaluated unconditionally in `main`
   before any per-pixel branch; derivatives in divergent control flow are undefined on GLSL.
   This adds four matrix dots plus one projection's derivative pair to every mask pixel;
   measure with the console's frame-time/profile check (`docs/perf-test.md`) after it works.
2. **Alternate-range coverage is the main correctness risk.** The existing `wwhdAltIn`
   guard rejects alternate samples whose projected UV/depth is outside `[0,1]` (added by
   commit `baf1aa3`/section 8 of `shadow-near-middle-implementation.md` after a missing
   shadow line on slopes). For the far seam:
   - the **far** map's slice is `[far, 14000]` and its crop center/depth are the game's
     after the far exclusion; a receiver just *closer* than the far split (middle side) can
     project to far depth `< 0`, so the far alternate sample is rejected. Without a fallback
     the middle-side blend weight silently becomes 0 and the hard step returns;
   - the **middle** map's held depth span is enlarged (~2.5-3x the slice depth) so it can
     cover receivers somewhat beyond the far split, but its crop side/extent and cull slice
     still may not cover the whole band or may not contain casters beyond its slice;
   - if the middle alternate is rejected on the far side, the far blend cannot retain the
     middle's darker world/self-shadow, so bushes there stay lit and the gradient is lost.
   Two workable approaches (choose after a trace/probe):
   - **One-sided fallback fade (simplest, low GPU cost):** for primary layer 1, if the far
     alternate projection is out of range (the expected case just before the far split, and
     the far map is where the bush is lit/missing), blend toward the far layer's effectively
     lit result (1.0 in the lit-compare convention) over the band, instead of keeping raw
     middle. This gives a guaranteed dark→lit gradient before the split for bushes; keep
     the regular alternate blend where the far projection is valid (actors present in the
     far map). Match the blend weight so both sides meet at the split; verify slopes/actors
     with a trace and the player check.
   - **Extend the far projection depth range only** (keep far crop side/casters/bias
     reference): include the band before `far` in the far map's projected z range so the far
     alternate has valid depth for middle-side pixels, and compensate the far cascade's
     normalized bias scale if the span changes. This allows a true symmetric lookup blend
     for both world and actor casters, at a small extra math cost.
3. **Blend weighting and missing world casters:** remember the far sample for a bush/world
   receiver is lit (or less shadowed) because the caster is not in the far map; the blend
   therefore intentionally makes the middle-side shadow lighten toward the far lit look,
   and the far side cannot recreate a shadow the far map never drew. Do not try to "fix"
   this by forcing far-map micro-detail; the gradient is the desired outcome.
4. **Existing far fade:** the game's `R1i.y` far fade and environment far fade remain
   untouched; the mask crossfade is applied before the `0.8/0.2 + farFade` tail, as with
   near/middle. Check combined weights do not double-fade into an overly washed shadow
   (the band starts at ~1046, overlapping the existing material far fade [1005..1395]).
5. **Range guard test shape:** keep the rewrite fail-closed (leave source untouched if the
   exact mask shape is absent), update `runtime/tools/area_sample_test.cpp` for the third
   projection/derivatives, median threshold extraction, far-band smoothstep, alternate
   layer pick (1↔2), and fail-closed cases.

**Expected cost:** only pixels in the far band run the extra alternate lookup (2 compare
samples per pixel, like the near/middle band), plus the unconditional third projection and
derivative setup for all mask pixels; mask pass is 960x540 and the near/middle crossfade
already accepted this pattern. Verify with stock clocks and the reference perf scene; if
the unconditional third derivative costs too much, consider evaluating the far projection
only when the lane/quad is in the band via a branchless select or shared helper, but keep
derivatives uniform.

### B. Widen the existing fade-toward-lit band only (fallback if A is too invasive)

Implement just the middle-side fade-to-lit fallback from A (smoothstep from
`Tfar - B` to `Tfar`, using receiver depth already provided by the mask, no alternate
samples or extra projection/derivatives), gated by `shadow_stability()`. Pros: minimal
shader cost, no map-coverage/range-guard issues, guaranteed spread for the reported lit-vs-
dark bush case. Cons: it is an intensity fade, not a real middle/far content crossfade; it
cannot make an actor shadow that exists in the far cascade blend its detail/bias, and it
changes battery of shadows before the split. Treat as phase 1 / fallback if A's perf or
range issues are not acceptable.

### C. Draw world casters in cascade 2 during the fade (costlier alternative)

Enable the world/extra/opaque/... lists in `drawShadowCascade` for cascade 2 (or a hook
gated by the same option), so bushes and foliage have real shadows in the far map too;
combined with the far map's game resolution/bias they still differ, and the extra draw
cost is large (cascade 2 currently models-only; adding world lists increases shadow draws,
which are already ~over half the frame's draws in forest views). This is Gate 4 of
`shadow-stabilization-plan.md`'s "draw world casters during fade" direction; only pursue if
A/B cannot hide the content gap or if actor/far shadows remain visibly wrong. Not
recommended as the first fix.

### D. Do not globally widen the environment fade bands

`mFadeParameters` scaling was tried in the removed Continuous/Low work and made the whole
transition look blurred (near fade scaled to ~1050 units in Eden; see
`shadow-distance-plan.md`). It also fades/influences more than the middle/far seam
(materials/near shadows), so it is not a clean middle/far fix. If the existing far fade is
the vehicle, change only the mask's far-seam weight/band, not the global material fade.

## 4. Recommendation

Implement **Option A: a middle/far mask crossfade** in
`runtime/src/gfx/area_sample.h::rewrite_shadow_area`, mirroring the existing near/middle
crossfade:

1. Add `kShadowFarCrossfadeBand = 0.25f` (internal constant; ±25% of the far split, ~700
   world-unit total at the normal layout) and a `far_crossfade_fraction` argument to the
   rewrite (default 0 keeps existing tests/behavior). Pass it from
   `shaders_dk.cpp` when `render::shadow_stability()` is on; log `far crossfade 25%` in the
   `[shadow-filter]` line and bump `kTransVersion` 30 -> 31.
2. Compute the third cascade projection (`uf[14..17]`) and its UV/depth derivatives
   unconditionally alongside the near/middle projections.
3. Extract `Tfar = median(uf[1..3].x)`, compute the smoothstep weight around `Tfar`, and
   blend layer 1 ↔ layer 2 lookups with the same dither-offset transfer and range guard.
   Use the **middle-side fallback toward lit/far look when the far alternate is out of
   range** (the expected case before the far split for game-exact far slice bounds) so the
   gradient is continuous at the split for bushes/world casters; verify with a trace that
   the alternate layer is valid for pixels where both maps contain the caster.
4. Keep the blend gated by `shadow_stability()` alone so toggling **Consistent shadow
   detail** still leaves middle/far identical, and `shadowstability 0` gives the old hard
   far seam for an A/B.
5. Tests/verification: `area_sample_test` (median extraction, far band smoothstep, layer
   1↔2 alternate sampling, range fallback, fail-closed shape), `shadow_crop_test`, native
   pinned-toolchain NRO build, console log check (`[shadow-filter] ... far crossfade 25%`,
   `0 failed` shaders, stock clocks), player visual check by walking past the middle/far
   boundary at Outset bushes and by `shadowstability 0/1` A/B, and a perf/frame-time check
   for the extra mask samples/derivatives.

Expected result: mid-distance bushes remain shadowed in the middle cascade and progressively
lighten toward the far cascade's lit result across ~700 world units instead of switching
from dark to lit in one step; the existing near/middle crossfade and far-cascade values stay
as they are.

## 5. Implementation and deployment (2026-12-25)

Implemented in the working tree and deployed to the console:

- `runtime/src/gfx/area_sample.h`: `kShadowFarCrossfadeBand = 0.25f`; `rewrite_shadow_area`
  takes `far_crossfade_fraction` (default 0); generates the third projection
  (`uf[14..17]`) and its derivatives, median far split `wwhdTF`, smoothstep weight
  `wwhdWF`, and our latest follow-up (2026-12-25) **far-side-only** layer1/2 sampling via
  `wwhdShadowWideD` with the shared dither offsets: middle-side pixels (`layer 1`, depth
  < `Tfar`) are left untouched on the middle map, and far-side pixels (`layer 2`) blend
  from the middle map just past `Tfar` to the far map over `2 * band * Tfar`. This
  replaces the earlier centered band / middle-side fade-to-lit fallback, which faded
  valid middle-cascade world shadows toward lit across a ~1700-unit view-depth band; on
  a cliff wall that band swept along the wall as the camera distance changed, making the
  shadow appear to move top-to-bottom / bottom-to-top. Near/middle crossfade generation is
  unchanged when only the near band is enabled.
- `runtime/src/gfx/deko/shaders_dk.cpp`: passes `kShadowFarCrossfadeBand` when
  `render::shadow_stability()` is on (independent of `shadow_uniform()`), logs `far crossfade
  25%`, bumps `kTransVersion` to 32.
- `runtime/tools/area_sample_test.cpp`: near-only, far-only, both-bands and invalid-fraction
  cases; `area_sample: ok`, `shadow_crop: ok`.
- Generated real mask rewritten with both bands at 1024/2048 px; offline `dksh_cache build`
  compiled 1/1 with `failed: 0 in glsl_to_deko, 0 in uam` for both sizes.
- Native pinned-toolchain NRO built (`built build\switch-dk\wwhd.nro`) and deployed
  (`crc32 ok`, game restarted; console debug server answered). Player verification pending.

## 6. Middle/far under Consistent shadow detail: analysis and proposed fix (2026-12-25, after the stability fix)

**New approach implemented (2026-12-25, gated by Consistent shadow detail):** instead of
fading differently-populated maps, make the far map contain the missing shadows and match
its caster bias to the near/middle world reference:

- `hook_02736C10` sets `sLayerShadowDrawExtraCascades` (`GD(0x101F89DC)`) to 1 for the
  shadow pass while `render::shadow_uniform()` is on, so cascade 2 draws the same
  world/extra/opaque/translucent/effect/last caster lists as cascades 0/1 (bushes/foliage/
  terrain shadows now exist in the far map).
- `update_shadow_bias_scales` also scales slice 2 (`units = near.span/far.span`,
  `slope = near.texel/far.texel * basePixels/1024`) under `shadow_uniform()`, removing
  the far cascade's ~10x constant / 3.3x slope world-bias mismatch vs middle. The
  stability-only far coverage branch no longer overwrites slice 2 when Consistent shadow
  detail is on.
- Follow-up (2026-12-25, 2): the far caster bias is scaled with the **middle slice's**
  normalized scale, not `near.span/far.span`: the near/far ratio put far's normalized depth
  offset below the D16 quantization floor, so unshadowed far surfaces picked up partial
  self-shadowing (a light darkening over everything in far) that disappeared once they moved
  into middle. The receiver-plane depth bias now also runs on the far layer
  (`if (wwhdReceiverBias)` for `p.z` 0/1/2, gated by Consistent shadow detail;
  `kTransVersion` 34) to protect footprint slopes with the scaled caster bias. Host
  `area_sample: ok`.
- Far mask crossfade stays disabled (`far_crossfade_fraction = 0`); with both maps now
  carrying the same casters and aligned bias, the hard seam should be far less visible
  without a depth-dependent fade. Re-test bushes, far false shadows and draw count/perf
  (far now draws world lists while Consistent shadow detail is on).

**Disposition (2026-12-25):** the middle/far mask crossfade is **disabled** in the shipped
shader (`shaders_dk.cpp` passes `far_crossfade_fraction = 0`, `kTransVersion` 33) after
the player reported that the cliff-wall shadow still slid with camera distance and many
far shadows were gone. It was a failed idea as implemented, not just a formula bug:

- **Bad idea:** any view-depth smoothstep between the middle and far shadow maps moves its
  blend boundary across a slanted/vertical surface when camera distance changes. The two
  maps do not contain the same casters (far is models-only; cascade 1/2 cull actors to
  their own bands) and do not share crop/bias, so the blend weights change shadow presence
  and position along the wall instead of just softening a seam. Turning stability off
  removes the crossfade (and the far crop patch) and made the symptom vanish, which
  identified the crossfade as the trigger.
- **Bad execution 1 (centered version, commit 2ce4df0):** the middle-side fallback faded
  valid middle-cascade world shadows toward lit over `Tfar ± 25%` (~1712 world units),
  guaranteeing a moving shadow boundary on any wall crossing the band.
- **Bad execution 2 (far-side-only follow-up):** moving the blend to the far side made
  receivers just beyond `Tfar` read the middle map, but cascade 1 does not draw far actors
  (they are outside its cull band), so far actor shadows disappeared near the split; the
  far-side fade still slid for surfaces in that band.
The far full-slice coverage patch (`farCoverage`) was not the cause of the sliding
shadow: it is draw/lookup consistent and stays enabled; it made the earlier cliff edge pop
"better, not fully fixed". The middle/far handoff is now back to the game's hard split
(vanilla) until the far cascade is aligned with middle in caster content, crop and bias
per the solution below; only then can a safe mask blend be re-introduced (or the hard
split made invisible by matching map content/bias).

The following analysis records the cascade connection, the near/middle consistency
model, and the fix for middle/far. (The numbers were captured in the Outset cliff trace,
step 3030, with stability on.)

### 6.1 Current cascade geometry and numbers (Outset cliff trace, step 3030)

Splits: `[30, 1000, 3425, 14000]`; near map 2048 px, middle/far 1024 effective px.
Both middle and far use mode 2 (`mCropEnabled`) and the same `hook_027C8270` patch, but
they do not follow the same policy:

| Quantity | Middle (cascade 1, `3B5A71CC`) | Far/actor (cascade 2, `3B5A7780`) |
|---|---:|---:|
| Band | `[1000, 3425]` | `[3425, 14000]` |
| Effective map | 1024 (of 2048 allocation) | 1024 (of 2048 allocation) |
| Game crop side (`mDiameter`) | 7811.177 | 31924.148 |
| Side written (`used`) | **9741.984** (held; `need = 8279.854 = 1.06 * 7811.177`, 1.25 headroom ladder) | **31924.148** (game diameter, no hold/margin ladder) |
| Full-slice extents | 7399.047 x 2629.250 | 30239.703 x 11376.156 |
| Crop centre | full-slice centre, world-fixed host grid | full-slice centre, world-fixed host grid |
| Depth span written | **8933.439** (held; full slice depth 7618.281, diameter need 8279.854) | **31135.859** (exact full-slice depth, no hold/headroom) |
| Clipped-vs-full centre offset | 5.953, 8.031 | 2.656, 22.875 |
| World units per texel | 9741.984 / 1024 = **9.51** | 31924.148 / 1024 = **31.18** (3.3x coarser) |
| Draw lists in cascade (`drawShadowCascade`) | models + world + extra + opaque + translucent + effect + last | **models only** |

The recent far full-slice patch (`farCoverage`, `hook_027C8270`) is active for both
option states whenever `shadow_stability()` is on: it centres far on the unclipped
slice, holds its light-space depth span on the rotation-invariant diameter need (1.5
headroom / 90-step window, 2026-12-25), and scales the normalized caster bias constant
by `game_depth / held_depth` so the game's world-space constant bias is preserved
after the depth-span change. The far side itself stays the game's `mDiameter`; the far
cascade's side and bias-to-near normalization remain excluded; slice 2 uses the middle
slice's normalized scale under **Consistent shadow detail**. Gate 2 fixes only the constant
world-space caster-bias term under `shadow_stability()` with a 2-LSB D16 receiver-plane floor;
the slope term stays geometry-derived so terrain slopes do not self-shadow. Far `cp10` stays
held single-valued across a camera-turn trace.

### 6.2 What Consistent shadow detail fixed for near/middle

Consistent shadow detail (and the stability gate) fixes the near/middle seam with three
matching layers of consistency, not just a shader crossfade:

1. **Map geometry is taken from the unclipped camera slice and held.**
   - Near (mode 1): x/y fitted extents are held per axis from the full-slice projected
     bounds (`shadow_crop_apply_x/y`, near headroom 1.0, 4:1 shrink deadband over 45
     steps), x/y translation is snapped to whole 2048 host texels
     (`shadow_crop_snap_ortho_translation`, 1+2/N margin), and the light-space depth span
     is held (need = `max(slice.depth, slice.diameter)`), with the same centre.
   - Middle (mode 2): crop side is held from the full-slice 3D diameter (`stable` = 1.06
     * diameter) on the 8-step ladder with 1.25 headroom and 45-step shrink window;
     depth span is held on the same ladder (need = diameter, 1.5 headroom, 90-step
     window); crop centre is the full-slice centre snapped to a world-fixed host-texel
     grid anchored at the near-plane centre (`shadow_crop_update_anchor` /
     `shadow_crop_snap_center`); both `mCroppedProjection` x/y/z rows and
     `mCropOrigin/Span` are patched before `mSecondProjection` is composed.
   - Near-only 2x renders the near cascade at 2048 while middle/far use 1024, so near
     keeps fine close-ground texels without changing the option state of the far map.
2. **Caster bias is expressed in the same world-space reference.**
   - `update_shadow_bias_scales` derives near and middle spans/texel sizes from the
     written `mCroppedProjection` (`cp[0], cp[5], cp[10]`) and scales slice 1's polygon
     offset (`set_shadow_bias_scale(1, units, slope)`) so its constant term has the near
     cascade's world reach (`near.span/middle.span`, at this trace 2435.5/8933.439 =
     0.273) and its slope term matches the near/middle projected texel ratio including
     map widths. The game's `3/80` normalized offset is therefore not left 3-4x stronger
     with middle's larger depth span.
   - The receiver-plane depth bias (`wwhdShadowReceiverBias`) runs only on layers 0/1
     (`shadow_uniform()`), so a magnified near/middle tap does not self-shadow a lit
     receiver slope.
3. **Cascade selection is blended in the mask.**
   - Near/middle crossfade (`kShadowCrossfadeBand = 0.10`, near split 1000 -> band
     900..1100) computes both projections and derivatives unconditionally, transfers the
     same normalized-UV dither offsets, and uses `wwhdShadowWideD` for the alternate
     layer; alternate UV/depth outside `[0,1]` is range-guarded (`wwhdAltIn`) so an
     out-of-range alternate keeps the primary instead of producing a lit line along the
     split.
   - Coarse footprint filtering (`wwhdShadowKernelCoarse`, minimum 3x3 box) and the
     per-map filter configs make the 1024 middle map and 2048 near map filter
     comparably without changing cascade selection.

The result is that near and middle agree in **window placement**, **world-space shadow
offset/contact**, **mask selection blend**, and **filter footprint**. When the near/middle
boundary crosses a wall, the two lookups have compatible shadows, so the crossfade is
invisible.

### 6.3 Why middle/far still behaves like vanilla with Consistent shadow detail ON

Four mismatches remain at the far seam:

1. **Far cascade is excluded from the consistent geometry and bias alignment.**
   With Consistent shadow detail ON, middle changes to the held full-slice side/depth
   (~9742 side / ~8933 depth, near-matched bias) while far keeps its game side
   (31924), exact full-slice depth (31136) and game-scaled normalized bias. Its constant
   bias world reach is roughly an order of magnitude larger than middle's
   (`~31136` vs `~2438`; ~3.3x larger slope reach from the 3.3x coarser texels). Far
   shadows are therefore peter-panned/self-shadow-suppressed compared with middle. The
   more Consistent shadow detail darkens and sharpens middle contact shadows, the more
   the untouched far map reads as the lit/different vanilla cascade.
2. **Far draws only the model list.** World geometry, terrain/cliff casters and the
   extra/opaque/translucent/effect/last lists are absent from cascade 2 by design.
   Any foliage/world caster shadow present in middle has no far-map equivalent at all,
   so the far lookup returns lit regardless of bias/crop. This is the structural
   content gap behind "very lit in far, much darker in middle".
3. **Far crop/depth are not held.** The far side follows `mDiameter` (scales with FOV
   animations; e.g. ~170 world units per step during a camera FOV ramp) and far depth
   uses the instantaneous full-slice depth rather than the held diameter span. FOV and
   band changes re-rasterise/rescale far while middle stays fixed, so shadows at the
   seam pop/shift relative to each other.
4. **The mask gradient cannot create missing far content; it can only fade.**
   After the section 5 stability fix, middle-side pixels stay on middle and far-side
   pixels blend from middle to far over `2 * 25% * Tfar` (~1712 units beyond Tfar) only
   while the middle alternate projection is in range. At a far-side receiver whose
   middle projection leaves the middle crop/depth window, `wwhdAltFIn` drops the blend
   back to the primary far map, which for world casters is lit. With Consistent shadow
   detail OFF the middle map uses the game crop/depth, so that range is even smaller.
   Also, with Shadow stability improvements OFF the far mask crossfade is off altogether,
   leaving the vanilla hard switch even when Consistent shadow detail is ON.

### 6.4 Proposed solution for middle/far

Make far cascade a first-class participant in the same consistency scheme, keeping the
stability fix (far-side-only mask gradient) as the selection layer:

1. **Far geometry follows the middle hold policy (zero GPU).**
   - Extend the middle mode-2 held crop path to `farActor` too: compute far side need
     from the unclipped slice's rotation-invariant diameter (1.06 margin, or measure
     whether a smaller margin suffices for far's 1024 map), hold on the same 8-step
     ladder with a small headroom (start 1.10; far already covers a 4x wider band, so
     do not coarsen it with middle's 1.25 unless needed), and hold far depth span on
     the same diameter need (1.5 headroom / 90-step window) centred on the full-slice
     z bounds. Keep the anchored world-fixed host-texel centre snap already added by
     `farCoverage`. This removes FOV/band-driven far rescales and makes its scale
     deterministic like middle.
   - Keep the far map resolution unchanged (1024 at 1x) for now; raising far to 2048
     is a separate memory/perf trade and not required for seam consistency.
2. **Far caster bias matches the near/middle world reference.**
   - Generalize `update_shadow_bias_scales` to slice 2 instead of resetting slice 2 to
     (1,1): compute far units/slope with the same `Metric` helpers and per-layer map
     widths so its constant world reach matches near/middle (units ≈
     `near.span/far.span`, slope ≈ `near.texel/far.texel` adjusted for the far layer's
     map width). Remove the ad-hoc `unitsScale = game_depth / slice_depth` in
     `farCoverage` once the held far depth span is used (or fold it into the general
     formula). This directly removes the ~10x constant-bias mismatch and the 3.3x slope
     mismatch that make far self-shadows missing compared with middle.
3. **Middle alternate coverage covers the far-side gradient (zero GPU).**
   - Under Consistent shadow detail (and stability), ensure middle's held depth span and
     side are large enough to contain receivers over the far-side crossfade reach
     (`Tfar .. Tfar + 2 * band * Tfar`) in light space. The existing middle depth
     headroom/diameter span already extends ~650 light-z units past the slice; measure
     `wwhdAltFIn` over that depth band in the trace (add a trace counter/flag if needed)
     and, if coverage is short, let the middle hold need `max(slice_diameter,
     band_extended_need)` or make the far-side blend stop at the range where middle is
     valid (`wwhdWF` remapped to the covered range) so the seam stays continuous
     instead of jumping to far/lit at the validity edge.
   - Keep the far-side-only gradient and `wwhdAltFIn` range guard; do not re-enable
     middle-side fade-to-lit (it caused the moving cliff-wall shadow).
4. **If the content gap remains visually unacceptable, add world casters to cascade 2
   only as a measured step.**
   - The mask/geometry fixes smooth and align the two maps, but a world/foliage shadow
     that is absent from the far map still has to fade to lit across the gradient (the
     section 5 behavior). If the player still sees the far side as too lit on foliage,
     enable the world/extra/opaque/translucent/effect/last lists in
     `drawShadowCascade` for cascade 2 (currently models only) under the same option
     gate, measure the added shadow draws/GPU time (`perf_test.py`, console log draw
     counts), and keep it only if the perf budget (30 fps target, stock clocks) holds.
     This is the only way to have real far-map detail for those casters; the gradient
     alone is an intensity fade, not detail.
5. **Gating and A/B.**
   - Keep the far full-slice centre/depth patch and far-side mask gradient under
     `shadow_stability()` only, so the 2026-12-25 cliff stability fix applies with
     **Consistent shadow detail** on and off.
   - Put the new far side/depth holds and far bias-reference scaling under the same
     `stability = shadow_uniform() && shadow_stability()` gate as the middle holds, so
     Consistent shadow detail ON is what aligns all three cascades; turning it OFF
     returns middle/far to the game's own values while the stability mask gradient still
     prevents a hard seam. `shadowstability 0` restores the vanilla hard far seam for
     A/B. (If the player wants far alignment even with Consistent OFF, gating it on
     `shadow_stability()` alone is a one-line change, but it would change the option's
     off state.)
6. **Verification.**
   - Host tests: extend `shadow_crop_test` for far mode-2 hold/anchor; `area_sample`
     for unchanged far-side gradient and range coverage; offline DKSH compile of the
     real mask if the generated source changes; native NRO build; console trace of B/C
     rows showing far `used`/depth held constant across FOV ramps and camera band
     changes with no repeated `[shadow-crop]` resizes; player visual check at the Outset
     cliff and bushes with Consistent ON/OFF and stability ON/OFF; perf check for the
     extra far casters only if step 4 is taken.
