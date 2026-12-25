# Shadow stabilization plan: stop-at-each-gate

Status: **active plan (2026-12-25)**. Not every possible shadow issue needs fixing:
each gate stops as soon as the player confirms the current situation is good enough.
Further work starts only when a specific residual artifact is still visible.

Current reference: [shadow-system.md](shadow-system.md). Research and implementation
records: [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md),
[shadow-near-gradient-blur.md](shadow-near-gradient-blur.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md).

Detailed pivot findings and the ready diagnostic/implementation spec:
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).

## Course correction after the Dec 23-25 fixes (why visible impact stayed small)

The recent fixes (crop/near-fit/depth-span holds, far depth hold, fixed constant-bias
reference with the D16 receiver floor, crossfade/consistency work) fixed **shadow-map-state**
problems: grid/scale drift, projection breathing, self-shadow acne and cascade consistency.
They are verified in traces (e.g. all three `cp0`/`cp5`/`cp10` single-valued during a turn),
but they do not change the dominant edge artifact for three reasons:

1. **Most anti-aliasing code is bypassed in the shipped Default resolution regime.**
   Default Original now uses near 2048 / middle 1024 / far 1024. At Outset the middle crop
   side is ~4466.7, so one middle map texel is ~4.36 world units. The captured failure view
   had a world footprint of ~9.7 world units per 960x540 mask pixel (4.21 host texels on the
   old 4608 Continuous+ map at 10623.7 side); at Default 1024 that is only
   `smax = 9.7 / 4.36 = 2.23` host texels/pixel (good angle: ~1.16). The mask kernel returns
   the fixed 3x3 coarse box for `smax <= boxLimit - 0.5 = 2.5`, so the footprint-aware kernel
   runs only on extreme grazing pixels; the near layer returns a single 2x2 compare at
   `smax <= 2`. The v2 filter was validated at 4.21 texels/px on removed 4608-map modes; the
   shipped Default sits mostly in the magnified/box regime where that filter is not exercised.
2. **The remaining artifact is a screen-space sampling/reconstruction problem, not map-state
   drift.** The shadow mask is a 960x540 screen-space pass over a 1280x720 scene, with a
   single receiver per mask pixel reconstructed from a 2x2 scene-depth gather (farthest of
   four depths) and the game's normal offset `20 * (1 - |N.L|)^9` (up to 20 world units, i.e.
   ~4.6 middle-map texels). That lookup is view-dependent: as the camera translates/rotates,
   the reconstructed position/normal can jump, moving a thin shadow sample discontinuously
   across the map even when the shadow map itself is completely static. The robust
   own-depth/own-normal path (`wwhdOwnDepth`/`wwhdOwnNormal` in `area_sample.h`) exists only
   for the optional depth-aware blur twins, not the primary mask.
3. **We optimized what our instrumentation could see.** `shadowtrace` logs CPU-side
   projections/crops, which are now stable; it cannot see the mask's receiver reconstruction,
   the actual active filter branch, or screen-space aliasing. We had no per-mechanism visual
   metric, so changes were bundled and judged as a whole; the artifact's dominant share is in
   a stage no recent fix touched.

### Pivot (diagnose by ablation before more fixes)

Add one diagnostic build with independent dev-only A/B switches and test each at the
reported camera angle/terrain view:

1. **Receiver path:** game max-depth/normal + normal offset vs `wwhdOwnDepth`/`wwhdOwnNormal`
   in the primary mask vs normal offset off/clamped. If this removes most shimmer, make the
   robust receiver reconstruction the fix.
2. **Lookup/filter:** game single compare vs current 3x3 coarse box vs forced footprint kernel
   (lower box limit) vs shadow map resolution: near+middle 2048 in the existing 2048
   allocation (far 1024) — no extra VRAM — to separate resolution from filtering.
3. **Mask resolution:** render the shadow mask at output resolution (1280x720) instead of
   960x540, or bypass the blur chain, to quantify screen-space alias share.
4. **Map state (control):** `shadowstability 0/1` and `shadowuniform 0/1`; expected minimal
   visual change on the base shimmer, confirming the map-state fixes are not the lever.

Only after ablation identifies the largest share should code be changed: expected highest-win
order is primary-mask own-depth/normal reconstruction, then middle-map effective resolution /
mask resolution, then temporal filtering. Bias/crop work should stay frozen except for
regressions.

## A/B gating rule

