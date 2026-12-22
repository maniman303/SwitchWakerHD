# Near/middle detail unification: implementation plan, review and record

Status: **implemented and console-verified (2026-12-22)**. Both parts are behind the Picture tab
option **Consistent shadow detail**. The first console report ("Consistent shadow detail does not
render cascade 1 at all") exposed a real bug in the crossfade split lookup; the verified root
cause, diagnosis trap and fix are recorded in section 6. The analysis that led to this plan is in
[shadow-near-middle-detail.md](shadow-near-middle-detail.md).

## 1. Goal and constraints

- Make the Default sun-shadow near/middle handoff continuous and less different in detail on all
  receiving surfaces (rocks, bushes, terrain, actors), without adding a shadow pass, increasing
  shadow map resolution, or restoring removed player options.
- Keep the existing Default three-cascade layout, the game's split ranges/fades, the built-in
  fingerprint-free mask filter and all existing stability fixes.
- No edits to `decomp/` or `mods/ZeldaWWHDMods/`; runtime changes only. Console offline: host
  tests, offline mask rewrite/DKSH compilation, and the native NRO build must carry the change
  until a console check is possible. No screenshots.
- Fresh-install/player defaults stay unchanged (no new UI/settings keys; any diagnostic env is
  test-only and off by default if added, though this plan adds none).

## 2. Initial proposed changes from the analysis

The analysis recommended Phase 1 "same-pass" fixes:

- **A. Tight crop + hold for mode-2 middle/actor cascades** (`shadow_fit` idea): replace the
  game's 3D diagonal crop square with the projected 2D footprint square (`*1.06` margin), and
  hold the side on a 16-step ladder with the 45-step window / 12-step shrink deadband so camera
  rotation does not resize the map every frame.
- **B. Per-cascade caster bias normalization**: equalize the world-space polygon-offset reach
  of the near/middle/far cascades.
- **C. Per-cascade dither/softness normalization**: scale the mask's normalized-UV dither so
  world-space penumbra width matches between cascades.
- **D. Mask crossfade at the internal near/middle split**: replace the hard per-pixel threshold
  branch over a narrow receiver-depth band with a smooth blend of the two cascades' filtered
  lookups.

The plan was to implement the simple subset offline. The review below tests each against the
source and rejects unsafe/unnecessary assumptions before coding.

## 3. Review and reanalysis (corrections to the initial plan)

### 3.1 A: tight crop + hold — accepted, with exact scope

- Recovered the previously tested math from git history (`05fae7d^`, removed `gfx/shadow_fit.h`,
  `runtime/tools/shadow_fit_test.cpp`). It uses:
  - context workspace corners at `ctx + 0xAC` (8 x float3),
  - light affine at `ctx + 0x134` (12 floats),
  - light projection at `ctx + 0x164` (16 floats),
  - projects all 8 corners with homogeneous divide and returns `max(extentX, extentY) * 1.06`.
- **Correction to the earlier plan:** do **not** switch cascade 0/middle to game projection
  mode 1. Mode 1 has no `quantizeDown` origin snap; switching modes would require a new host
  origin-quantization path and matching cull-plane validation that cannot be console-tested
  offline. Mode-2 tight side + hold uses the proven projection path and keeps the existing
  host-texel origin snap (`hook_027C8270` dimensions substitution).
- Apply only where the hook already is: `mode == 2 && mCropEnabled`, i.e. the game's middle and
  actor cascades; cascade 0 (mode 1) is untouched.
- State must be per `ShadowContext` (TV and GamePad, cascade 1 and 2 each), protected by a
  mutex because the worker cull job calls `027C8270` too. Use `interp::logic_steps()` for the
  window/deadband just like the old code.
- Never use a side smaller than the frame's `need`; restore the game's `mDiameter` after the
  original call. Use the old ladder/peak/12-step deadband to avoid resizing on camera yaw.
- This is a Default internal fix, not the removed Shadow fit option: no UI, no settings key,
  no modes. The old header/test will be re-created under neutral names (`gfx/shadow_crop.h`,
  `runtime/tools/shadow_crop_test.cpp`) with only this fixed behavior and tests.
- Diagnostics: `shadow_trace`'s `B` row already has `game/need/used` slots; fill `need`/`used`
  with the tight/held values instead of repeating `game`. Log crop-side changes as
  `[shadow-crop]`.

### 3.2 B: caster bias normalization — rejected for this offline pass

Reanalysis found the earlier assumption "just equalize world-space bias" under-specified:

- Deko's actual path is `dkCmdBufSetDepthBias(cmd, units=3, clamp=0, slope=5)`; deko3d sends
  Maxwell `PolygonOffsetUnits = constantFactor * 2 = 6` and `PolygonOffsetFactor = 5`.
  The exact D16 minimum-resolvable-difference unit (`r`) and Maxwell polygon-offset formula are
  not documented in this tree; the constant term's world reach depends on depth span and the
  slope term's world reach depends on per-pixel NDC depth gradient and texel size.
- A projection-derived correction can be computed, but the direction is not safe offline:
  - matching middle down to near's smaller world bias risks shadow acne/self-shadow on the
    coarse middle map (the original coarse bias exists to suppress rasterisation/depth slope
    error);
  - matching near up to middle's larger world bias risks peter-panning/contact-shadow loss in
    the near field.
- Either is a visual calibration that needs a console render/test; guessing a coefficient now
  violates the "no false assumptions" rule. Also the deko-side scaling needs a reliable
  per-cascade index handoff from `drawShadowCascade` to the render-thread draw path, which is
  extra machinery for an unverified correction.

**Decision:** do not change caster bias in this implementation. Keep a precise follow-up note
for the console session: measure edge shift/apparent offset of a known caster across the seam
and test scaling only with a debug-only lever after baseline A+D is checked. The analysis doc's
"Phase 1 B" is downgraded to deferred.

### 3.3 C: dither normalization — rejected/deferred for this offline pass

- The actual `mNoiseWidth` / `uf_remappedPS[19].x` value has never been measured; the old
  doc's "~1% of the map" was inferred from the `0.01` shader literal. Scaling the dither per
  cascade without knowing the real value could remove the intended penumbra, change the look
  globally, or make the crossfade sample different dither patterns.
- In the real mask the two dithered compares use UV offsets derived from screen hash; keeping
  the same offsets for both cascades in crossfade preserves the game penumbra pattern, whereas
  per-cascade scaling would need extra per-cascade uniforms/derived scales and careful
  derivative handling. This is not a simple safe change.
- Also the built-in footprint filter bypasses when `smax <= 2`; changing softness is better
  handled by resolution/split later, not by blind dithered-UV rescaling.

**Decision:** defer until `mNoiseWidth` is measured on console; crossfade reuses the exact same
dither offsets for both cascades (correctness/consistency).

### 3.4 D: mask near/middle crossfade — accepted, with shader-correctness fixes

The first idea (sample the alternate cascade inside a branch in the filter helper) had a real
GLSL flaw: `wwhdShadowWide` computes `dFdx/dFdy` internally, and calling it inside a per-pixel
`if` (crossfade band / cascade layer) is derivative use in non-uniform control flow
(undefined). It would also select the alternate base UV piecewise before differentiating,
giving wrong/clamped gradients across the threshold.

**Corrected design:**

1. **Split the filter helper:** `wwhdShadowKernel(t, p, dUvX, dUvY)` does the footprint math
   from explicit UV derivatives; `wwhdShadowWide(t, p, baseUv)` keeps the old signature and
   passes `dFdx(baseUv)/dFdy(baseUv)`; `wwhdShadowWideD(t, p, dUvX, dUvY)` is the explicit
   derivative entry for the alternate cascade.
2. **Save the receiver position:** right before the mask's first matrix-selection predicate
   (`predResult = (intBitsToFloat(R0i.w) == 0.0);`), capture
   `vec4 wwhdShadowP = vec4(intBitsToFloat(R0i.x/y/z), 1.0)`. This is the normal-offset receiver
   position the existing matrix blocks transform.
3. **Projectboth near and middle matrices unconditionally** after the existing primary/base UV
   setup at the texture-call site, using the mask's actual matrix rows:
   - cascade 0 rows `uf_remappedPS[6..9]`,
   - cascade 1 rows `uf_remappedPS[10..13]`,
   with `wwhdShadowProject(p, r0,r1,r2,r3)` returning `(x/w, y/w, clamp(z/w,0,1), 0)`.
   Compute `dFdx/dFdy` of both base UVs unconditionally in main (not inside a per-pixel branch)
   before any conditional alternate sampling.
4. **Keep the existing primary path and output algebra:** replace the two texture assignment
   statements (`R3i.x = floatBitsToInt(texture(...));` and `R0i.x = ...`) with a block that:
   - captures original compare UVs `wwhd_q1/q2` before overwriting `R3i.x/R0i.x`,
   - computes primary filtered 0.8/0.2 mix `wwhdMix`,
   - computes cascade layer from `roundEven(intBitsToFloat(R3i.z))` and receiver depth
     `-intBitsToFloat(R2i.z)`, first-split threshold `min(uf_remappedPS[1..3].x)` (the three distance thresholds are ordered arbitrarily in the mask, which only counts them),
   - uses smoothstep band `[t - H, t + H]`, `H = max(2.0, fraction * t)`, with `fraction =
     0.10` compile-time (no new setting; revisit only with console visual test and bump
     `kTransVersion` if changed),
   - only for layer 0 or 1 and only when `0 < w < 1` effectively, samples the alternate
     cascade (layer 1 from near primary; layer 0 from middle primary) with the exact same
     normalized-UV dither offsets (`q.xy - baseUV`) and its own base UV/projection depth,
     filters it via `wwhdShadowWideD` with derivative pairs computed in step 3, and blends:
     - primary layer 0: `mix(near, mid, w)`
     - primary layer 1: `mix(mid, near, 1 - w)` (equivalent to `mix(near, mid, w)`)
   - writes the same final value into both `R3i.x` and `R0i.x`, so the existing tail
     `0.8*R3i.x + 0.2*R0i.x + farFade` returns the mixed shadow unchanged.
5. **Fail closed:** the rewrite requires the exact existing mask shape (sampler decl, base UV,
   normal-offset or PV0ix=0 form, exactly two texture calls, both assignment statement shapes,
   marker predicate). If any shape is missing, return 0 and leave the shader untouched (the
   game's hard selection keeps working). No partial source mutations on validation failure.
6. **Scope:** crossfade the near/middle boundary (the smallest of `uf_remappedPS[1..3].x`, i.e. the middle split) only. Cascade 2
   (far actor-only) and the far fade remain the game's path; this keeps the feature small and
   matches the reported rock/bush near/medium pop. A future far-boundary blend can reuse the
   same helpers after console observation.
7. **No far-fade rewrite:** existing `R1i.y` and `R2i.w` outputs remain the game's far fade and
   normal softness; blending happens before they are added/scaled.
8. **Shader cache:** generated source changes -> bump `shaders_dk.cpp` `kTransVersion` 12 -> 13
   and log the filter + crossfade status. Offline DKSH compilation of the regenerated real mask
   must pass before finishing.

### 3.5 False assumptions caught in the earlier analysis/plan

- "Same branch can just call the filter twice": rejected; derivatives must be outside
  per-pixel divergent control flow, hence two unconditional base projections/derivative pairs
  and explicit `WideD` helper.
- "Mask threshold `uf_remappedPS[1].x` is the first/near-middle split": corrected from source and
  then confirmed on console. The mask compares `-R2i.z > uf_remappedPS[1].x`, `[2].x`, `[3].x`
  and only **counts** how many are passed; the three distance thresholds are not stored in a fixed
  slot order (in the tested village layout `[1].x` held the far split ~1395, not the middle split
  420). The first (near/middle) split is their smallest value, `min(uf[1..3].x)`. The count
  selects matrices `[6..9]`, `[10..13]`, `[14..17]` and layer `roundEven(count)`. This was not
  merely a review correction: using `[1].x` caused the console bug in section 6.
- "Dither offsets can be reconstructed from `R3i.x` after sampling": corrected; original
  assignment overwrites `R3i.x`, so `wwhd_q1/q2` must be captured before the calls.
- "Layer is in `R0i.w` at the texture calls": corrected; `R0i.w` was overwritten by compare
  depth by then; layer is `R3i.z` (and copied to `R0i.z`).
- "Equalize bias with a simple scale": rejected for this offline pass (section 3.2).
- "Dither scaling is safe": rejected/deferred (section 3.3).
- "Tight crop can use mode 1 for middle": rejected for this pass due origin snap/cull risk;
  mode-2 tight side + hold is the tested path (section 3.1).
- "Crossfade can be a filter-level option": no; the non-crossfade `rewrite_shadow_area`
  signature/tests stay compatible with default `crossfade_fraction = 0`.

### 3.6 Final approved scope

1. `runtime/src/gfx/shadow_crop.h` — pure tight-side + ladder/peak/deadband apply, and
   `runtime/tools/shadow_crop_test.cpp` + CMake test target.
2. `runtime/src/interp_fx.cpp` — `hook_027C8270` always uses tight side + hold for mode-2
   cropped cascades, restores game diameter, fills trace `need/used`, logs `[shadow-crop]`.
3. `runtime/src/gfx/area_sample.h` — filter kernel/wrappers refactor + near/middle crossfade
   rewrite with fail-closed validation; `kShadowCrossfadeBand = 0.10f`.
4. `runtime/src/gfx/deko/shaders_dk.cpp` — pass crossfade fraction, update log, bump
   `kTransVersion` to 13.
5. `runtime/tools/area_sample_test.cpp` — update filter helper assertions and add crossfade
   shape/fail-closed tests.
6. Final UI/settings follow-up: **both** the tight crop/hold and the near/middle crossfade are
   behind one Picture tab checkbox, **Consistent shadow detail** (`switchShadowUniform`,
   default on; help text in all six menu languages, `gfxsw::shadow_uniform()` /
   `set_shadow_uniform()`), with `invalidate_shader_variants()` on toggle and a mask variant
   key that includes the option state. No old removed options return, no hook-list changes, no
   build/gen retranslation.

## 4. Verification plan (offline part; console follow-up in section 6)

1. Zig host tests: `area_sample_test` and `shadow_crop_test` (C++20, `-D_USE_MATH_DEFINES`,
   `-UNDEBUG`).
2. Generate the rewritten real mask (`build/mask_gl/239a8daca05e5fd9_ps.glsl`) with the new
   filter+crossfade at 1024 and 2048 map widths; inspect generated block; package a one-source
   WGS1 file and run pinned `build/dksh_cache-pinned/dksh_cache.exe build` to verify
   `glsl_to_deko` + UAM compile with `failed: 0`.
3. Rebuild NRO with the pinned native toolchain via `tools/switch/build_switch.py --devkitpro
   build/toolchain/699a0b2aa752/devkitpro`; report last line/exit code.
4. No console deploy (offline). Note the unverified items: visual strength of 10% crossfade,
   tight-crop margin/ladder on hardware, any GPU cost of extra banded samples, and deferred
   bias/dither calibration.

## 5. Implementation and build record

Initial offline implementation on 2026-12-22 (console verification and the crossfade split fix are in section 6):

- `runtime/src/gfx/shadow_crop.h`: `shadow_crop_tight_side`, ladder, window/peak/12-step
  deadband `shadow_crop_apply`; `runtime/tools/shadow_crop_test.cpp`; CMake target
  `shadow_crop_test` (host run with pinned zig or CMake).
- `runtime/src/interp_fx.cpp` `hook_027C8270`: mode-2 crop side replaced by tight side +
  hold per `ShadowContext`, game `mDiameter` restored after the call, `shadow_trace` `B` rows
  record real game/need/used, change log `[shadow-crop]`; diameter restore is guard-triggered
  whenever a modified side was written (including the case tight==game with a held side).
- `runtime/src/gfx/area_sample.h`: filter kernel split into `wwhdShadowKernel`, `wwhdShadowWide`
  (old signature), `wwhdShadowWideD` (explicit derivatives); crossfade rewrite with
  `wwhdShadowProject`, unconditional dual projection/derivative computation, smoothstep band
  `max(2.0, 0.10 * split1)`, same dither offsets in both cascades, mixed result written to
  both compare slots; fail-closed shape validation. `kShadowCrossfadeBand = 0.10f`.
- `runtime/src/gfx/deko/shaders_dk.cpp`: `kTransVersion` 12 -> 13 for the initial implementation
  (probe builds during diagnosis used 14..22; the final shipping fix uses **23** so stale local
  probe shaders cannot be reused), passes `kShadowCrossfadeBand`, logs `crossfade 10%`.
- `runtime/tools/area_sample_test.cpp`: updated filter helper assertions and added crossfade
  success/fail-closed cases.
- Picture tab option **Consistent shadow detail**: `renderer.{h,cpp}` atomic
  `render::shadow_uniform()` (default true), `switch_renderer.h` / `deko/backend.cpp`
  `gfxsw::shadow_uniform()` / `set_shadow_uniform()` (logs and calls
  `gfxdk::invalidate_shader_variants()` on change), `settings_switch.{h,cpp}` key
  `switchShadowUniform` (`"1"` default, `"0"` off, loaded in `apply_at_start`),
  `overlay_switch.cpp` Picture-tab checkbox, `ui_text_switch.{h,cpp}` label/help in English,
  Spanish, French, German, Italian and Portuguese, and `perf_test.py` `LOAD_SETTINGS` records
  the key. `hook_027C8270` and the mask rewrite/key are gated by `render::shadow_uniform()`.
  Off restores the game's live mode-2 crop side and the filter-only mask (no crossfade);
  the host origin snap, far-cascade stability, built-in filter and split/fade interpolation
  stay active.
- Docs updated: `docs/shadow-system.md` (options/fixed list, section 3.2, filter section 4,
  controls/logs), `docs/shadow-near-middle-detail.md` top status, `docs/perf-test.md` defaults
  paragraph, and this file.

Checks run (all passed; console offline):

- Pinned zig C++20 host tests (re-run after the option gating):
  - `area_sample: ok` (`area_sample_test.cpp`)
  - `shadow_crop: ok` (`shadow_crop_test.cpp`)
- Real mask rewrite (`build/mask_gl/239a8daca05e5fd9_ps.glsl`, which is the decompiled mask
  after gather-rays):
  - 1024 map: `n=2`, 24,862 bytes, hash `12ca7e1941243822`
  - 2048 map: `n=2`, 24,864 bytes, hash `cc610bb58a0a755e`
  - generated shader inspected: `wwhdShadowP` declared in `main` scope and assigned before
    matrix selection; both cascade projections/derivative pairs unconditional; alt
    `wwhdShadowWideD` calls inside the near/middle band; both compare slots set to `wwhdMix`.
- Offline DKSH compile (`build/dksh_cache-pinned/dksh_cache.exe build` over a one-source WGS1
  built from each rewritten source):
  - First attempt caught a real scoping bug in the generated mask: `wwhdShadowP` had been
    declared inside the normal-offset/matrix-selection block and was not visible at the texture
    calls. Fixed by declaring `vec4 wwhdShadowP = vec4(0.0);` in `main` scope and assigning it
    at the selection point; re-ran rewrite and both compiles.
  - 1024: `compiled 1 / 1; failed: 0 in glsl_to_deko, 0 in uam`, 18,593-byte WDK1, read-back OK
  - 2048: `compiled 1 / 1; failed: 0 in glsl_to_deko, 0 in uam`, 22,945-byte WDK1, read-back OK
- Native pinned-toolchain NRO rebuilt with the Picture tab option:
  `built build\switch-dk\wwhd.nro` (65,284,784 bytes, 2026-12-22 20:00:45; build exit 0). One
  intermediate build caught a namespace error in the new backend wrapper
  (`invalidate_shader_variants` needed `gfxdk::`); fixed and rebuilt.

Console verification carried out later (2026-12-22; details in section 6):

- The initial option build was deployed and diagnosed; the missing cascade-1 regression was
  traced to the `uf_remappedPS[1].x` slot-order assumption and fixed as described in section 6.
- The final clean NRO was rebuilt and deployed, booted into gameplay, logged
  `[shadow-filter] ... crossfade 10%`, `[shadow-crop]` resize lines only on camera/band changes,
  and reported `0 failed` shaders. All temporary probe code/debug commands were removed before
  the final build; `kTransVersion` is 23.

Remaining open items:

- Visually confirm rock/bush/far-actor seams, near sharpness, no ghost double edges in the 10%
  crossfade band, no shadow edge clipping at the 1.06 crop margin, TV + GamePad surfaces
  (agents must not take screenshots; player confirmation or logs/counters only).
- A/B remaining deferred items: caster-bias world-space normalization (measure edge offsets
  first; do not guess scale) and dither normalization (measure `mNoiseWidth`/`uf[19].x` first);
  60 fps split/cull mismatch `WWHD_INTERP_SHADOW_SPLIT=0` test.
- Performance is not measured: `perf_test.py` on console with stock clocks/384 MHz profile
  needed for the extra banded shadow samples and tight-crop changes.

## 6. Console diagnosis: why cascade 1 disappeared with the option on (2026-12-22)

**Symptom.** With **Consistent shadow detail** on, cascade 0 (near) ended at a hard line and the
middle band had no shadow at all. With the option off the same camera/scene rendered the middle
shadows (a controlled A/B in Outset village on the same frame/camera showed the middle layer's
shadowed samples dropping from 42/45 to 12/43 when the option was turned on; near and far layers
were essentially unchanged). The aperture/camera and the tight-crop projection were not the cause:
the option's only shader difference at that point was the crossfade.

**Root cause.** The mask selects cascades by counting three depth comparisons:

```
(-R2i.z > uf_remappedPS[1].x) + (-R2i.z > uf_remappedPS[2].x) + (-R2i.z > uf_remappedPS[3].x)
```

and `R3i.z = roundEven(count)` is the sampled array layer. The three values written into
`uf[1..3].x` are the three cascade distances (`mSurface.mpDistances[1..3]` = middle, far, depth),
but the mask only uses their **count**, so it never cared which slot held which distance. The
crossfade code assumed `uf_remappedPS[1].x` was the near/middle split. In the tested village layout
(`splits = [30, 420, 1395.1, 14000]`, camera near 3, far 400000), the actual `uf[1].x` was the
**far split ~1395**, not the middle split 420. The probe confirmed this from the computed weight:
layer-1 pixels at depth ~1341 gave `wwhdW ~0.24`, and depth ~1018 gave `wwhdW = 0`, matching a
crossfade centered at 1395 with half-band 139.5; they would have been deep inside the middle band
and `wwhdW = 1` with the correct centre 420.

With the wrong centre, almost the entire layer-1 band (depths 420..~1260) evaluated `wwhdW = 0`.
The crossfade condition `layer == 1 && wwhdW < 1.0` therefore fired, and
`blend = 1 - wwhdW` was **1.0**: every middle-band pixel was replaced by the alternate near-cascade
lookup `wwhdProj0`/layer 0. Near pixels stayed intact (layer 0 requires `w > 0`, false while
`w = 0`), and layers 2/3 never took the branch, so only cascade 1 appeared to be "not rendered".
The hard line was the real cascade-0/fake-near handoff.

**Fix.** Read all three thresholds and take the smallest as the first (near/middle) split:

```
float wwhdT1 = intBitsToFloat(uf_remappedPS[1].x);
float wwhdT2 = intBitsToFloat(uf_remappedPS[2].x);
float wwhdT3 = intBitsToFloat(uf_remappedPS[3].x);
float wwhdT = min(wwhdT1, min(wwhdT2, wwhdT3));
```

`wwhdHalf = max(2.0, 0.10 * wwhdT)` remains the half-band. The primary lookups in the crossfade
shader are generated with the same inline register expressions as the filter-only shader, and
the host test asserts the min-threshold extraction and fail-closed shapes. The final clean build
removed all temporary probe instrumentation/debug commands and uses `kTransVersion = 23`.

**Future diagnostic traps (learned the hard way).**

- **Do not read the mask's R/A channels as reliable debug carriers** in that readback target: later
  light-buffer/blur/composite passes can overwrite them. G (shadow) and B (normal softness, used
  here for layer/weight encoding) survived. The final diagnosis needed a valid OFF variant too;
  an undeclared debug variable in the OFF branch makes its translation fail silently and sends
  the probe to a stale surface.
- **Never assume a uniform slot order** for the cascade splits. The mask's count is order-independent;
  crossfade code must extract by value (`min` = near/middle split, not `[1].x`).
- **Isolate the option's two effects**: the tight crop is in `hook_027C8270` (mode 2 only) and the
  crossfade is in the mask shader (`shaders_dk.cpp` / `area_sample.h`). Running with
  `WWHD_SHADOW_STABLE=0` switches cascades 1/2 to retail fit (mode 0), which disables the tight-crop
  branch and lets the shader A/B be tested independently. The village A/B with option off had the
  same depth/mask coverage and isolated the crossfade.
- The probe work also confirmed the pre-existing baseline is not the culprit for this symptom:
  with the filter-only shader (crossfade off) middle shadows render in both mode 0 and mode 2.

## 7. Follow-up: caster-bias normalization (wall shadow size / bush self-shadow)

After the crossfade split fix was deployed, the reported remaining close-range pop was on walls
and bushes: as the player approaches, a wall patch becomes shadowed and a bush becomes much more
self-shadowed inside. That is the normalized-depth caster polygon offset, not the crossfade:
the game applies one polygon offset (`setShadowDepthBias(3)`, `setShadowDepthSlope(80)`, deko
registers `units=80`, `slope=3`) to all cascades. Its constant term's world-space shift scales
with the cascade's light-space depth span (`1/|cp[10]|`), and the slope term with projected
texel size (`1/sqrt(|cp[0]*cp[5]|)`). The middle map's values are several times the near map's
(measured in the village/Outset layout: near/middle ratios about 0.29 for units and 0.2-0.26
for slope), so middle casters are pushed several times farther from the light and middle
self-shadowing is suppressed while the fine near cascade resolves it.

**Fix under the same Consistent shadow detail option:**

- `runtime/src/gfx/shadow_bias.h` holds atomic per-slice `{units, slope}` scales (the shadow-pass
  hook runs on the game thread and deko draw recording on the GX2 render thread, so thread-local
  would not cross; atomics do).
- `interp_fx.cpp` `update_shadow_bias_scales` runs at the start of `hook_02736C10`
  (`drawShadowPass`), reads slices 0/1 `mCroppedProjection` diagonals from `mpViews` (context
  `+0x284`, entries `0,5,10`), and sets slice 1 to the near/middle world-space ratios (clamped
  0.02..4). Option off resets the scales to 1.
- `deko/draw.cpp` multiplies the polygon-offset `units` and `slope` by that scale only when the
  current render target is a shadow map (`is_shadow_target(depth)`), keyed by `depthSlice`.
  Only slice 1 (middle) is scaled; slice 0 (near reference) and slice 2 (far) stay the game's.
  A one-time log `[shadow-bias] applied to shadow slice 1: scale units ..., slope ... -> units ...,
  slope ...` confirms the handoff (the last deployed build logged `scale units 0.301, slope
  0.265 -> units 24.087, slope 0.794`; the original is `units 80, slope 3`).
- Host `area_sample: ok` and `shadow_crop: ok` still pass; the NRO was rebuilt and deployed to
  the console (startup/gameplay log clean, 0 failed shaders). Visual confirmation of the
  wall/bush self-shadow consistency is still a player check; if middle acne/peter-panning
  appears, calibrate the target ratio between near and middle rather than reverting the option.

## 8. Follow-up: missing shadow line on slopes at the near/middle split (2026-12-23)

**Symptom:** under certain camera angles, on slopes, a blurred line of missing shadow appeared
along the near/middle split; moving the camera up/down made it disappear.

**Cause:** in the crossfade band, the alternate cascade's receiver projection can fall outside that
cascade's valid crop rectangle or light-space depth range (especially the tighter near rectangle
for a middle-side pixel, or the middle slice's near plane for a near-side pixel). `wwhdShadowProject`
previously clamped z, and the shadow sampler's border returns the lit compare result, so blending
that out-of-range lit sample with a real dark shadow diluted the shadow into a light strip along
the split. The shape/depth of that strip changes with light/camera angle, matching the
angle-dependent line.

**Fix:** `wwhdShadowProject` now returns raw `(u, v, z, w)`; the alternate lookup computes
`wwhdAltIn = (w>0 && u,v,z all in [0,1]) ? 1 : 0`, clamps its sample coordinates for safe
addressing, and multiplies the crossfade blend by `wwhdAltIn`. Out-of-range alternate projections
keep the primary cascade instead of sampling border-lit; in-range cases still crossfade. The host
mask test and NRO build pass; `kTransVersion` 26 forces fresh mask translation. Deployed to the
console on 2026-12-23 (`[shadow-filter] ... crossfade 10%, 26725 bytes`, 0 failed shaders).
