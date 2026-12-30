# Middle/far staircase motion fix: phased technical plan (senior-graphics reviewed)

Status: **proposal only (2026-12-30); no code changed.** All prior review notes have been
merged into this document and the standalone review files removed. Supporting analysis (combined Part I main + Part II independent):
[docs/shadow-middle-far-player-variable.md](shadow-middle-far-player-variable.md).

Observation: the staircasing moves **fluidly and proportionally with Link's movement — no
visible snapping**. Owner constraint: **simpler, and closer to the game without the
shadow-stability additions, is better**; the min-depth **Shadow LOD map was itself a stability
addition and is planned for complete removal**, not kept conditionally.

Goals: remove/freeze the *extra* camera-dependent motion at fixed world positions, keep the
30 fps / 1280×720 / stock-clock budget, introduce no regressions, and remove custom machinery
where the original game path suffices. Console unavailable: every stage is code + host tests +
logs/traces + player confirmation. No screenshots; no `decomp/`/submodule edits; no new
player-facing option; every A/B-testable option gets a Dev-tab switch behind "Show developer
options"; fresh-install defaults unchanged.

---

## 0. What the fluid motion means: mechanism vs repro activity

| Mechanism | Active at recorded repro (`smax ~1.2–2.2`)? | Notes |
|---|---|---|
| Screen-lattice resampling (640×360 mask over 1280×720 depth, moving phase over a hard world edge) | **Yes, continuous** | `docs/shadow-system.md:119-120`; mask primary stays 640×360 (`deko/surfaces.cpp:798-805`); `area_sample.h:722-728` documents the stale 960×540 comment but the fixed screen error field is real. Ordinary resampling of a world-fixed staircase still shimmers slightly; cannot be removed without view-dependent band-limiting. Target removes **extra** camera-dependence on top. |
| `wwhdReceiverBias` screen-Jacobian `gu/gv` noise (quad secants on non-planar/quantised receivers; grazing-angle singular Jacobian switching floor↔0.005 clamp) | **Yes, continuous** | `area_sample.h:1249-1256`; exact planar gradient is intrinsic to plane+light basis and screen cancels; only these secondary channels move. Test `biasconst` first. |
| Receiver normal/offset jitter (3×3 view-space depth differences, `20*(1-\|N·L\|)^9`) | Possibly | `area_sample.h:787-802`; previous `normaloff` ablation neutral at steep angles; gate plane-fit on `normaloff` evidence. Keep view space (no world transform available). |
| Screen-space mask blur/downsample chain world-width | **Yes, continuous** | Game 3-tap Gaussian + downsample levels blur in screen space; at grazing the world width of the kernel changes with distance/pitch, moving the visible contour. Bound it with existing `noblur` diag (`debug_switch.cpp:481-482`, `area_sample.h:827-834`); plan had listed `noblur` without a decision — Stage 0 must decide. |
| Split distances drift → middle/far seam sweep + crop `need` | Depends: **likely inactive on steady flat walk**, active on slopes/boom/doorway | `calculateShadowRanges`: `middle = clamp(2.5*|eye-target| - 4*heightAdj,300,1000)`, `far = middle + clamp(2.5*(middle-30),500,2500)`. Freeze only if trace shows drift. |
| LOD map 2×2 block parity flips (`smax > 4` only) | **No at repro** (LOD threshold is `smax > 4`, `area_sample.h:1374`) | Latent for grazing/far views; code-proven, never console-measured. Removing the LOD map eliminates it (and the map/fill/sampler) but Stage 1 alone is **not expected to change the recorded repro**. |
| Bias radius coupling (`biasRadius` grows with `smax/smin`) | **No at repro** | Middle/box5 floor is 2.0 (dominates `0.5·W(smax)` until `smax > 3.33`); far base 1.5 dominates until its blend; wide branch only. `area_sample.h:1330-1338`. |
| Derivative column clamp to `taps+1` | **No at repro** (`smax ≤ 2.2`, limit 9) | `area_sample.h:1309-1312`; active only extreme footprints. |
| Wide-kernel rotation / blend bands / LOD switch | **Mostly no at repro** (far blend threshold `boxLimit-0.5 ≈ 2.17` can just touch at 2.2) | Need Stage 0 branch histogram; wide kernel support 8/12 taps × up to 2 rows (9/13 texels), LOD covers middle `smax 4..8`. |
| Camera-anchored sun direction drift | Negligible normal play | Same-pass camera eye cancels (`d_kankyo_3.cpp:715-734`); during day/night fade `mSunPos2` can be stale (only updated when `!mDayNightFadeTarget`, lines 714/731) while `getShadowDirection` uses current eye, still `Δeye/80000` rad ≈ 0.002 world units. Trace from the **shadow camera** (`play+0x5AF8`, eye/mPosition `+0xDC`, `hd_layer_shadow.h:91,94-95`), not `last_camera()`. No fix unless measured; no new hook assumed. |

Do not assert a specific world-units-per-texel figure from docs (context notes vary 1–2 / 9.5 /
31.2); Stage 0 derives texel size from trace `B` `used/basePx` (`shadow_trace.cpp:236-242`) and
measures branch activity.

---

## 1. Non-goals, constraints and rules