Every stabilization change must sit behind a Dev-tab option so the player can A/B
it in the game: the existing **Shadow stability improvements** (`switchShadowStability`,
default on, behind **Show developer options**, debug server `shadowstability [0|1]`),
or a new Dev-tab A/B checkbox for a change that must be tested separately. Turning it
off restores the previous behavior. No player-facing option is added for a stability
fix; the changes must not be always-on outside the Dev switch. **Decision (2026-12-25):
all new shadow changes use the existing shared options and no extra checkbox: stability
changes (map resolution, mask lookup/filter, crop/holds) go behind the single Dev option
**Shadow stability improvements**; continuity changes (crossfade/bias, receiver reconstruction,
normal offset) go behind the single shared **Consistent shadow detail** (shadow continuity)
option. The diagnostic ablation bits are grouped the same way and filtered by their option.**
The current depth-span/hold change is under **Shadow stability improvements** together with
**Consistent shadow detail** (`stability = shadow_uniform() && shadow_stability()` in
`hook_027C8270`); `shadowstability 0` disables it.

## Decision rule for every gate

After each change:

1. **Player check:** the player confirms appearance in the affected situations (no
   agent screenshots).
2. **Technical check:** logs/traces show the targeted instability is gone, 0 failed
   shaders, stock clocks (CPU 1020 MHz, GPU 384 MHz, memory 1331 MHz), and no
   regression below 30 fps at the reference scene.
3. **Gate:** **good enough -> STOP**; do not implement remaining gates. Otherwise
   continue only to the gate matching the remaining artifact.

Default outcome is **stop**. Every gate requires a concrete "still bad" observation
before the next gate starts.

## Current baseline (after the depth-span fix, 2026-12-25)

- `runtime/src/gfx/shadow_crop.h`, `runtime/src/interp_fx.cpp`,
  `runtime/tools/shadow_crop_test.cpp`: depth-span need is the slice's projected 3D
  diameter (rotation-invariant at a fixed band); the hold uses consecutive-low
  shrinking and lands on the headroom ladder (depth headroom 1.5, window 90 steps;
  side headroom 1.25, window 45).
- Host tests: `shadow_crop: ok`, `area_sample: ok`.
- Console: scripted Outset-village rotation/walk went from 18 `[shadow-crop]` events
  before the fix (middle depth span ping-ponging) to 5 after load (one load-reset per
  context plus one middle resize when the band changed). Short trace after the run:
  84 `B` rows, `cp0`/`cp5`/`cp10` each one unique value per context, 0 failed shaders,
  stock clocks. `shadow clear 2048x2048` was ~0.8-0.9 ms and `shadow 2048x2048`
  ~1.8-2.8 ms in the console pass log.

---

## Gate 0 — Verify the current depth-span fix is good enough

**Goal:** Confirm the deployed baseline needs no further shadow work.

**Evidence already collected:** see "Current baseline" above.

**Player check:** walking/running edges stable enough; turning in place stable
enough; close-ground blockiness and middle acne acceptable.

**Gate:**
- **Yes -> STOP.** Commit/keep the current fix and ship it.
- **No -> note the remaining artifact** (turn shimmer, contact-edge breathing,
  close-ground blocks, seam pop, 60 fps pop, etc.) and start only the matching gate.

---

## Gate 1 — Near mode-1 fitted scale stability

**Trigger only if:** turning/band changes still shimmer or show near re-rasterisation;
trace shows near `cp[0]`/`cp[5]` changing.

**Goal:** Hold the near cascade's fitted x/y extent with the same ladder/headroom/
consecutive-low policy as the crop side.

**Work:** extend `hook_027C8270` near path and `runtime/src/gfx/shadow_crop.h`;
preserve coverage, whole-texel translation snap, depth-span diameter hold; add host
tests in `shadow_crop_test.cpp`.

**Status (2026-12-25):** implemented and console-verified: `shadow_crop_patch_projection_xy`,
`shadow_crop_apply_x/y`, and the near `hook_027C8270` hold of the full-slice projected x/y
extents with the existing snap + depth hold; gated by **Consistent shadow detail** +
Dev **Shadow stability improvements**. Near headroom is 1.0 (tight ladder) to keep close-ground
near sharpness; the held fit at Outset was 1024 x 608.9 for a 977.1 x 597.2 need (vs the game's
~988 x 582 live fit). Host tests pass (`shadow_crop: ok`, `area_sample: ok`); native NRO built
(`built build\switch-dk\wwhd.nro`) and deployed (`crc32 ok`). Scripted Outset rotation
(yaw span ~356 deg) trace: 409 `B` rows, near and middle `cp0`/`cp5`/`cp10` each 1 unique value,
0 failed shaders, stock clocks. `shadowstability 0` A/B: near `cp0`/`cp5`/`cp10` 54/53/54 unique
values during the same turn, and `[shadow-filter] ... far crossfade off, coarse box off`; restored
on. Player visual check pending. Note: far `cp10` still changed (82 unique) during the turn
because the far cascade is deliberately excluded from the holds; revisit only if far shimmer is
reported.

