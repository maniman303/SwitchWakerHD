# Sun-shadow multipass rewrite: ideas, plan, review (historical)

Status: **historical / superseded (2026-12-22; updated 2026-12-28)**. Four-cascade
Continuous/Continuous+ implementation and Shadow filtering/Shadow details options it introduced
were removed. Current system Default-only plus Shadow maps; see
[shadow-system.md](shadow-system.md). Related history:
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) (merges former
shadow-distance-plan), [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md)
(merges former middle-pass-plan), [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md).

## 1. Goal (historical)

- Remove Shadow filtering option/UI/settings/debug; keep game lookup shape, one fixed built-in
  footprint-aware filter every mode (no player option) so far/grazing pixels don't undersample
  map/boil moving casters.
- Rewrite Continuous/Continuous+ structurally: split single merged middle world pass into three
  extra world+actor passes alongside game far actor-only pass, so each cascade crop/world texel
  size small.
- Keep Default/Detailed working; 30fps at1280x720 stock clocks fixed handheld GPU384MHz.

## 2. Source findings

Engine structurally three-cascade: `agl::CascadeShadow` (aliased `hdLayerShadow_c+0x610`): cascade
count `+0x254`, split array pointer `mpDistances +0x264`, capacity `+0x2BC`, `mpViews +0x2C0`
array `ShadowContext` stride `0x5B4`. `initializeUnits` (`027984FC`) allocates requested view/unit
entries + requestedCount+1 split floats. `initializeLayerShadow` (`02736390`) creates shadow
surface pass.mPass3 initializes cascade buffers0..2 (generated loop only three). `drawShadowPass`
(`02736C10`) fills `mpDistances[0..count)` from stage ranges stores depth at `mpDistances[count]`;
loops built for three. `drawShadowCascade` (`02737D54`) always draws models; world/extra/opaque/
translucent/effect/last for `index<2 || sLayerShadowDrawExtraCascades` (`GD(0x101F89DC)`).
`ShadowPrePass::updateUniforms` (`0278FF3C`) writes mask uniform block: field4 convertedView4x4;
field6 combined[3] 12 vec4 three4x4 matrices; field7 three split thresholds mpDistances[1..3];
fields11/12/13 far fade start/end/inverse; mask sees matrix slots `uf_remappedPS[6..17]`,
thresholds `uf[1..3].x`. Mask counts crossed thresholds `R0i.w`, uses `roundEven(R0i.w)` array
layer, selects one of three matrix blocks. Environment (`hdShadowEnvironmentParameters_l` global
shadow light `+0xC40`) retains three-matrix/4-distance layout for materials/shared fade uploads;
mask matrices come from ShadowPrePass buffer.

## 3. Proposed four-cascade layout

### 3.1 Bands/splits

Cascades0/1/2 world+actors+effects splitting merged world band `[near,b3]`; cascade3 game far
actor-only `[b3,depthOut]` models-only. Split math (`shadow_distance.h`) five floats `[near,b1,
b2,b3,depthOut]`: Continuous `b3=original far`, `depthOut=original depth`; Continuous+ `b3=
original far+(middle-near)`, actor band length kept `depthOut=b3+(original depth-original far)`;
`b1,b2` split `[near,b3]` into three equal-length world cascades (equal thirds put near/middle
handoff ~1160-1485 at normal camera vs practical PSSM ~650-820 at Link feet). Detailed/Default
keep existing three-cascade behavior (Detailed 3.5x near pass).

### 3.2 Extending guest engine to four cascades

Narrow hooks:
1. `hook_02736390` initializeLayerShadow set `layer->mCascadeCount=4` before orig; after orig
   initialize fourth cascade buffer (`layer+0x15A0+3*0xC`) via `initializeShadowBuffer`
   (`027FD838`) `(buffer,1,heap)` because orig loop only three.