Failed directions not to repeat: P3 moment/VSM/ESM/float shadow maps; full-resolution mask (2x
primary ~-30% fps); wider global fixed boxes / adaptive 1-texel tap loops; temporal
accumulation/TAA; P0 per-tap bias / analytic-footprint group; reverted anisotropy/quarter-LOD
line kernels; reverted near fixed-axis / rectangular-crop / middle-far-2x / near-gradient-blur
group; split hold-to-default layout; pixel/depth-map caching (animated casters redraw every
pass); screenshots; `decomp/`/submodule edits; new player options; fresh-default changes.

- **Consistent shadow detail** stays default with every perk (near/middle crossfade, far
  world/extra lists, receiver-plane bias, bias scaling, crop/depth/near-fit changes);
  `shadow_uniform()==0` restores documented game behaviour where required.
- Mask rewrites run only in deko/Switch (`runtime/src/gfx/deko/shaders_dk.cpp`); Vulkan/Metal
  unchanged (with LOD removed `shadow_lod_effective()` disappears). Bump `kTransVersion` for
  any generated-source change; **never bake per-frame/epoch values into variants without
  `keyFor` terms; never put counters in variant keys**.
- **Shader template (release-blocking):** any sun-mask source change changes its `glslHash` and
  misses the sealed shader template (`tools/switch/shader_template.ref`). Plan the recording
  re-distillation (`tools/switch/update_shader_template.sh`, `attach_shader_template.sh pin`)
  in Stage 1/5; otherwise first use pays a console uam compile hitch. Rollback is safe: version
  mismatch discards the translation (`shaders_dk.cpp:1766`), DKSH records are hash-keyed.
- Performance: RAM is not the bottleneck; fill/bandwidth/barriers/taps/draws are. Cost figures
  below are per **painted** frame (at 60 fps interpolation the mask/LOD/fill run twice per logic
  step; `g_lodFrame == R.frame`, `backend.cpp:1519`) and depend on player **Shadow maps** scale
  (`basePixels` 512/1024/2048): LOD fill = basePixels/2 squared ×2 layers ×4 fetches = 0.52M /
  2.10M / 8.39M D16 fetches (0.25/1/4 MiB) + 2 Fragments barriers. Mask receiver rewrite = 8
  `texelFetch` × 230,400 px ≈ 1.84M fetches/painted frame (8, not 9: `area_sample.h:771-778`
  omits `wd22`; `wd21` fetched and used in bilinear). Any tap/fill/pass/LOD/map-res/draw
  change is stock-clock perf-gated with `tools/switch/perf_test.py compare-to main` on default
  plus `demanding` scenes and Shadow maps 0.5/1/2, checking `[dk] clocks` (CPU 1020 / GPU 384 /
  memory 1331); report verdict lines as printed; never call inside-interval differences
  gains/losses.
- Simplicity: remove custom systems where original-path sufficient; no new derived maps or
  state unless a measured repro requires it.

---

## 2. Phased plan (cheap/proven/simplifying first)

### Stage 0 — Trace + diagnostics (no default picture change)

**Trace plumbing (`shadow_trace.h/.cpp`):**
- Existing `S` rows read `mpDistances`/`mFadeParameters` **after** `g_split_put_back` restores
  them (`interp_fx.cpp:4050-4052`), so they show live values, not drawn/blended/frozen values.
  Add a drawn-values note called from inside the hooks (`hook_027987BC` / `hook_027FB678`) or
  before restore, with surface/layer id and the shadow `info->mPass` value (0/2; trace currently
  logs interp paint pass only; `note_pass` fires only pass 0 at `interp_fx.cpp:4052` — add a
  pass-aware note). No TV/GamePad label mechanism exists; log layer/surface pointer identity
  (or add explicit mapping if cheap).
- Anchor/`depth_span` are not in any trace row (`B` `cropO/cropS` are guest
  `ctx+0x5A4..0x5B0`); thread the port's `g_crop_state` anchor/depth under `g_crop_lock`
  through `note_projection`/`note_crop_bounds` signatures; emit `C` rows for near too (current
  C rows only middle/far branches, `interp_fx.cpp:3814,3872`). Log split/fade values per pass.
- Sun trace: actual shadow direction from the shadow camera (`play+0x5AF8`, eye/mPosition
  `+0xDC`) vs pure sun vector/update state; capture day/night fade stale case.
- **Branch histogram:** CPU derivation from trace matrices is not viable (M row logs matrices
  at `%.6g` with no view matrix; per-pixel footprint cannot be reconstructed). Build an
  off-by-default probe shader variant: derivatives must be computed unconditionally (see
  `area_sample.h:937-938`), but count only sparse `gl_FragCoord`-gated probe pixels into a tiny
  readback/target (never per-pixel atomics on Maxwell). Sample **multiple views**: recorded
  repro flat/grazing, middle chainsaw range (`smax 4–8`), far horizon/lookout grazing.

**Diagnostic Dev A/B switches (off default, not saved; remove at cleanup per `AGENTS.md`):**
- `biasconst` — radius=0 (still 2-LSB floor) to isolate the Jacobian `gu/gv` contribution;
- `biasRadiusCap` — radius cap for wide-branch pixels, separate decision (below);
- existing `shadowdiag normal` (`normaloff`) and `noblur`; give `noblur` a decision role
  (bounds the screen blur-chain channel);
- sun trace only, no fix.
- New diag bits must be keyed in `keyFor` (`shaders_dk.cpp:1399-1403`), logged in backend
  (`backend.cpp:2351-2354`), and exposed in overlay rows (`overlay_switch.cpp:565-572`) and
  `shadowdiag` name parsing (`debug_switch.cpp:480-493,660`). To keep "no `kTransVersion` bump
  for diagnostics", the generated GLSL must be **byte-identical** when off (emit diag code only
  when bit set, mirroring `normaloff`), and `keyFor` must include the new bits; any shared-code
  refactor forces a bump. Remove diag bits + `keyFor` terms + UI/debug rows together.

