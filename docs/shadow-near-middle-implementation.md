# Near/middle detail unification: implementation record

Status: **implemented and console-verified (2026-12-22/23; updated 2026-12-28)**. Both parts
behind Picture **Consistent shadow detail**. First console report ("option on renders no
cascade 1") exposed crossfade split-lookup bug; root cause/diagnosis/fix in §6. Analysis:
[shadow-near-middle-detail.md](shadow-near-middle-detail.md). Later stability/filter/receiver
work: [shadow-system.md](shadow-system.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).

## 1. Goal/constraints

Make Default near/middle handoff continuous and less different in detail on all receivers
(rocks, bushes, terrain, actors) without new shadow pass, higher map resolution, or restoring
removed player options. Keep Default three-cascade layout, game splits/fades, built-in filter
and existing stability fixes. No edits to `decomp/`/mods; runtime only. Console offline at time:
host tests, offline rewrite/DKSH compile, native NRO build carry change. No screenshots.
Fresh-install/player defaults unchanged.

## 2. Initial plan vs reviewed decisions

Initial Phase 1 same-pass plan: **A** tight crop + hold for mode-2 middle/actor; **B** per-cascade
caster bias normalization; **C** per-cascade dither/softness normalization; **D** mask crossfade
near/middle. Review corrections:

- **A accepted, scope tightened:** do **not** switch middle to mode 1 (no origin quantize; cull
  risk); mode-2 tight side + hold keeps host origin snap. Apply only where hook exists
  (`mode==2 && mCropEnabled`, cascades1/2; cascade0 mode1 untouched). State per `ShadowContext`
  TV/GamePad/cascade under lock (paint + cull job `027C93A8` both drive configure). Use
  `interp::logic_steps()` ladder/window; never below need; restore game `mDiameter`; weak
  `f_027C8270_orig`; no UI/settings; diagnostics `B` need/used + `[shadow-crop]`. Files renamed
  to neutral `shadow_crop.h`/test. Later replaced/extended by full-slice 3D-diameter stable crop
  (see stability-ideas doc).
- **B rejected for offline pass, deferred:** full spec under-derived; D16 quantization/Maxwell
  offset unknown; direction not safe to guess offline (middle down risks acne; near up risks
  peter-panning); deko scaling needs per-cascade index handoff. Later implemented under
  consistent detail + stability (see §7 and system doc).
- **C deferred:** `mNoiseWidth` unmeasured; scaling dither without value could remove penumbra/
  change look; crossfade should reuse same dither offsets. Later measured **0** => inert.
- **D accepted with shader-correctness fixes:** first idea called filter inside divergent branch
  and derivatives inside branch (undefined on GLSL). Corrected: split filter helper into
  `wwhdShadowKernel(t,p,dUvX,dUvY)` + `wwhdShadowWide(t,p,baseUv)` wrapper + `wwhdShadowWideD`
  explicit derivative entry; capture receiver position `wwhdShadowP =
  vec4(intBitsToFloat(R0i.x/y/z),1)` before matrix-selection predicate; project both cascade0
  rows `uf[6..9]` and cascade1 rows `uf[10..13]` unconditionally at texture-call site; compute
  both `dFdx/dFdy` unconditionally in main; capture original compare UVs `wwhd_q1/q2` before
  overwrite; compute primary filtered 0.8/0.2 mix; layer = `roundEven(intBitsToFloat(R3i.z))`,
  depth `-intBitsToFloat(R2i.z)`, first split `min(uf[1..3].x)`, half-band
  `max(2.0, 0.10*t)` smoothstep; sample alternate layer with same normalized-UV dither offsets
  via `wwhdShadowWideD`; blend primary layer0 `mix(near,mid,w)`, layer1 `mix(mid,near,1-w)` =
  `mix(near,mid,w)`; write final value to both `R3i.x`/`R0i.x` preserving game tail
  `0.8*R3i.x+0.2*R0i.x+farFade`; fail closed on exact mask shape (sampler decl, base UV,
  normal-offset or `PV0ix=0`, exactly two texture calls, assignment statement shapes, marker
  predicate; no partial mutation); scope near/middle split only (cascade2/far fade game's
  path); keep far fade/normal softness outputs; bump `kTransVersion`, log filter+crossfade,
  offline DKSH compile before finish. `kShadowCrossfadeBand=0.10f`.

False assumptions caught: derivatives can't be inside per-pixel branch where crossfade band
fires; `uf[1..3].x` thresholds order not fixed (count only; min = first split; using `[1].x`
caused console bug §6); dither offsets can't be reconstructed after `R3i.x` overwritten (capture
q1/q2); layer at compare calls is `R3i.z` not `R0i.w`; bias/dither deferred; tight crop mode1
for middle deferred; crossfade not filter-level option (default crossfade_fraction 0 keeps
old signature/tests).

