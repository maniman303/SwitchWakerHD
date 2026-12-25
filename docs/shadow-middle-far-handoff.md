# Middle/far shadow handoff: abrupt change between middle and far cascades

Status: **implemented and deployed (2026-12-25)**, pending player visual check. This page
records the reported symptom, what the source and traces showed, and the implementation of
the recommended middle/far mask crossfade (`kShadowFarCrossfadeBand = 0.25f`, gated by
**Shadow stability improvements**).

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
  (`uf[14..17]`) and its derivatives, median far split `wwhdTF`, smoothstep weight `wwhdWF`,
  layer1/2 alternate sampling via `wwhdShadowWideD` with the shared dither offsets, and the
  middle-side `wwhdAltFIn` fallback `mix(wwhdMix, 1.0, wwhdWF)` when the far alternate is
  outside its crop/depth range. Near/middle crossfade generation is unchanged when only the
  near band is enabled.
- `runtime/src/gfx/deko/shaders_dk.cpp`: passes `kShadowFarCrossfadeBand` when
  `render::shadow_stability()` is on (independent of `shadow_uniform()`), logs `far crossfade
  25%`, bumps `kTransVersion` to 31.
- `runtime/tools/area_sample_test.cpp`: near-only, far-only, both-bands and invalid-fraction
  cases; `area_sample: ok`, `shadow_crop: ok`.
- Generated real mask rewritten with both bands at 1024/2048 px; offline `dksh_cache build`
  compiled 1/1 with `failed: 0 in glsl_to_deko, 0 in uam` for both sizes.
- Native pinned-toolchain NRO built (`built build\switch-dk\wwhd.nro`) and deployed
  (`crc32 ok`, game restarted; console debug server answered). Player verification pending.