### Stage 1 — Remove the min-depth Shadow LOD map (simplification + latent-bug/fill removal)

Frame honestly: LOD engages only at `smax > 4`; recorded repro is `smax ~1.2–2.2`, so **the
repro A/B after Stage 1 alone will likely be unchanged**. It is worth doing for simplicity,
removing the latent parity bug for grazing/far, removing a renderer-owned image/fill/2
barriers, and eliminating cross-surface LOD reuse (fill is once per painted frame from
`g_lastShadowMap`; TV and GamePad passes in the same frame currently reuse the first surface's
LOD — see `draw.cpp:2868`, `backend.cpp:1519`). Return `smax > 4` middle/far pixels to the
existing full-res wide eigen-axis kernel (path before LOD; no new system). Pre-validate with
the existing `WWHD_SHADOW_LOD=0` / `shadowlod 0` A/B before deleting code.

**Removal checklist (all references verified):**
- `runtime/src/gfx/area_sample.h`: remove `shadow_lod`/`lod_texels`/`lod_min_smax` params,
  `lodCfg`/`lod*Lit`, `wwhdShadowKernelCoarseLod`, `wwhdShadowLod` declaration
  (`TEXTURE_LAYOUT(2,1,3)`), the `smax > 4` LOD branch in `wwhdShadowKernel`; update **all**
  `rewrite_shadow_area` call sites/signatures (test calls at `area_sample_test.cpp:450...637`)
  and LOD assertions (`:509-517`); keep `wwhdShadowKernelCoarse` (wide kernel) and
  `wwhdCoarseUvRatio` (still needed for middle/far lower-left sub-rect UV mapping).
- `runtime/src/gfx/deko/shaders_dk.cpp`: remove `shadowLod` arg/log field in
  `rewrite_shadow_area` call/log (`:1525-1538`), `shadow_lod_effective()` key term (`:1397`),
  `sunShadowMask`/`shadowLodSlot` handling — decide disposition: after LOD removal the only
  consumer of `sunShadowMask` is gone (assignment `:926`, fields `dk_shaders.h:56,73-74`, record
  bit `:535,1308`, set site `:1459`); remove all consistently or keep the serialized bit dead
  deliberately (record layout/version bump handles both; delete `shadowLodSlot` and
  `kShadowLodBinding` from the hot `Shader` struct). Bump `kTransVersion` 83→84/new, add
  history comment (81/82 were LOD, this removes it).
- `runtime/src/gfx/deko/backend.cpp`: remove `dk_shadow_lod.h` include (`:17`),
  `shadow_lod_fsh_dksh.h` include (`:68`), startup `code_load`/embedded-shader log/byte count
  (`:211-216`), the whole LOD block (`:1395-1587`, not 1575: `g_lodLogged`, `g_lodImage`,
  `g_lodFrame`, `g_lodLastUsed`, `g_lodSourceViews`, `g_lodSourceSurface`, `g_lodSourceImage`,
  `create/free_lod_image`, `set_lod_available`, `shadow_lod_begin_frame`,
  `shadow_lod_frame`, `shadow_lod_texture`, `[shadow-lod]` logs), its call
  `shadow_lod_begin_frame()` (`:1642`), sampler init block (`:1612-1633`: only shrink the
  one-time push array `DkSamplerDescriptor d[5]`/loop `i<5` to `d[4]`/`i<4` and remove the
  `kShadowLodSamplerId` compare/static_assert; **do not** change `kSamplerDescriptors=1024`
  (`dk.h:36`) or reserved ids 0..15 (`dk_surfaces.h:69`, game cache starts at 16
  `descriptors.cpp:52`); slot 4 simply stays unused), and the renderer wrappers
  (`:2314-2322` or `:2332-2341`).
- `runtime/src/gfx/deko/draw.cpp`: remove `shadow_lod` include (`:39`), `g_lastShadowMap`
  declaration/write (`:280,2727`; dead after LOD), `shadowLodSlot` binding (`:672-676`),
  `shadow_lod_frame` trigger (`:2867-2868`).
- `runtime/src/gfx/deko/dk_surfaces.h`: remove `kShadowLodSamplerId` (`:75`);
  `dk_shaders.h`: remove `shadowLodSlot`/`kShadowLodBinding` (and `sunShadowMask` if deleted).
- Delete `runtime/src/gfx/deko/dk_shadow_lod.h` and
  `runtime/src/gfx/deko/shaders/shadow_lod_fsh.glsl`. Shaders are globbed by
  `cmake/SwitchPort.cmake:151` (`CONFIGURE_DEPENDS`), so no CMake list edit; verify the glob
  drops it, remove the manual include, and clean stale generated `*_dksh.h`/build artifacts.
- Renderer/settings/UI/debug: remove `shadow_lod`/`shadow_lod_available`/
  `shadow_lod_effective` from `renderer.*`/`switch_renderer.h` and `WWHD_SHADOW_LOD` from
  `renderer.cpp:101-110`; remove reader `settings_switch.cpp:312` (`kKeyShadowLod` stays as an
  inert never-read constant with comment, precedent `switchShadowP1` at
  `settings_switch.h:52`); remove Dev checkbox/help `overlay_switch.cpp:552-560` and `shadowlod`
  command `debug_switch.cpp:470-476,659`.