2. `hook_027984FC` initializeUnits set pass count word in pass arg to4 before orig so four views/
   units + five split floats allocated.
3. `hook_02736C10` drawShadowPass set layer/surface cascade count layout count (4 merged modes,
   3 otherwise) before orig.
4. `hook_027987BC` updateShadowSurface/updateCascadeRanges in split modes force count4, all four
   views projection mode2, record all four view contexts managed crops, apply five-float split
   transform to `mpDistances`.
5. `hook_02737D54` drawShadowCascade temporarily set `GD(0x101F89DC)` for index2 only, cascades
   0/1/2 world+actor, cascade3 models-only.
6. `hook_027C8270` configureProjection managed four-cascade views only use fitted footprint crop
   (`shadow_fit_crop_side`) + host-texel grid snap; leave Default/Detailed original path.

### 3.3 Mask uniform repack/shader rewrite

`hook_0278FF3C` after orig uniform update repack mask field6 (12 vec4) as four affine3x4 matrices
(rows0..2 each cascade; constant fourth row `[0,0,0,1]` restored shader): cascades0..2 from
existing combined matrices (`transform*convertedView`); cascade3 `mpViews[3].mShadowMatrix*
convertedView`; self-check `A*V` vs `V*A` against original combined matrix0 once, log, choose
matching order. Leave mask fade fields11/12/13 game's ShadowPrePass writes (first pass patched from
transformed env fade but that fade ends world band far edge faded far actor cascade to lit; §5
implementation notes). Rewrite mask shader split variant only: replace three selection blocks with
four explicit branches over `intBitsToFloat(R0i.w)` 0..3; each reads cascade's three rows
`uf_remappedPS[6+3c..8+3c]`, affine fourth row `R0i.z=1.0`; keep receiver reconstruction/normal
offset/dither/lookup/fade/channels/layer index `roundEven(R0i.w)` (three thresholds encode four
layers). Key split variant separately in shaders_dk.cpp; invalidate shader variants when
set_shadow_distance changes; Default/Detailed unmodified mask.

### 3.4 Map allocation/clearing

`is_shadow_map` accept slices<=4; four-cascade layout naturally allocates four-layer guest array
pass count4. Remove old Continuous cascade0 clear skip if present future baseline; all four layers
rendered/read. Keep game1x map size Continuous/Continuous+ (1024 four layers ~8MB): narrow cascades
raise density at1x, scaling map up makes960x540 mask undersample leaves minification staircasing;
Detailed keeps4x; Default1x.

## 4. Filtering-option removal/dead-code cleanup

Remove Picture Shadow filtering selector/localized strings, switchShadowFiltering loading/debug
shadowfilter; filtering-gated Shadow fit companion (Dev row, shadowfit, underlying option only
applied filtering on; keep tight crop hold Continuous/Continuous+ use unconditionally world
cascades). Replacement option code gone; built-in footprint filter fixed helper in
`area_sample.h` (`rewrite_shadow_area`, `shadow_filter_config(map_pixels)`) applied every 2112-byte
sun mask variant deko (Default/Detailed, Continuous/Continuous+): 8 taps1x,12 taps2x/4x (2 minor
rows), adapts footprint dFdx/dFdy undithered shadow UV, pixels below2 host texels game single2x2
compare. Mask variant key includes shadow_map_pixels; changing Shadow maps/details invalidates
draw memos so baked texel width updates live.

## 5. Review questions/risks to settle before implementation (and outcomes)

1. **Matrix order:** `A*V` vs `V*A` on first console run; packed three-row assumes fourth row
   constant(0,0,0,1). Outcome self-check measured `A*V err ~1.5e-5` vs `V*A err ~3e5` -> A*V chosen;
   cascade3 row3 `(0,0,0,1)`.
2. **Buffer3 init:** ensure guest_call(027FD838) after original init safe init context and
   mBuffers[3] matches other three.