**Gate:**
- Near scale held at one value across a normal walk/turn; `[shadow-crop]` has no
  near churn; no clipping at map edges; player accepts turn/walk stability.
- **Yes -> STOP.** If no, continue only to Gate 2 if the residual is edge/contact
  breathing, or re-evaluate resolution for staircasing.

**Result if stopped:** near cascade no longer re-scales during camera turns;
remaining issues listed.

---

## Gate 2 — World-space caster-bias reference

**Trigger only if:** shadow edges/contact shadows still visibly breathe or shift
while orbiting/band changes, or trace shows bias values varying with orientation.

**Goal:** Scale caster bias against a fixed world-space reference instead of near's
live span/texel.

**Work:** update `update_shadow_bias_scales` (`runtime/src/interp_fx.cpp`) and
`runtime/src/gfx/shadow_bias.h`; calibrate on Outset rocks/bushes/sloped ground;
keep a temporary A/B until accepted.

**Status (2026-12-25): implemented and deployed, visual confirmation pending.** Gate 2 fixes
only the **constant polygon-offset term** with the world-space span reference
(`kShadowBiasReferenceSpan = 790`) under `shadow_stability()` (`shadowstability 0` =
near-relative units for A/B). The **slope term** stays geometry-derived
(`nearPixels/1024`, `near.texel/middle.texel * basePixels/1024`): a fixed slope reference
dropped middle/far slope from 0.149 to 0.089 at band far 3425 and caused terrain-angle acne.
The constant-term D16 deficit is covered on the receiver side: `wwhdShadowReceiverBias` adds
a 2-LSB D16 floor (`2.0 / 65535.0`) in the normal and degenerate-Jacobian paths
(`kTransVersion` 35). Console check 2026-12-25: mask 32,285 bytes compiled once (1796 ms, 0
failed); bias logs show fixed constant units + geometry slope (`near 1.683/2.000`,
`middle/far 0.546/0.162` at boot band); 0 failed shaders, stock clocks; host tests
`shadow_crop: ok`, `area_sample: ok`; NRO built/deployed. Far depth hold retained (all
contexts `cp10` one unique value across the turn trace). Player visual check pending.

**Gate:**
- `[shadow-bias]` scales constant across an orbit/walk at fixed band; no acne or
  peter-panning; player confirms edge/contact stability.
- **Yes -> STOP.** If no, continue only for seam pop (Gate 3) or far handoff (Gate 4).

**Result if stopped:** shadow edge offset/contact stability fixed at zero GPU cost.

---

## Gate 3 — 60 fps split/cull alignment

**Trigger only if:** at 60/40 fps modes casters pop or vanish at the moving near/middle
or middle/far edge.

**Goal:** Give the worker cull job the same interpolated split values the draw pass
uses.

**Work:** pass interpolated splits to the cull path or cull the union of before/after
bands; A/B with `WWHD_INTERP_SHADOW_SPLIT=0` on the console.

**Gate:**
- No band-edge caster pop in blended passes; `WWHD_INTERP_SHADOW_SPLIT=0` shows no
  residual gap.
- **Yes -> STOP.** If no, continue to Gate 4 only if far handoff remains.

**Result if stopped:** 60 fps split edge pop resolved at CPU-only cost.

---

## Gate 4 — Far actor handoff

**Trigger only if:** distant foliage/tree/wood shadows still appear, vanish or change
abruptly at the middle/far split.

**Current observation (2026-12-25):** after excluding the far cascade from the
**Consistent shadow detail** crop/depth/bias changes and deploying, the player reports the
transition is still too fast at the middle/far split: bushes are very lit in far and
suddenly much darker in middle; the change must be spread over a bigger distance like a
gradient. Trigger met. Findings and the recommended middle/far mask crossfade are in
[shadow-middle-far-handoff.md](shadow-middle-far-handoff.md).

**Status (2026-12-25):** implemented as `kShadowFarCrossfadeBand = 0.25f` in the mask
rewrite, gated by **Shadow stability improvements**, built and deployed; host tests pass,
offline mask DKSH compile 0 failed, NRO built/deployed (`crc32 ok`); player visual check
pending as the gate for this work.