## 3. Final approved scope

1. `gfx/shadow_crop.h` pure tight-side + ladder/peak/deadband + tests/CMake target.
2. `interp_fx.cpp` `hook_027C8270` mode-2 tight side + hold per context, restore game diameter,
   trace `need/used`, `[shadow-crop]`.
3. `gfx/area_sample.h` filter kernel/wrappers refactor + near/middle crossfade rewrite
   fail-closed; `kShadowCrossfadeBand=0.10f`.
4. `deko/shaders_dk.cpp` pass crossfade fraction, update log, bump `kTransVersion`.
5. `area_sample_test.cpp` filter assertions + crossfade shape/fail-closed tests.
6. UI/settings follow-up: tight crop/hold + crossfade behind **Consistent shadow detail**
   (`switchShadowUniform`, default on; six-language help; `gfxsw::shadow_uniform()`/
   `set_shadow_uniform()`), `invalidate_shader_variants()` on toggle, mask variant key includes
   state. Old options not returned; no hook-list changes/retranslation at that point.

## 4. Verification (offline part)

1. Zig host tests `area_sample_test`, `shadow_crop_test` (C++20 `-D_USE_MATH_DEFINES
   -UNDEBUG`).
2. Rewritten real mask (`build/mask_gl/239a8daca05e5fd9_ps.glsl`) at 1024/2048; one-source WGS1
   through pinned `dksh_cache.exe build`: `failed: 0 in glsl_to_deko, 0 in uam`.
3. Rebuild NRO pinned native toolchain; report last line/exit code.
4. No console deploy offline then; unverified items: visual strength 10% crossfade, tight-crop
   margin/ladder hardware, GPU cost extra banded samples, deferred bias/dither calibration.

## 5. Implementation and build record

Implemented 2026-12-22: `shadow_crop.h` tight side/ladder/window-peak/12-step deadband
`shadow_crop_apply`; test/CMake; `hook_027C8270` mode-2 tight+hold, game diameter restored after
call, `B` real game/need/used, `[shadow-crop]`, diameter restore guard whenever modified side
written (incl tight==game with held side); `area_sample.h` filter kernel split
`wwhdShadowKernel`/`wwhdShadowWide`/`wwhdShadowWideD`, crossfade rewrite with
`wwhdShadowProject`, unconditional dual projection/derivatives, smoothstep
`max(2.0,0.10*split1)`, same dither offsets, mixed result both compare slots, fail-closed;
`kShadowCrossfadeBand=0.10f`; `shaders_dk.cpp` `kTransVersion` 12->13 (probe builds 14..22; final
shipping fix **23** so stale probe shaders not reused), logs `crossfade 10%`;
`area_sample_test.cpp` updated + crossfade tests. Picture option **Consistent shadow detail**:
`renderer` atomic `render::shadow_uniform()` default true; `switch_renderer.h`/
`deko/backend.cpp` `gfxsw` get/set logs + `invalidate_shader_variants()`; settings key
`switchShadowUniform` `"1"` default/`"0"` off (`apply_at_start`); overlay Picture checkbox; UI
text six languages; `perf_test.py` `LOAD_SETTINGS` records key. `hook_027C8270` and mask
rewrite/key gated by uniform; off restores game live mode-2 side + filter-only mask (no
crossfade); host origin snap, far stability, built-in filter, split/fade interp stay.