3. **Mask mapped-uniform order:** confirm uf[6..17] correspond raw field6 ascending and thresholds
   field7; one-time mapping log if needed.
4. **Pass ordering/fade fields:** determine whether hook027FB678 transforms env fades before
   hook0278FF3C each frame; otherwise compute fade transform directly in mask hook. Outcome: leave
   mask fade fields11..13 game's (material fade ending at world band far edge b3 would fade far
   actor cascade3 and far world band to lit losing far shadows; Default/Detailed same prepass fade
   keep far actor shadows).
5. **Environment arrays:** mMatrices[3]/mDistances[4] consumed outside mask path; decide materials/
   effects reliance before extending fourth.
6. **Performance:** four shadow passes (three world/actor + far actor) increase caster draws;
   verify30fps1280x720 stock clocks/GPU profile small crop footprints offset extra pass cost.
7. **Dead-code scope:** list exactly commits/files removed avoid deleting unrelated features
   (Default/Continuous/Detailed remain at time).

## 6. Verification plan then

Host tests split/fade math (five-value layout, Continuous/Continuous+ equal-band, Detailed
unchanged), mask rewrite shape, shadow-fit cleanup. Console logs 4-layer allocation, split/fade
lines, `[shadow-multipass]` product self-check, mask rewrite log, absence removed filter/moment
diagnostics. Player visual check no agent screenshots: small stable shadow edges, far actor pass
present, no large waving edges, no regressions Default/Detailed. Perf check30fps1280x720 standard
`perf_test.py`.

## 7. Implementation notes (2026-12-22)

- Split math `gfx/shadow_distance.h`: Continuous `[30,1161.7,2293.3,3425,14000]`, Continuous+
  `[30,1485,2940,4395,14970]` normal camera; Detailed/Default three-cascade.
- Four guest units/splits/buffers allocated once layer init (`02736390`,`027984FC`), active count
  per shadow pass (`02736C10`); `027987BC` all four views mode2 record held tight crop;
  `02737D54` world lists cascade2, cascade3 models-only.
- `0278FF3C` repacks 12 combined vec4 four affine3-row matrices; patched uniform buffer flushed
  again with `switchcache::defer_guest` after hook writes because original `flushNoSync` already
  ran.
- Mask variant keyed separately merged modes shaders_dk.cpp; changing Shadow details invalidates
  draw memos (`invalidate_shader_variants`) variant switches live.
- Four-cascade mask rewrite closes outer active-mask block as well as own cascade if/else chain
  (missing brace made uam reject shader `syntax error, unexpected end of file`).
- Console smoke test Default->Continuous+->Detailed->Default->Continuous live no crashes/failed
  shaders; Continuous+ map1024x1024 four layers, mask uam compile first use.
- Follow-up camera-angle staircasing close shadows: Continuous/Continuous+ map scales brought back
  to1x. At3.0x/3.5x narrow cascade shadow texels smaller than960x540 mask pixel footprint (3-4 host
  texels/mask pixel) bilinear PCF undersampled map left directional staircasing; at1x footprint
  under1 host texel and split cascades still beat Default density (Continuous+ 127MB3layers ->
  8MB4layers; Continuous77MB->8MB).
- Follow-up further passes still staircased1x: screen footprint far/grazing receivers incl moving
  thin casters grass exceeds shadow-map texel footprint every mode, single2x2 compare undersamples.
  `rewrite_shadow_area` fixed built-in footprint-aware overlapping-tap filter all mask variants/map
  widths no option: `shadow_filter_config(map_pixels)`8 tapsx2 rows1024,12x2 2x/4x, support follows
  pixel singular footprint; pixels under2 host texels game compare. Shadow-map width + merged-mode
  selection part mask key; changing invalidates draw memos. Far-cascade crop widening previous
  follow-up reverted because filter fixes undersampling without making far maps coarser.

Superseded later when all custom modes removed: current Default-only system in
[shadow-system.md](shadow-system.md).
