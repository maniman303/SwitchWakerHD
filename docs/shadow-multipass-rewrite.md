# Sun-shadow multipass rewrite: ideas, plan, and review

Status: **plan only — the multipass rewrite is not implemented.** This document records the proposed
architecture before any implementation, so the design can be reviewed first. (The Shadow filtering
option and its dead code have since been removed from the tree.)

Related background:
[shadow-distance-plan.md](shadow-distance-plan.md),
[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md),
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md).

## 1. Goal

- Remove the **Shadow filtering** option and all of its UI/settings/debug plumbing. The game's own
  sun-shadow lookup remains the only behavior.
- Revert/remove the previous shadow-filtering machinery that becomes dead once that option is gone
  (shader filtering levels/rewrites, shadow-fit companion, its dev command/UI, tests/docs that only
  describe the removed option), rather than keeping unused code around.
- Rewrite **Continuous** and **Continuous+** sun shadows structurally: the single merged middle
  world pass is split into **three extra world+actor passes** alongside the game's far actor-only
  pass, so each cascade's shadow crop and world texel size stay small.
- Keep **Default** and **Detailed** working; keep the 30 fps target at 1280x720, stock clocks and the
  fixed handheld GPU profile (384 MHz).
- Do not implement anything in code before this plan is reviewed; no screenshots for diagnosis.

## 2. Source findings

The game's shadow engine is structurally three-cascade today:

- `agl::CascadeShadow` (aliased at `hdLayerShadow_c + 0x610`):
  - cascade count `+0x254`;
  - split array pointer (`mpDistances`) `+0x264`;
  - capacity `+0x2BC`;
  - `mpViews` pointer `+0x2C0`, an array of `ShadowContext` entries of stride `0x5B4`.
- `initializeUnits` (`027984FC`) allocates the requested number of view/unit entries and
  `requestedCount + 1` split floats.
- `initializeLayerShadow` (`02736390`) creates the shadow surface with `pass.mPass = 3` and
  initializes cascade buffers `0..2`; its generated loop initializes only three buffers.
- `drawShadowPass` (`02736C10`) fills `mpDistances[0..count)` from the stage range values and stores
  the depth at `mpDistances[count]`; its loops over views/matrices/distances are built for three.
- `drawShadowCascade` (`02737D54`) always draws models; world/extra/opaque/translucent/effect/last
  lists draw for `index < 2 || sLayerShadowDrawExtraCascades` (`GD(0x101F89DC)`).
- `ShadowPrePass::updateUniforms` (`0278FF3C`) writes the sun-mask uniform block:
  - field 4: `convertedView` (4x4)
  - field 6: `combined[3]` (12 vec4, three 4x4 matrices)
  - field 7: three split thresholds (`mpDistances[1..3]`)
  - fields 11/12/13: far fade start/end/inverse
  - the mask shader sees matrix slots as `uf_remappedPS[6..17]` and thresholds as
    `uf_remappedPS[1..3].x`.
- The mask shader counts how many thresholds the receiver exceeds (`R0i.w`), uses
  `roundEven(R0i.w)` as its shadow-array layer, and selects one of three matrix blocks.
- The environment (`hdShadowEnvironmentParameters_l`, global at shadow light `+0xC40`) retains a
  three-matrix/4-distance layout for materials/shared fade uploads; the mask's matrices come from
  the `ShadowPrePass` buffer above.

## 3. Proposed four-cascade layout

### 3.1 Cascade bands and splits

Use four cascades for Continuous / Continuous+:

- Cascades `0, 1, 2`: world + actors + effects, splitting the merged world band `[near, b3]`.
- Cascade `3`: the game's far actor-only pass (`[b3, depthOut]`, models only).

Split math (`shadow_distance.h`), producing five floats `[near, b1, b2, b3, depthOut]`:

- Continuous: `b3 = original far`, `depthOut = original depth`.
- Continuous+: `b3 = original far + (middle - near)`; keep the actor band length so
  `depthOut = b3 + (original depth - original far)`.
- `b1, b2` split `[near, b3]` with the standard practical PSSM split (50% logarithmic, 50% linear;
  Zhang, Sun & Nyman, GPU Gems 3 ch. 10), with linear fallback on non-finite/order-invalid values.