Checks (all passed; console offline): host tests `area_sample: ok`, `shadow_crop: ok`. Real mask
1024: 24862 bytes hash `12ca7e1941243822`; 2048: 24864 bytes hash `cc610bb58a0a755e`; inspected
generated shader (`wwhdShadowP` main scope; both projections/derivatives unconditional; alt
calls in band; both compare slots set). Offline DKSH first attempt caught scoping bug (`wwhdShadowP`
declared inside normal-offset/matrix block invisible at texture calls) fixed by main-scope
declaration+assignment; 1024 compile 0 failed 18593-byte WDK1 read-back OK; 2048 compile 0
failed 22945-byte WDK1 read-back OK. NRO rebuilt `built build\switch-dk\wwhd.nro`
(65,284,784 bytes, exit 0); intermediate namespace error `invalidate_shader_variants` needed
`gfxdk::` fixed/rebuilt. Console later: initial option build missing cascade1 traced to slot
order §6 fixed; final clean NRO deployed, gameplay logs `[shadow-filter] ... crossfade 10%`,
`[shadow-crop]` only on camera/band changes, `0 failed`; probe/debug removed; `kTransVersion=23`.

Remaining open at time: visual confirm rock/bush/far-actor seams, near sharpness, no ghost
double edges in 10% band, no clipping at 1.06 margin, TV+GamePad; A/B deferred bias/dither
(later done/closed) and 60fps split/cull mismatch `WWHD_INTERP_SHADOW_SPLIT=0`; perf
`perf_test.py` stock clocks for extra banded samples/tight crop.

## 6. Console diagnosis: why cascade 1 disappeared with option on (2026-12-22)

**Symptom:** option on: cascade0 ended hard line and middle band had no shadow; option off same
camera rendered middle shadows (controlled Outset village same frame/camera: middle layer
shadowed samples 42/45 -> 12/43 with option on; near/far essentially unchanged). Aperture/
camera/tight-crop projection not cause; only shader difference then crossfade.

**Root cause:** mask selects cascades by counting comparisons
`(-R2i.z > uf[1].x)+(-R2i.z > uf[2].x)+(-R2i.z > uf[3].x)`; `R3i.z = roundEven(count)` layer.
Values are distances `mpDistances[1..3]` = middle, far, depth but mask only uses count, never
slot order. Crossfade assumed `uf[1].x` near/middle split. Tested village layout splits
`[30,420,1395.1,14000]` (camera near3/far400000): actual `uf[1].x` was **far split ~1395**,
not middle 420. Probe confirmed from computed weight: layer1 depth ~1341 gave `wwhdW~0.24`;
depth ~1018 gave 0, matching band centered 1395 half-band 139.5; correct center 420 deep inside
middle would give `wwhdW=1`. With wrong center almost entire layer1 (420..~1260) got
`wwhdW=0`; condition `layer==1 && wwhdW<1.0` fired, `blend=1-wwhdW=1.0`, every middle-band pixel
replaced by alternate near cascade lookup `wwhdProj0`/layer0. Near pixels intact (layer0 needs
w>0 false at w=0); layers2/3 never branch, so only cascade1 appeared not rendered; hard line was
real cascade0/fake-near handoff.

**Fix:** read all three thresholds, take smallest first split:
`wwhdT=min(uf[1].x,min(uf[2].x,uf[3].x))`; `wwhdHalf=max(2.0,0.10*wwhdT)`. Primary lookups
generated with same inline register expressions as filter-only shader; host test asserts
min-extraction and fail-closed shapes. Final clean build removed probe/debug; `kTransVersion=23`.