- Docs: update live `docs/shadow-system.md` LOD mentions (`:29-34,290-299,336-338`, `:351-359`
  known-limits support text, `:391,393` controls/table) and the stale expected-log strength
  (`1.00x` vs actual `1.5x` at `shaders_dk.cpp:1514`); historical docs
  (`shadow-middle-far-stability-ideas.md`, `shadow-p3-debug-log.md`) get a status note only;
  `shadow-staircase-motion-fix-plan.md` stays this plan.
- **Validation / gate:**
  - Pre-A/B `shadowlod 0`/`WWHD_SHADOW_LOD=0` vs on at repro, **chainsaw range** (`smax 4–8`
    middle where LOD previously replaced the wide kernel; remove-LOD returns rotating wide
    kernel — the motion LOD was originally added to suppress there), and **far horizon/grazing**
    (wide support cap 9/3 texels vs LOD 18/6; may undersample/boil/thin). Player must accept;
    explicit abort criterion: if chainsaw/far-horizon motion or aliasing is clearly worse,
    keep LOD? (owner wants removal; then address with kernel/threshold work, do not silently
    re-add LOD).
  - Logs: no `[shadow-lod]` lines, embedded-shader log without "shadow LOD", no `shadow LOD
    fill` in `[dk] GPU passes` (not "[dk] surfaces no LOD image" — image is renderer-owned);
    `[shadow-filter]` log updated; clean build no generated LOD header.
  - Perf: net is **not guaranteed**: fill/barriers/image saved (cost scales with scale², see
    §1) vs `smax > 4` pixels moving from LOD box5 (5 taps at half-res) to full-res wide kernel
    (8/12 taps line or 2-row grid); run stock-clock `perf_test.py compare-to main` on default +
    demanding scenes and Shadow maps 0.5/1/2; explicit revert/retune criterion if verdict
    interval shows a loss.
  - Host tests: `area_sample: ok` after removing LOD fixtures/signatures; offline DKSH/UAM
    compile actual shipped variant matrix (alloc/base/near widths × receiverBias/uniform ×
    diag-off; not just "1024/2048"); `kTransVersion`; **shader-template redistillation**
    (`update_shader_template.sh` / `attach_shader_template.sh pin`) before release.

### Stage 2 — Bias / normal: test cheap first; analytic bias only if indicted

1. **`biasconst` and radius cap — separate decisions.**
   - `biasconst` (radius=0, still 2-LSB floor) tests whether the screen-Jacobian `gu/gv` term
     moves the contour at repro. Add analytic bias only if the player/trace indicts it.
   - Radius growth is **inactive at repro** (middle/box5 floor 2.0 dominates `smax ≤ 3.33`;
     far base 1.5 dominates until blend). A fixed-radius cap is a **wide-branch-only**
     simplification (`smax > ~3.3` middle / blend far); test it separately at grazing views
     and keep only if visually neutral (slope acne risk if under-biased). Do not couple its
     retention to a null `biasconst` result. Near stays legacy (`coarse=false` base radius 1.0;
     no `fixed near/middle/far` claim).