- Detailed and Default keep the existing 3-cascade behavior (Detailed's 3.5x near pass stays).

### 3.2 Extending the guest engine to four cascades

Rather than a host-only overlay, extend the guest engine through narrow hooks:

1. `hook_02736390` (initializeLayerShadow): set `layer->mCascadeCount = 4` before original init;
   after original, initialize the fourth cascade buffer (`layer + 0x15A0 + 3*0xC`) through
   `initializeShadowBuffer` (`027FD838`) with `(buffer, 1, heap)`, because the original loop only
   initializes three.
2. `hook_027984FC` (initializeUnits): set the pass count word in the pass argument to 4 before
   original, so four views/units and five split floats are allocated.
3. `hook_02736C10` (drawShadowPass): set layer/surface cascade count to the layout count
   (4 for Continuous/Continuous+, 3 otherwise) before original.
4. `hook_027987BC` (updateShadowSurface / updateCascadeRanges): in split modes force count 4, put
   all four views in projection mode 2, record all four view contexts as managed crops, and apply the
   five-float split transform to `mpDistances`.
5. `hook_02737D54` (drawShadowCascade): temporarily set `GD(0x101F89DC)` for index 2 only, so
   cascades 0/1/2 draw world+actor lists and cascade 3 remains models-only.
6. `hook_027C8270` (configureProjection): for managed four-cascade views only, use the fitted
   footprint crop (`shadow_fit_crop_side`) and host-texel grid snap; leave Default/Detailed on the
   game's original path.

### 3.3 Mask uniform repack and shader rewrite

- In `hook_0278FF3C`, after the original uniform update, repack the mask's field 6 (12 vec4) as four
  affine 3x4 matrices (rows 0..2 of each cascade; constant fourth row `[0,0,0,1]` restored in the
  shader):
  - cascades 0..2 come from the existing combined matrices (`transform * convertedView`);
  - cascade 3 comes from `mpViews[3].mShadowMatrix * convertedView`;
  - self-check `A*V` vs `V*A` against the original combined matrix 0 once and log; choose the
    matching order.
- Patch mask fade fields 11/12/13 from the shared transformed environment fade, so the far fade
  follows the same layout (verify pass ordering on console).
- Rewrite the mask shader for the split variant only:
  - replace the original three cascade-selection blocks with four explicit branches over
    `intBitsToFloat(R0i.w)` (`0..3`);
  - each branch reads that cascade's three rows at `uf_remappedPS[6+3c .. 8+3c]` and sets the affine
    fourth row (`R0i.z = 1.0`);
  - keep receiver reconstruction, normal offset, dither, lookup, fade, channels, and the layer index
    `roundEven(R0i.w)` unchanged (three thresholds encode four layers 0..3).
- Key the split mask variant separately in `shaders_dk.cpp` and invalidate shader variants when
  `set_shadow_distance` changes. Default/Detailed use the unmodified mask source.

### 3.4 Shadow map allocation/clearing

- `is_shadow_map` must accept up to four layers (`slices <= 4`); the four-cascade layout naturally
  allocates a four-layer guest array when the pass count is 4.
- Remove the old Continuous cascade-0 clear skip if present in a future baseline; all four layers are
  rendered and read in the new layout.
- Keep map-scale factors initially: Continuous 3.5x, Continuous+ 4.5x, Detailed 4x, Default 1x.

## 4. Filtering-option removal and dead-code cleanup

As part of keeping filtering options removed altogether:

- Remove the Picture-tab Shadow filtering selector and all localized strings.
- Remove `switchShadowFiltering` settings loading and the debug `shadowfilter` command.
- Remove the filtering-gated Shadow fit companion (Dev-tab row, `shadowfit` command, and underlying
  option) since it only applied while Shadow filtering was on; keep the tight crop hold that
  Continuous and Continuous+ use unconditionally for their merged world cascade.
- Remove the now-dead filtering implementation rather than leaving inactive code: renderer
  `shadow_filtering`/`set_shadow_filtering` API, filtering shader key/rewrite branches and levels,
  the filtering gate on shadow fit, and tests that only cover the removed filter option.
- Preserve unrelated shadow options: Shadow maps scale and Shadow details remain, and the game's own
  shadow path stays the baseline.

## 5. Review questions / risks to settle before implementation

1. **Matrix order**: verify `A*V` vs `V*A` and row-major layout on the first console run; the packed
   three-row assumption depends on the fourth matrix row being constant `(0,0,0,1)`.
2. **Buffer 3 initialization**: ensure `guest_call(027FD838)` after original init is safe in the
   initialization context and that `mBuffers[3]` matches `mBuffers[0..2]`.
3. **Mask mapped-uniform order**: confirm the shader's `uf_remappedPS[6..17]` correspond to the raw
   field-6 slots in ascending order (and threshold slots to field 7); add a one-time mapping log if
   needed.
4. **Pass ordering / fade fields**: determine whether `hook_027FB678` transforms the environment
   fades before `hook_0278FF3C` runs each frame; otherwise compute the fade transform directly in the
   mask hook.
5. **Environment arrays**: the environment's `mMatrices[3]`/`mDistances[4]` layout is consumed
   outside the mask path; decide whether any material/effect relies on it before deciding whether to
   extend it for a fourth cascade.
6. **Performance**: four shadow passes (three world/actor + far actor) increase caster draws; verify
   30 fps at 1280x720 at stock clocks/GPU profile and confirm the small crop footprints offset the
   extra pass cost.
7. **Dead-code scope**: list exactly which previous commits/files are removed in the cleanup to avoid
   accidentally deleting unrelated shadow-distance features (Default/Continuous/Detailed remain).

## 6. Verification plan (after review/implementation)

- Host tests for split/fade math (five-value layout, Continuous/Continuous+ PSSM values, Detailed
  unchanged), mask rewrite shape, and shadow-fit cleanup.
- Console logs: 4-layer shadow map allocation, split/fade log lines, `[shadow-multipass]` product
  self-check, mask rewrite log, absence of removed filter/moment diagnostics.
- Player visual check (no screenshots from agents): small stable shadow edges, far actor pass
  present, no large waving edges; no regressions in Default/Detailed.
- Performance check at 30 fps / 1280x720 with the standard perf test procedure.