**Follow-up (2026-12-25):** player reported a shadow on a cliff wall moving top-to-bottom
when getting closer and bottom-to-top when getting farther, present with stability ON and
gone with stability OFF at either **Consistent shadow detail** setting. Root cause: the
far crossfade itself was the bad call — blending middle and far maps by view depth moves
the blend boundary across surfaces as camera distance changes, and the maps do not hold the
same casters (far models-only, cascade 1/2 cull different actor bands) or crop/bias. The
centered band faded valid middle world shadows toward lit and slid them along the wall; the
far-side-only follow-up made far-layer pixels read the missing-middle map, dropping far
actor shadows ("many far shadows gone") and still sliding. **Disposition: middle/far mask
crossfade disabled in the shipped shader (`far_crossfade_fraction = 0`), `kTransVersion`
33; `docs/shadow-middle-far-handoff.md` section 6 records the failure and the far-cascade
alignment solution (hold/bias/caster content) needed before any safe blend can return.**
The earlier far full-slice patch stays (draw/lookup consistent). Host tests pass; rebuild
and deploy pending player check that cliff shadows stay fixed and far shadows return.

**Goal:** Make the far-cascade handoff continuous.

**Status (2026-12-25):** first implementation (centered/far-side mask crossfade) was a bad
idea and caused cliff shadows to slide with camera distance plus missing far actor shadows;
disabled in `shaders_dk.cpp` (`kTransVersion` 33). Replacement gated by the Picture tab's
**Consistent shadow detail** (not stability): far cascade now draws the same world/extra
caster lists as middle and its caster bias is scaled to the near/middle world reference
(`hook_02736C10` extra-cascades flag, `update_shadow_bias_scales` slice 2). Built and
deployed (`crc32 ok`); player visual check and draw/perf cost measurement pending.

**Work:** measure per-caster-class fade overlap; either fade world casters out before
the far split or draw world casters in cascade 2 during the fade (measure extra draws).

**Gate:**
- No abrupt far handoff during walk/turn; player accepts transition; no 30 fps
  regression at stock clocks.
- **Yes -> STOP.** If no, continue to Gate 5 only if close-ground near blocks remain.

**Result if stopped:** far shadows transition gradually; added cost documented and
within budget.

---

## Gate 5 — Close-ground near-shadow resolution

**Trigger only if:** close-ground near-shadow staircasing is still visibly unacceptable
with static near-only 2x (near 2048, middle/far 1024 at Original).

**Goal:** Reduce near magnification blocks without paying High-map cost everywhere.

**Ordered options, stop at first acceptable result:**
1. Confirm/measure static near-only 2x at the failure view.
2. Try 4x near layer (~32 MiB) or a small separate near detail map.
3. Only if still needed: sub-texel edge reconstruction in the mask for magnified near
   pixels (N3).
4. Only if still needed: screen-space contact/near ray-marched shadow (N4).

**Gate:**
- Player confirms the close-ground view is acceptable; if a new shader/resolution step
  is added, stock-clock `perf_test.py` shows no unacceptable frame-time loss.
- **Yes -> STOP.** If no, continue only to Gate 6 for grazing/far residual.

**Result if stopped:** close-ground blockiness reduced to an accepted level with
documented cost.

---

## Gate 6 — Shadow clear cost (optional perf follow-up)

**Trigger only if:** profiling shows the full 2048x2048x3 clear (~0.8-0.9 ms)
meaningfully affects the target scene, or near-only 2x is kept and its cost needs
trimming.

**Goal:** Clear only the active per-layer rect instead of the whole allocation.

**Work:** per-layer rect clear in `runtime/src/gfx/deko/surfaces.cpp` / clear path;
fallback to full clear where a rect clear is unavailable.

**Gate:**
- Clear pass time drops toward the old 1024 class (~0.2-0.3 ms); no visual change;
  tests pass.
- **Yes -> STOP.** If no, accept the cost and stop unless frame time is still over
  budget.

**Result if stopped:** near-only 2x kept at lower fixed cost.

---

## Gate 7 — Extreme grazing/far footprints (fallback only)

**Trigger only if:** far/grazing views still show waves after the above and the player
considers them unacceptable.

**Goal:** Add shadow-map LOD or a prefiltered visibility fallback for footprints beyond
the fixed tap cap.

**Work:** mip/prefiltered copy or equivalent designed for the compare sampler's limits
(one mip, no anisotropy); progressive blur with distance, near stays mip 0.

**Gate:**
- Far/grazing aliasing acceptable; no LOD seam popping; performance measured.
- **Yes -> STOP.** If no, document as an accepted known limitation with measurements.

**Result if stopped:** either fixed within budget or explicitly documented as out of
scope.

---

## Final deliverable for each stopped gate

- the specific change kept;
- host test results and NRO/console verification;
- trace/profile numbers proving the targeted artifact is gone;
- the player's "good enough" confirmation;
- known residual issues explicitly listed but not pursued.

**Global stop condition:** once the player says the current shadow stability is good
enough at any gate, no remaining gates are implemented.