**Future diagnostic traps:** do not read mask R/A as reliable debug carriers in readback
(later light-buffer/blur/composite overwrite); G shadow and B normal softness (used for
layer/weight) survived; final diagnosis needed valid OFF variant too (undeclared debug var in
OFF branch makes translation fail silently -> stale surface). Never assume uniform slot order for
splits: mask count order-independent; extract by value (`min` first split). Isolate option's
two effects: tight crop in `027C8270` mode2; crossfade in mask shader
(`shaders_dk.cpp`/`area_sample.h`); `WWHD_SHADOW_STABLE=0` switches cascades1/2 retail fit mode0,
disables tight-crop branch, lets shader A/B isolate; village A/B off same depth/mask coverage
isolated crossfade. Pre-existing baseline not culprit: filter-only shader (crossfade off) middle
shadows render in mode0 and mode2.

## 7. Follow-up: caster-bias normalization (wall shadow size / bush self-shadow)

After crossfade fix deployed, remaining close-range pop on walls/bushes: approaching, wall patch
becomes shadowed and bush much more self-shadowed. Cause normalized-depth caster polygon offset,
not crossfade: one offset (`setShadowDepthBias(3)`, `setShadowDepthSlope(80)`; deko registers
units=80, slope=3) all cascades. Constant term world shift ∝ light-space depth span
(`1/|cp[10]|`), slope term ∝ projected texel size (`1/sqrt(|cp[0]*cp[5]|)`). Middle values several
times near's (village/Outset measured near/middle ratios ~0.29 units, 0.2-0.26 slope), so middle
casters pushed several times farther from light and self-shadow suppressed while fine near
resolves it.

**Fix under same option:** `shadow_bias.h` per-slice atomic `{units,slope}` scales (game thread
hook vs deko render thread => atomics, thread-local wouldn't cross); `update_shadow_bias_scales`
start of `hook_02736C10`, reads slices0/1 `mCroppedProjection` diagonals from `mpViews`
(`+0x284` entries0,5,10), sets slice1 to near/middle world ratios clamped 0.02..4; option off
resets scales 1; `deko/draw.cpp` multiplies polygon offset units/slope only when current target
is shadow map (`is_shadow_target(depth)`), keyed depthSlice; only slice1 originally scaled
(later far slice2 too under consistent detail, fixed constant reference under stability; see
system doc). One-time log `[shadow-bias] applied to shadow slice 1: scale units ... -> units ...`
(original units80/slope3). Host tests pass; NRO built/deployed clean 0 failed; visual check
pending at time; if middle acne/peter-panning appears calibrate ratio not revert.

## 8. Follow-up: missing shadow line on slopes at near/middle split (2026-12-23)

**Symptom:** certain camera angles, on slopes, blurred line of missing shadow along near/middle
split; moving camera up/down made disappear.

**Cause:** in crossfade band, alternate cascade receiver projection can fall outside valid crop
rectangle or light-space depth range (tighter near rect for middle-side pixel, or middle slice
near plane for near-side pixel). `wwhdShadowProject` previously clamped z; shadow sampler border
returns lit compare result; blending out-of-range lit sample with real dark shadow diluted shadow
into light strip along split; strip shape/depth changed with light/camera angle.

**Fix:** `wwhdShadowProject` returns raw `(u,v,z,w)`; alternate lookup computes `wwhdAltIn =
(w>0 && u,v,z all [0,1]) ? 1 : 0`, clamps sample coords for safe addressing, multiplies
crossfade blend by `wwhdAltIn`; out-of-range alternate keeps primary instead of border lit;
in-range still crossfades. Host mask test/NRO build pass; `kTransVersion` 26 forces fresh mask
translation; deployed 2026-12-23 (`[shadow-filter] ... crossfade 10%, 26725 bytes`, 0 failed).