2. **Analytic centre bias (only if `biasconst` indicts bias), coarse kernels only.**
   Scope: apply in the **coarse** kernel (`p.z > 0.5`, middle/far and crossfade alternate calls
   whose alternate layer is middle); **near kernel stays on the legacy Jacobian** (avoids
   near mode-1 non-affine `w` risk; alt-for-near-primary uses middle rows, affine, while
   alt-for-middle-primary uses near rows through the legacy near kernel). Keep the single
   centre-bias form and D16 floor (`p.w -= min((|gu|+|gv|)*radius + floor, 0.005)`), under
   `shadow_uniform()`.
   - **Signature plumbing:** the receiver normal is main-local (`area_sample.h:808` decl,
     `:800-801` assign); kernel helpers are inserted before `void main` (`:1401`) and cannot
     reference it. Pass `N` + `valid` through `wwhdShadowWide`/`wwhdShadowWideD` into the
     kernels (call sites in main `:1094,1104-1106,1157-1158` and alt paths), updating exact
     shape assertions (`area_sample_test.cpp:490,571,583`). Select matrix rows by the
     **lookup layer** in `p.z`: `uf_remappedPS[6 + 4*layer]` .. `+3` (near 6-9, middle 10-13,
     far 14-17; alt-call `p.z` already encodes the alt layer, so primary/alt both work).
     Uniforms are written unconditionally (`ShadowUniformUpdate.cpp:63`).
   - **Formula (view space, texture-space rows):** let `m0,m1,m2` be the rows above; they map
     view position to texture UV/depth (include `clipTextureTransform`), so per-texel steps
     use each kernel's baked `texels` (near alloc; coarse effective base; `area_sample.h:1073,
     1304`). `t_u = (m1.xyz × N) / det`, `t_v = (N × m0.xyz) / det` with
     `det = dot(m0.xyz, m1.xyz × N)`; `gu = dot(t_u, m2.xyz)/texels`,
     `gv = dot(t_v, m2.xyz)/texels`. Normalize cross products and use a **relative** determinant
     threshold (`|det| < eps·|m0||m1||N|`); because rows are texture-space the factor is
     `1/texels`, not `2/texels` (state row space explicitly; host test verifies).
     **Degenerate determinant falls back to floor only** (`2/65535`, mirroring
     `area_sample.h:1252`), not floor+0.005 clamp (clamping at silhouettes light-leaks).
   - **Validity/gating (avoid silent regression):** receiver rewrite currently only runs under
     stability (`shaders_dk.cpp:1499-1502`), and its fail-closed bool result is only logged
     (`:1500-1501`); thread `rewrite_shadow_receiver`'s applied result into
     `rewrite_shadow_area`. Use analytic bias only when rewrite applied **and**
     `valid > 0.5`; otherwise keep legacy Jacobian bias. Fail closed as a unit.
   - Host test: C++ mirror function (pattern `shadow_footprint_plan`, `area_sample.h:879`) +
     finite-difference test over random planes and random synthetic orthographic matrices
     matching the texture-space row convention; verify sign/units/floor/clamp/degenerate; no
     existing-test string regressions.
3. **Optional view-space plane-fit normal — separate research/kill criterion.**
   Receiver capture fetches **8** texels (`3×3 − wd22`; `wd22` would be a 9th fetch, +230k
   fetches/painted frame). Only if `normaloff`/trace shows normal jitter matters at repro
   (prior ablation neutral): specify 8-point/asymmetric or 9th-fetch fit, depth-similarity
   weights, per-neighbour unprojection (`Z = -c0x/(1-d·c0y)`), edge/silhouette residual
   fallback to current cross product; note it also feeds game offset/softness (`:753-761`), so
   it invalidates Stage 2.2 A/B results if landed together. Lower priority than bias tests.

### Stage 3 — Split/fade freeze only if trace shows continuous drift (zero GPU)

Gate: implement only if Stage 0 trace shows splits/fades moving with player movement at the
repro routes and coverage margin can absorb it. Live-captured values (never defaults/wide
layout). If not needed, skip entirely.

- **Freeze state/design:** extract the split/fade decision into a small header (pattern
  `shadow_crop.h`) with truth-table host tests (band/dwell/jump/mode/`n` mismatch, independent
  ΔM/ΔF bands with floors as in Muse doc §6.2, anchor/base invariant). Per-surface state
  (mirror `SplitRec` key `surface ptr`, step-stamped; TV and GamePad painted on separate threads
  with per-surface state under `g_split_lock`; **do not share decision across surfaces**—they
  may legitimately differ). Key by surface ptr, layer id, `n` from `surface+0x254`; mismatch →
  recapture/fail-open; save-state stale ptrs fail-open via step/ptr checks. Epoch reset:
  new surface ptr, camera mode change, stability/uniform toggle, save-state load, stage/FOV.
- **Pass/order mechanics:**
  - Precedence explicit: **freeze > 60 fps blend > live**. Apply freeze on all pass types when
    active, independent of `WWHD_INTERP_SHADOW_SPLIT` / `split_blend_on()`; restructure the
    early-out at `interp_fx.cpp:4061`; capture only on exact/record passes (first record pass
    if session starts blended); never recapture in pass 2; if pass 2 precedes pass 0 in a
    step, use previous frozen tuple.
  - Pass 0: `hook_027987BC` freezes `mpDistances` before contexts/corners/planes/env; save all
    modified words via `g_split_put_back`.
  - **Pass 2** is a separate `drawShadowPass` invocation reading `mpDistances[i+1]`
    (`hd_layer_shadow.cpp:586-611`, line 595) and uploading thresholds via
    `configureShadowVolume`/`ShadowUniformUpdate.cpp:64`; freezing only in `hook_027987BC`
    does nothing for it. In `hook_02736C10` (already reads `info->mPass` at
    `interp_fx.cpp:4012`), on pass 2 entry write the stored frozen tuple for that surface into
    its distances, call the original, restore live after; capture/recapture only on pass-0
    path. `note_pass` acceptance must read drawn values (Stage 0 trace change).
  - **Fades:** `mFadeParameters` come from stack-local `range` (`hd_layer_shadow.cpp:632-633,
    666-691`; `farStart = farEnd - 1000*range.mScale`, adaptive/dynamic/special branches), not
    derivable in `hook_027987BC`. Capture the whole fade tuple per env at `hook_027FB678` entry
    (`env+0x1D4`) on the same step as splits, write frozen on later passes, restore live (the
    existing interpolation restore at `interp_fx.cpp:4114` makes this easy). Delete "derived
    from splits".
- **Fail-open detection (readable state only):** `range.mSpecialCamera` flags are stack-local;
  use shadow-camera mode `scam+0x384` ∈ {4,10,11,14} (`hd_layer_shadow.h:196`, demo/event/
  special branches `hd_layer_shadow.cpp:469-476,530-541`), camera eye/target/height fields
  used by trace (`+0x258/+0x264/+0x280/+0x7B4/+0x7C0/+0x7CC`) and event flags (`play+0x5CDC`);
  compute the expected normal range formula `(30, middle, far)` from tuning constants and
  compare live `mpDistances`; demo/event values (Demo06 200/1000, Demo25 70/500, event 300/1000)
  can overlap normal clamps, so rely on mode + `>50%` jump/transition + epoch, not value alone.
  Bypass freeze and recapture on mismatch/non-finite/cut; log once. `shadow_uniform()==0`
  behavior preserved.
- **FOV/need recapture trigger required:** frozen splits keep slice diameter constant only at
  fixed FOV; sprint-FOV/zoom ramps change `mWorkspace` unprojection and ladder need. Either
  recapture when crop `need > held` (cross-reference `g_crop_state[ctx].held` from the split/
  crop hook via surface→ctx mapping `note_shadow_surface_contexts` /
  `g_crop_state`, under existing locks), or explicitly accept one-off ladder jumps on FOV
  events; choose one and document. Recommend recapture trigger.
- **Coverage check must be non-tautological:** trace `cover` compares current (frozen) slice to
  held side and is always ≤1 after clamping; real check is **live slice vs frozen crop**: use
  ΔS margin vs 6% crop margin × 1.25 headroom, depth headroom 1.5, and/or estimate live
  diameter from ΔS in hook; log live-vs-frozen coverage. Independent ΔM/ΔF hysteresis bands;
  far special-camera range independent of middle.
- **Cull alignment:** resolve from `build/gen` what `027C93A8` actually is: `updateShadowView`
  (`ShadowPlaneUpdate.cpp:12-15`, min/max depth f64 args) vs `configureCascadeSetupRange`
  (`CascadeShadowSetup.cpp:144`, near/far split f32 args). The port hook (`interp.cpp:1123-
  1133`) only swaps view/proj; launch copies only view+proj (`interp.cpp:1100-1118`). Specify
  how frozen splits reach the worker (rewrite near/far args per cascade using cascade index
  from ctx vs `mpViews+i*0x5B4`, or union interval) and snapshot at launch
  (`shadow_cascades_launch`), not reading surface live (race). Main-thread
  `updateCascadeRanges` (`CascadeShadowSetup.cpp:36-42`) is covered automatically by
  `hook_027987BC`. If live restore is kept for cull, use union band and perf-gate extra caster
  draws.

### Stage 4 — Kernel/filter/aliasing last (only if Stages 1–3 leave residual crawl)

1. **Far blend threshold / repro straddle (conditional, move earlier if Stage 1 repro A/B
   still crawls):** `boxLimit = 2 + 1/strength` (`area_sample.h:1339`); with coarse strength
   1.5 at 1×, blend band starts ~2.17 and the recorded repro upper end is ~2.2. Use Stage 0
   histogram of blend-band share; if substantial, consider a fixed per-cascade kernel/threshold
   covering observed repro range without adding taps or changing far behavior globally; state
   the trade-off (branch-by-cascade only reintroduces far undersampling). Do not blindly widen
   boxes or restore P1 fixed-axis.
2. **Conservative min/max depth hierarchy — demoted to out-of-scope research for this plan.**
   It is a new subsystem (world alignment, image(s), fill passes/barriers, sampler compare,
   mask uniform channel—padding slots used by `shadow_rims`; kernel use between min/max and
   full-res PCF unspecified; cost not budgeted) and contradicts the simplicity rule. Only
   revisit if Stages 1–3 leave unacceptable grazing residual; do not re-add LOD/moments/VSM.
3. Leave mask blur chain/P1 unchanged (bounded `noblur` test in Stage 0 tells whether the
   screen-space blur chain is a driver; if it is, address it separately, not with wider taps).

### Stage 5 — Verification, gates, definitions of done

- **Dev switches:** `biasconst`, `biasRadiusCap`, analytic bias, plane-fit normal (only if
  gated), split/fade freeze (only if used), kernel threshold experiment (if used). Show
  developer options, not saved, off default; new diag bits keyed; remove/merge after
  acceptance per §3.
- **Trace acceptance uses drawn values:** verify drawn splits/fades constant per step on normal
  walks, no `[shadow-crop]` ladder churn, branch histogram at repro/chainsaw/far, coverage
  live-vs-frozen not tautological, `[shadow-filter]`/`[shadow-bias]`/`[shadow-lod]` logs clean,
  `[dk] clocks` stock.
- **Host tests (mandatory extraction):**
  - Split/fade freeze header with truth-table tests (band/dwell/jump/mode/`n`/ptr mismatch,
    ΔM/ΔF independence, anchor/base invariant, precedence freeze>blend>live).
  - Analytic bias C++ mirror + finite-difference random-plane/ortho matrix tests (texture-space
    rows, 1/texels, sign, floor-only degenerate, validity gating, crossfade alt-layer rows);
    receiver rewrite application flag; update exact source-shape assertions/fixtures.
  - `shadow_crop_test` regression; `area_sample_test` LOD removal + all call signatures.
  - Offline compile actual shipped variant matrix (alloc/base/near widths × receiverBias/
    uniform × diag-off; Shadow maps 0.5/1/2) 0 failed; `kTransVersion`; no stale LOD cache
    record.
- **Performance:** Stage 1 measure default + `demanding` scenes and scales 0.5/1/2 (LOD fill
  removed vs full-res wide kernel on `smax > 4`); Stage 2 ALU-only but measure mask shader
  register/code-size and frame time; Stage 3 CPU-only; Stage 4 threshold change stock-clock
  gate. Report verdict lines as printed; never inside-interval gains/losses.
- **Player/routes matrix:** Outset flat + low grazing walk/run/turn; **chainsaw-range middle
  (`smax 4–8`)**; **far horizon/lookout grazing**; slopes/stairs + doorway boom pull-in (split
  drift/fail-open); demo/event segments (Demo02/06/25 windows); GamePad map screen; TV and
  GamePad both; 30/40/60 fps interpolation; `WWHD_INTERP_SHADOW_SPLIT` on/off; Shadow maps
  0.5/1/2; `shadow_uniform()==0`; animated Link/palms/grass (no cache); near sharpness/contact/
  acne; far seam/caster lists; rollback checks.
- **Release/hygiene:** shader-template redistillation after mask source change
  (`update_shader_template.sh`, `attach_shader_template.sh pin`); remove diag bits + `keyFor`
  terms + UI/debug rows together; rollback of split freeze also clears/invalidates the
  worker-cull launch snapshot (not just state clear).

---

## 3. Shadow-stability Dev options/solutions redundant/removable + exact flattening

Only after replacement stage accepted; during validation keep master switch and new stage
switches; then flatten and delete dead off-path. Keep player **Shadow maps** and **Consistent
shadow detail** and all perks; fresh-install defaults unchanged. **Saved-off installs behavior
changes** when `switchShadowStability=0`/`switchShadowLod=0` become inert (keys never read);
state that in release notes/docs (precedent for removed keys).

| Item | Current gate/location | Redundant/removable | Removal action/predicate |
|---|---|---|---|
| **Shadow LOD** (`switchShadowLod`, `shadowlod`, `WWHD_SHADOW_LOD`, LOD image/fill/shader/sampler slot4/binding/variant bit) | full list in Stage 1 (backend 1395-1587, 1612-1633, 211-216, 1642; draw 39,280,672-676,2727,2867-2868; shaders_dk 926,1397,1525-1538; dk_shaders.h 56,73-74; dk_surfaces.h 75; area_sample.h; settings/overlay/debug; docs) | Added as stability Idea 2; latent parity bug (`smax > 4`), image/fill/2 barriers, cross-surface reuse hazard, sampler/variant plumbing; simpler/closer to original | Remove completely per Stage 1; keep `kKeyShadowLod` constant inert never-read (`settings_switch.h` precedent `switchShadowP1`); delete reader/debug/overlay/env; bump `kTransVersion`; template redistill; measured A/B incl. chainsaw/far horizon |
| `WWHD_SHADOW_STABLE=0` retail far-fit fallback | `interp_fx.cpp:3437-3466` (`stabilize_far_cascades` once_flag + env) | Plan needs mode-2 texel-quantized far; retail fit has no grid | Remove env branch/retail-fit fallback log but **keep the `call_once` + tuning-block pattern search + fail-open retail fit if block not found** (no per-pass scan); set `mOtherMode=0` inside existing `call_once` |
| Static near-only 2x **gating** | `surfaces.cpp:827`; memo Key field/equality/init `:867,870-876,895` | Feature kept/default; only stability gating redundant | Make `nearScale = min(2, base*2)` unconditional (still player Shadow maps); remove stability field from surface memo Key/variant key (`surfaces.cpp:895`), bump key version if needed |
| Receiver centre-depth/normal rewrite optional stability feature | `shaders_dk.cpp:1497-1502`; `area_sample.h:735-832` | Needed input for bias/normal; keep always | Always call rewrite for sun mask (thread its applied bool into `rewrite_shadow_area` per Stage 2); remove stability conditional/key term; keep fail-closed loud log |
| Coarse/fixed box + stability-off single-compare path | `area_sample.h:964-1403`; `shaders_dk.cpp:1497-1530` | Keep fixed boxes + wide kernel + near kernel; remove stability-gated off path/`coarse_box` flag | `coarse_box` always true; remove `shadow_stability()` from mask key/arg; keep Box/Box5/wide; bump `kTransVersion` if source changes |
| Fixed-world caster-bias reference vs near-relative fallback | `interp_fx.cpp:3950-4001`; `shadow_bias.h:3-6` comment | Fixed reference default under uniform; near-relative dead once stability removed | `fixedReference = true`; remove conditional/near-relative log mode; keep `!shadow_uniform()` reset; update `shadow_bias.h` comment |
| Master Dev **Shadow stability improvements** switch and off-path variants | exact site list below | After surviving fixes default and dead paths gone, "off" only restores broken game path | After acceptance: remove API/atomic (`renderer.cpp:92-94`), Dev row (`overlay_switch.cpp:531-543`), `shadowstability` command (`debug_switch.cpp:455-459,654`), settings reader (`settings_switch.cpp:310`; keep key inert); update docs/overlay; bump keys where predicates change |

**Exact `shadow_stability()` flattening sites with resulting predicates (replace every
"etc."):**
- `interp_fx.cpp:3643`: `uniformStability = shadow_uniform() && shadow_stability()` →
  `shadow_uniform()`; `:3644-3647` crop-state clear when `!uniformStability` → clear when
  `!shadow_uniform()`.
- `interp_fx.cpp:3650`: `farCoverage = farActor && shadow_stability()` → `farActor` (it is not
  uniform-gated today; `:3863,3875-3877` already handle `!uniform` inside).
- `interp_fx.cpp:3950`: `fixedReference = shadow_stability()` → `true`.
- `surfaces.cpp:827`: `nearScale = stability ? min(2, base*2) : base` → `min(2, base*2)`;
  memo `Key` field/equality/init `:867,870-876` and hash contribution `:895` drop stability.
- `shaders_dk.cpp:1395-1398`: delete whole stability key block; keep uniform-key term; LOD key
  term already removed in Stage 1. `:1497`: `stability` bool → rewrite always; `:1523`:
  `coarse_box` → `true`.
- `renderer.h:228`: `shadow_full_mask() = shadow_stability() && shadow_p1()` →
  `shadow_p1()` (**P1 becomes gated only by its own switch**; state in kept list); `:234` LOD
  helper removed.
- `renderer.h:92-94` atomics removed; `switch_renderer.h` stability APIs removed; backend
  wrappers (`backend.cpp:2314-2322`) and settings/debug/overlay APIs removed.
- `shadow_bias.h:3-6` comment update (fixed reference is default under consistent detail, no
  stability gate).
- Saved `switchShadowStability`/`switchShadowLod` keys inert never-read; no reinterpretation.

**Kept (not redundant):** middle/far side/depth ladder hold + far coverage branch (with frozen
splits diameter need constant except FOV; existing ladder/headroom handles it; do not freeze at
worst-case max need); host-texel origin snap (`dimFixed`/quantizeDown) + full-slice crop
geometry; near mode-1 extent hold/grid snap/depth hold; **P1 final-resolution mask chain**
(`switchShadowP1Mask`) — reduces screen-grid steps, gated by own switch only after
`shadow_full_mask` change; 60 fps split/fade interpolation (`WWHD_INTERP_SHADOW_SPLIT`, hooks
`027987BC`/`027FB678`, `SplitRec`) and exact-cull camera copy (`kFixShadowCam`,
`WWHD_INTERP_CULL_ALL_CAMS`); `shadow_trace`/logs/Dev diagnostics (`shadowdiag
normal|noblur` + temporary `biasconst`/radius during validation; clean up diag bits/keys
together).

---

## 4. Gap/completeness checklist (decisions locked)

- [x] **Diagnosis table** mechanism × repro activity; LOD parity/radius/clamp/wide-rotation
      marked non-repro; blur chain added with `noblur` decision; citations corrected; texel size
      to be measured from trace; sun trace from shadow camera incl. day/night stale case.
- [x] **Stage 0 trace:** drawn-values note from hooks/pass2; anchor/depth threaded; near C rows;
      shadow pass number; probe-variant histogram spec (uniform derivatives, sparse pixels,
      multiple views); diag bit plumbing + byte-identical-off constraint for no version bump.
- [x] **Stage 1 LOD:** complete deletion list incl. `g_lodLogged`, startup load/log,
      begin_frame call, sampler array `d[5]→d[4]` only (reserved 16/1024 unchanged),
      `g_lastShadowMap`, `sunShadowMask` decision, glob CMake note, settings key precedent,
      docs lines, scale/painted-frame cost table, chainsaw/far-horizon A/B + abort criterion,
      perf default+demanding/scales, template redistillation, cross-surface LOD hazard noted.
- [x] **Stage 2 bias:** `biasconst` separate from wide-branch radius cap; near legacy;
      coarse-only analytic; normal/valid plumbing through Wide/WideD; layer row selection
      `6+4*layer`; texture-space rows/`1/texels`; relative determinant; floor-only degenerate;
      rewrite-applied+valid gating with legacy fallback; C++ mirror finite-difference test;
      plane-fit fetch count/weights/fallback/kill criterion tied to `normaloff`.
- [x] **Stage 3 split/fade (conditional):** extracted header/truth-table tests; per-surface
      state; precedence freeze>blend>live; record-capture eligibility; pass-2 substitution in
      `02736C10`; fade tuple capture at `027FB678` (not derived); fail-open readable state +
      concrete epochs; FOV/need recapture decision; non-tautological live-vs-frozen coverage;
      independent ΔM/ΔF bands; cull function identity resolution + launch snapshot mechanism.
- [x] **Stage 4:** threshold/blend trade-off with histogram gate (conditional earlier);
      min/max hierarchy demoted out of scope research; blur/P1 unchanged.
- [x] **Stage 5:** drawn trace acceptance; routes incl. chainsaw/far horizon/slopes/doorway
      demos/GamePad map; perf scenes/scales; mandatory extraction + mirror tests; variant
      matrix offline compile; template redistillation; diag cleanup; worker rollback.
- [x] **§3 cleanup:** all `shadow_stability()` flattening sites enumerated with predicates;
      `shadow_full_mask` P1-own-switch change; `WWHD_SHADOW_STABLE` call_once preserved;
      saved-off behavior note; LOD removal table complete; kept list explicit.
- [ ] **Open console measurements before code cuts:** Stage 0 trace proves which continuous
      variable drives repro; branch histogram at repro/chainsaw/far decides Stage 4.1;
      `biasconst`/`noblur`/`normaloff` results decide Stage 2.2/2.3; split/fade drift at
      slopes/doorways decides Stage 3; `027C93A8` actual function/args resolved from build/gen
      before Stage 3 cull work; `shadowlod 0` A/B at chainsaw/far decides Stage 1 abort/retune.

---

## 5. Summary

Simplify and measure first: remove the min-depth Shadow LOD map completely (latent parity bug,
image/fill/2 barriers, sampler/variant plumbing; not the recorded-repro driver, and net perf
must be measured because `smax > 4` pixels return to the full-res wide kernel), trace drawn
values/branch activity, and test `biasconst`/`biasRadiusCap`/`noblur`/`normaloff` before
building anything. Add only what the measurements indict: wide-branch radius cap and, only if
indicated, a coarse-kernel view-space analytic centre bias from existing matrix rows + post-
rewrite normal with strict legacy fallback and floor-only degenerate handling (near stays
legacy); freeze splits/fades only if trace shows drift, implemented across pass 0/pass 2/env
fades, per-surface, fail-open on demos/events/cuts, with cull alignment resolved from the real
recompiled function; handle kernel/far-threshold last if repro still crawls; min/max hierarchy
out of scope. No moments/VSM/float, full-res mask, wide/adaptive taps, temporal, P0 group,
split default hold, pixel cache, screenshots, `decomp/` edits, or default changes; all changes
gated by Dev switches, host tests, drawn-value traces, stock-clock perf and player confirmation.
