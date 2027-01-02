# Middle/far staircase motion fix: phased technical plan (senior-graphics reviewed)

Status: **near-cascade camera-relative grid is the proven mover; New fix implemented and
deployed 2027-01-02.** The game's near cascade (cascade 0) uses mode 1 (`GetProjectionWithView`
-> `applyWithReference` with the camera view as reference), so its light-view axes rotate with
camera orientation and the near shadow map is re-rasterised on a continuously rotating grid;
Link walking changes camera view direction even with no camera input. Probe captures show near
matrix row rotation 23.72 deg under an Outset orbit with fractional world-point texel shifts
(96.958, 18.470 texels), while middle/far rows stay fixed. New mode now forces cascade 0 to the
fixed sun-axis light view but keeps its tight mode-1 fit via `hook_027987BC`/`hook_027C8270`;
the near extent/grid/depth holds then lock the world texel grid. Evidence and capture results:
[shadow-staircase-worklog.md](shadow-staircase-worklog.md). The earlier mask-chain bypass was
player-rejected (removed blur, more visible staircasing, movement persisted) and has been
removed; the raw-mask bypass was not the root cause. Earlier Stage 0 shadow-mode radio
(`shadow_mode()`/`shadow_motion_fix()`, `switchShadowMode`,
legacy `switchShadowStability` 0->Off/1->New migration, Dev radio, `shadowmode` debug command) and
Stage 1 LOD removal (all modes; `kTransVersion` 84) remain. Console evidence: `[shadow] mode new`,
`[shadow-filter] ... mode new ...` with no LOD sampler, 30 fps, stock clocks (CPU 1020/GPU
384/mem 1331), no crash. All prior review notes have been merged into this document and the
standalone review files removed.
Supporting analysis (combined Part I main + Part II independent):
[docs/shadow-middle-far-player-variable.md](shadow-middle-far-player-variable.md).

Observation: the staircasing moves **fluidly and proportionally with Link's movement — no
visible snapping**. Owner constraint: **simpler, and closer to the game without the
shadow-stability additions, is better**; the min-depth **Shadow LOD map was itself a stability
addition and is planned for complete removal**, not kept conditionally.

**Revision 2027-01-01:** the new implementation is an **alternative to the existing shadow
stability setting**, not a replacement for it. It is selected by a saved **Dev-tab radio**
(behind "Show developer options") with three choices:

1. **Current shadow stability** — today's stability improvements (minus the removed LOD map).
2. **New: staircase motion fix** — **default**; the shared stability baseline plus this plan's
   fixes.
3. **Off** — today's stability-off game path.

The legacy shadow stability setting and its code paths are **kept permanently** as option 1;
nothing is flattened or deleted after acceptance (only the LOD map and temporary diagnostics
are removed, per Stages 1/5). The new implementation is the default for fresh installs.

Goals: remove/freeze the *extra* camera-dependent motion at fixed world positions, keep the
30 fps / 1280×720 / stock-clock budget, introduce no regressions, and remove custom machinery
where the original game path suffices. Console unavailable: every stage is code + host tests +
logs/traces + player confirmation. No screenshots; no `decomp/`/submodule edits; no new
Picture/player-facing option; every A/B-testable option gets a Dev-tab control behind "Show
developer options" (the three-way shadow-mode radio satisfies this for the new implementation);
pre-existing fresh-install defaults other than the new shadow-mode default stay unchanged.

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

**Owner rule (2027-01-02) — NO GO directions as fixes:** the target is to **make the
staircasing static** (world-anchored / camera-phase-independent; no crawling when the camera
moves). Anything that only makes it smaller, softer or hidden is a workaround and a NO GO:
higher-resolution mask or mask-chain levels (e.g. 1280x720 primary mask, more mask levels),
edge-only full-res refinement, supersampling, wider blur / larger footprint or PCF kernels,
temporal accumulation/TAA/reprojection, mask-chain softening bypass, hiding/freezing/suppressing
casters, or any resolution scaling presented as a solution. A smaller moving staircase is still
the same defect. Only a change that removes camera-dependent movement of the staircase at
fixed world points is a candidate fix (must be shown numerically, alongside the 30 fps gate).

Failed directions not to repeat: P3 moment/VSM/ESM/float shadow maps; full-resolution mask (2x
primary ~-30% fps; also a NO GO workaround by itself because it only shrinks steps); wider
global fixed boxes / adaptive 1-texel tap loops; temporal accumulation/TAA; P0 per-tap bias /
analytic-footprint group; reverted anisotropy/quarter-LOD line kernels; reverted near
fixed-axis / rectangular-crop / middle-far-2x / near-gradient-blur group; split hold-to-default
layout; pixel/depth-map caching (animated casters redraw every pass); screenshots;
`decomp/`/submodule edits; new Picture/player options; other default changes.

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

### 1.1 Shadow mode: Dev-tab radio replacing the stability checkbox

**Three-mode setting, one shared baseline, one new-implementation flag.** Add a `ShadowMode`
enum/API in `renderer.h/.cpp`, exported through `switch_renderer.h`/`backend.cpp`:

- Modes: `kStability` (current shadow stability), `kNew` (staircase motion fix, **default**),
  `kOff` (game path). Saved names: `"stability"`, `"new"`, `"off"`.
- `ShadowMode shadow_mode()` / `void set_shadow_mode(ShadowMode)`; the atomic initialises to
  `kNew`. Add `bool shadow_motion_fix()` = `shadow_mode() == kNew` for this plan's fixes
  (Stages 2–4). Keep `bool shadow_stability()` = `shadow_mode() != kOff` as the shared
  **baseline** predicate: the existing stability features (near-only 2x, crop/holds, near grid
  snap, receiver rewrite, coarse/fixed boxes, far-fit/caster-bias reference) run in both
  `kStability` and `kNew`, so existing `shadow_stability()` call sites keep their meaning and
  `kOff` remains today's stability-off game path. `set_shadow_stability(bool)` is replaced by
  `set_shadow_mode`.
- **Effective table:**

  | Path/feature | `kStability` | `kNew` (default) | `kOff` |
  |---|---|---|---|
  | Existing stability improvements (`shadow_stability()`) | on | on | off (today's stability=0) |
  | P1 mask chain | on | on | inert (`shadow_full_mask() = shadow_stability()`) |
  | Consistent shadow detail (`shadow_uniform()`) | independent as today | independent as today | independent as today |
  | Shadow LOD map | **removed** (Stage 1, all modes) | **removed** | n/a (was never effective) |
  | New fixes (`shadow_motion_fix()`: Stages 2–4) | off | on | off |

  `kStability` must not execute any `shadow_motion_fix()` code; `kNew` runs the same baseline
  plus new fixes; `kOff` is unchanged by this plan (LOD was gated under stability, so its
  removal does not alter `kOff`).

**Dev-tab UI (`overlay_switch.cpp:531-561`, Shadows heading):** replace the **Shadow stability
improvements** checkbox with a three-way radio group in the requested order: **Current shadow
stability** / **New: staircase motion fix** (selected by default) / **Off**, using existing
`radio_tip` with one tip per choice (what each mode does, new is the default fix, off is the
game's resolution/crop/filter). Keep the P1 checkbox below it (help: inert when Shadow mode is
Off); remove the LOD checkbox in Stage 1. Same **Show developer options** gate; labels in
English as other Dev options. Changing the radio saves immediately via
`hostui::post([m] { hostui::set(kKeyShadowMode, mode_name(m)); })`.

**Saved key and migration (`settings_switch.h/.cpp`):**
- New `kKeyShadowMode = "switchShadowMode"`, values `"stability"` / `"new"` / `"off"`.
  Absent -> **`kNew` (default)**, and no key is auto-written at start (fresh installs show no
  Settings change beyond the default).
- `kKeyShadowStability` becomes read-only migration, used only when `switchShadowMode` is
  absent: `"0"` -> `kOff`, `"1"` -> `kNew` (old "on" keeps the stability baseline, now the
  default New mode; Current stability is selected explicitly in the radio); never written
  again. Update the header comment accordingly.
- `kKeyShadowLod` stays an inert never-read constant after Stage 1 (existing precedent).
- Log `[shadow] mode stability|new|off` at start (and on change); include the mode in
  `[shadow-filter]` (and trace header, Stage 0).

**Live change (`set_shadow_mode`):** if the mode changed, invalidate shader variants, clear the
shadow crop state (`g_crop_state`) and split/fade freeze state (Stage 3 epoch), and log
`[shadow] mode <old> -> <new> (from the next shadow pass)`; applies from the next shadow pass.
**Variant keying (`shaders_dk.cpp:1382-1408`):** keep the `shadow_stability()` key bit (true
for Stability and New, false for Off), remove the LOD key term in Stage 1, and add a
`shadow_motion_fix()` key term for the New-mode mask source (Stages 2/4). The three modes must
never share a variant key when their generated source differs. `surfaces.cpp` memo `Key` keeps
the `shadowStability` baseline bit; New adds no surface-size change, so no extra surface key
term is needed (add one if a stage ever changes sizes). **Shader template:** both the
Stability and New mask variants must exist in the redistilled template (Stage 1/5).

**Debug server (`debug_switch.cpp:455-459,654`):** replace `shadowstability [0|1]` with
`shadowmode [stability|new|off]` (no arg prints the current mode and effective baseline/new
flags); `shadowlod` removed in Stage 1; `shadowp1` unchanged. `WWHD_SHADOW_STABLE=0` (retail
far-fit A/B env in `interp_fx.cpp:3453`) stays a dev-only env, orthogonal to the radio.

---

## 2. Phased plan (cheap/proven/simplifying first)

### Stage 0 — Field radio + trace + diagnostics (no default picture change)

**Mode radio first (`§1.1`):** implement the saved three-way Dev-tab radio and
`shadow_mode()`/`shadow_motion_fix()` plumbing before measurements. At Stage 0 no new fix is
implemented, so `kNew` (default) behaves identically to today's stability pipeline and
`kStability` is today's switch on; default picture does not change yet. Include the mode in the
shadow trace header and `[shadow-filter]` log; Stage 0 A/Bs are run in `kNew` against
`kStability` (and `kOff` as the game reference).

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
existing full-res wide eigen-axis kernel (path before LOD; no new system). **LOD is removed for
all modes** (owner constraint): `kStability` loses the LOD map too (it was gated under
stability); `kOff` is unaffected (LOD was never effective there). Pre-validate with the
existing `WWHD_SHADOW_LOD=0` / `shadowlod 0` A/B in both `kNew` and `kStability` before
deleting code.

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
  `shadow_lod_effective` from `renderer.*` (keep the `shadow_stability()`/`shadow_motion_fix()`
  mode API from §1.1; remove only the LOD helper) and from `switch_renderer.h`; remove
  `WWHD_SHADOW_LOD` from `renderer.cpp:101-110`; remove reader `settings_switch.cpp:312`
  (`kKeyShadowLod` stays as an inert never-read constant with comment, precedent
  `switchShadowP1` at `settings_switch.h:52`); remove Dev checkbox/help
  `overlay_switch.cpp:552-560` (keep the mode radio and P1 checkbox) and `shadowlod` command
  `debug_switch.cpp:470-476,659`.
- Docs: update live `docs/shadow-system.md` LOD mentions (`:29-34,290-299,336-338`, `:351-359`
  known-limits support text, `:391,393` controls/table) and the stale expected-log strength
  (`1.00x` vs actual `1.5x` at `shaders_dk.cpp:1514`); historical docs
  (`shadow-middle-far-stability-ideas.md`, `shadow-p3-debug-log.md`) get a status note only;
  `shadow-staircase-motion-fix-plan.md` stays this plan.
- **Validation / gate:**
  - Pre-A/B `shadowlod 0`/`WWHD_SHADOW_LOD=0` vs on at repro, **chainsaw range** (`smax 4–8`
    middle where LOD previously replaced the wide kernel; remove-LOD returns rotating wide
    kernel — the motion LOD was originally added to suppress there), and **far horizon/grazing**
    (wide support cap 9/3 texels vs LOD 18/6; may undersample/boil/thin), in both `kNew` and
    `kStability`. Player must accept; explicit abort criterion: if chainsaw/far-horizon motion
    or aliasing is clearly worse, keep LOD? (owner wants removal; then address with
    kernel/threshold work in `kNew`, do not silently re-add LOD; `kStability` also loses LOD).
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

**Mode gate:** every Stage 2 change is a **New-mode-only** feature under
`render::shadow_motion_fix()` (the receiver rewrite it builds on stays the shared baseline under
`shadow_stability()`). `kStability` and `kOff` keep their current bias/normal code and generated
source byte-for-byte. `biasconst`/`biasRadiusCap` are evaluated in `kNew` and compared with
`kStability` via the §1.1 radio; add the `shadow_motion_fix()` term to the sun-mask `keyFor`
key (`shaders_dk.cpp:1395-1398`) so New variants never alias Stability variants.

1. **`biasconst` and radius cap — separate decisions.**
   - `biasconst` (radius=0, still 2-LSB floor) tests whether the screen-Jacobian `gu/gv` term
     moves the contour at repro. Add analytic bias only if the player/trace indicts it.
   - Radius growth is **inactive at repro** (middle/box5 floor 2.0 dominates `smax ≤ 3.33`;
     far base 1.5 dominates until blend). A fixed-radius cap is a **wide-branch-only**
     simplification (`smax > ~3.3` middle / blend far), **New-mode only**; test it separately
     at grazing views and keep only if visually neutral (slope acne risk if under-biased). Do
     not couple its retention to a null `biasconst` result. Near stays legacy (`coarse=false`
     base radius 1.0; no `fixed near/middle/far` claim). `kStability` keeps the current
     growing radius.
2. **Analytic centre bias (only if `biasconst` indicts bias), coarse kernels only, New mode
   only.**
   Scope: emit only when `shadow_motion_fix()`; in `kStability`/`kOff` the mask keeps today's
   Jacobian bias source. Apply in the **coarse** kernel (`p.z > 0.5`, middle/far and crossfade
   alternate calls whose alternate layer is middle); **near kernel stays on the legacy
   Jacobian** (avoids near mode-1 non-affine `w` risk; alt-for-near-primary uses middle rows,
   affine, while alt-for-middle-primary uses near rows through the legacy near kernel). Keep
   the single centre-bias form and D16 floor
   (`p.w -= min((|gu|+|gv|)*radius + floor, 0.005)`), under `shadow_uniform()`. Pass the mode
   as a `rewrite_shadow_area` argument (or derive the flag in `shaders_dk.cpp` and pass it);
   update shape assertions/tests for the new parameter.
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
   - **Validity/gating (avoid silent regression):** receiver rewrite runs under the shared
     baseline (`shadow_stability()`, true in Stability and New; `shaders_dk.cpp:1499-1502`), and
     its fail-closed bool result is only logged (`:1500-1501`); thread
     `rewrite_shadow_receiver`'s applied result into `rewrite_shadow_area`. In `kNew`, use
     analytic bias only when `shadow_motion_fix()` **and** rewrite applied **and**
     `valid > 0.5`; otherwise keep legacy Jacobian bias (never silently mix). `kStability`
     always keeps legacy Jacobian bias. Fail closed as a unit.
   - Host test: C++ mirror function (pattern `shadow_footprint_plan`, `area_sample.h:879`) +
     finite-difference test over random planes and random synthetic orthographic matrices
     matching the texture-space row convention; verify sign/units/floor/clamp/degenerate; no
     existing-test string regressions.
3. **Optional view-space plane-fit normal — separate research/kill criterion, New mode only.**
   Receiver capture fetches **8** texels (`3×3 − wd22`; `wd22` would be a 9th fetch, +230k
   fetches/painted frame). Only if `normaloff`/trace shows normal jitter matters at repro
   (prior ablation neutral): specify 8-point/asymmetric or 9th-fetch fit, depth-similarity
   weights, per-neighbour unprojection (`Z = -c0x/(1-d·c0y)`), edge/silhouette residual
   fallback to current cross product; gate the emitted source with `shadow_motion_fix()` and
   the `keyFor` New key term; note it also feeds game offset/softness (`:753-761`), so it
   invalidates Stage 2.2 A/B results if landed together. Lower priority than bias tests.

### Stage 3 — Split/fade freeze only if trace shows continuous drift (zero GPU, New mode only)

Gate: implement only if Stage 0 trace shows splits/fades moving with player movement at the
repro routes and coverage margin can absorb it. Live-captured values (never defaults/wide
layout). If not needed, skip entirely. **Mode gate:** all freeze code is active only under
`render::shadow_motion_fix()` (`kNew`); `kStability` and `kOff` keep today's live values and
existing 60 fps interpolation behavior. Include the mode in the freeze epoch reset (§1.1).

- **Freeze state/design:** extract the split/fade decision into a small header (pattern
  `shadow_crop.h`) with truth-table host tests (band/dwell/jump/mode/`n` mismatch, independent
  ΔM/ΔF bands with floors as in Muse doc §6.2, anchor/base invariant). Per-surface state
  (mirror `SplitRec` key `surface ptr`, step-stamped; TV and GamePad painted on separate threads
  with per-surface state under `g_split_lock`; **do not share decision across surfaces**—they
  may legitimately differ). Key by surface ptr, layer id, `n` from `surface+0x254`; mismatch →
  recapture/fail-open; save-state stale ptrs fail-open via step/ptr checks. Epoch reset:
  new surface ptr, camera mode change, shadow mode toggle (Stability/New/Off),
  stability/uniform toggle, save-state load, stage/FOV.
- **Pass/order mechanics:**
  - Precedence explicit: **freeze > 60 fps blend > live**, only in `kNew`; `kStability`/`kOff`
    keep the existing blend/live order. In `kNew` apply freeze on all pass types when active,
    independent of `WWHD_INTERP_SHADOW_SPLIT` / `split_blend_on()`; restructure the early-out
    at `interp_fx.cpp:4061`; capture only on exact/record passes (first record pass if session
    starts blended); never recapture in pass 2; if pass 2 precedes pass 0 in a step, use
    previous frozen tuple.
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

### Stage 4 — Kernel/filter/aliasing last (only if Stages 1–3 leave residual crawl, New mode only)

1. **Far blend threshold / repro straddle (conditional, move earlier if Stage 1 repro A/B
   still crawls):** `boxLimit = 2 + 1/strength` (`area_sample.h:1339`); with coarse strength
   1.5 at 1×, blend band starts ~2.17 and the recorded repro upper end is ~2.2. Use Stage 0
   histogram of blend-band share; if substantial, consider a fixed per-cascade kernel/threshold
   covering observed repro range without adding taps or changing far behavior globally; state
   the trade-off (branch-by-cascade only reintroduces far undersampling). Do not blindly widen
   boxes or restore P1 fixed-axis. **Mode gate:** generated only when `shadow_motion_fix()` is
   set (keyed by the §1.1 New key term); `kStability` keeps its current (post-LOD-removal)
   kernel and `kOff` is unchanged. Record both Stability and New variants in the shader
   template redistillation.
2. **Conservative min/max depth hierarchy — demoted to out-of-scope research for this plan.**
   It is a new subsystem (world alignment, image(s), fill passes/barriers, sampler compare,
   mask uniform channel—padding slots used by `shadow_rims`; kernel use between min/max and
   full-res PCF unspecified; cost not budgeted) and contradicts the simplicity rule. Only
   revisit if Stages 1–3 leave unacceptable grazing residual; do not re-add LOD/moments/VSM.
3. Leave mask blur chain/P1 unchanged (bounded `noblur` test in Stage 0 tells whether the
   screen-space blur chain is a driver; if it is, address it separately, not with wider taps;
   any such change is New-mode only and keyed like the kernel).

### Stage 5 — Verification, gates, definitions of done

- **Dev switches:** **Shadow mode radio** (permanent: Current stability / New default / Off,
  saved `switchShadowMode`; §1.1); temporary off-default not-saved switches `biasconst`,
  `biasRadiusCap`, analytic bias, plane-fit normal (only if gated), split/fade freeze (only if
  used), kernel threshold experiment (if used). Show developer options; temporary switches not
  saved, off default; new diag bits keyed; remove temporary switches after acceptance per §3
  (the radio and its three modes stay).
- **Mode acceptance:** `kNew` (default) must pass all checks and player confirmation; switching
  to `kStability` must reproduce today's stability (minus the removed LOD map) and `kOff` must
  reproduce today's stability-off path (`[shadow-filter]` logs mode + baseline/new flags; no
  new code path runs in Stability/Off). Verify radio click saves immediately, applies from the
  next shadow pass with variant invalidation and state clear, and logs the change; no saved
  key -> `kNew`; legacy `switchShadowStability=0/1` migrates to Off/New and is not
  rewritten; `switchShadowMode` survives restart.
- **Trace acceptance uses drawn values:** verify drawn splits/fades constant per step on normal
  walks in `kNew`, no `[shadow-crop]` ladder churn, branch histogram at repro/chainsaw/far,
  coverage live-vs-frozen not tautological, `[shadow-filter]`/`[shadow-bias]` logs clean (no
  `[shadow-lod]`), `[dk] clocks` stock.
- **Host tests (mandatory extraction):**
  - Split/fade freeze header with truth-table tests (band/dwell/jump/mode/`n`/ptr mismatch,
    ΔM/ΔF independence, anchor/base invariant, precedence freeze>blend>live, New-only gate and
    mode-toggle epoch reset).
  - Analytic bias C++ mirror + finite-difference random-plane/ortho matrix tests (texture-space
    rows, 1/texels, sign, floor-only degenerate, validity gating, crossfade alt-layer rows,
    mode gating); receiver rewrite application flag; update exact source-shape assertions/
    fixtures. `kStability`/`kOff` source-shape tests unchanged.
  - `shadow_crop_test` regression; `area_sample_test` LOD removal + all call signatures; mode
    predicate/legacy-key migration test (default New, legacy 0/1 mapping).
  - Offline compile actual shipped variant matrix (**three modes** × alloc/base/near widths ×
    receiverBias/uniform × diag-off; Shadow maps 0.5/1/2) 0 failed; `kTransVersion`; no stale
    LOD cache record; Stability and New variants distinct keys.
- **Performance:** Stage 1 measure default (`kNew`) + `demanding` scenes and scales 0.5/1/2 (LOD
  fill removed vs full-res wide kernel on `smax > 4`), and spot-check `kStability` (same except
  LOD removal) / `kOff` unchanged; Stage 2 ALU-only but measure mask shader register/code-size
  and frame time; Stage 3 CPU-only; Stage 4 threshold change stock-clock gate. Report verdict
  lines as printed; never inside-interval gains/losses.
- **Player/routes matrix:** **all three modes A/B via the radio** (New default must win/equal
  current stability on the staircase repro; Stability/Off regression check); Outset flat + low
  grazing walk/run/turn; **chainsaw-range middle (`smax 4–8`)**; **far horizon/lookout
  grazing**; slopes/stairs + doorway boom pull-in (split drift/fail-open); demo/event segments
  (Demo02/06/25 windows); GamePad map screen; TV and GamePad both; 30/40/60 fps interpolation
  (and `WWHD_INTERP_SHADOW_SPLIT` on/off); Shadow maps 0.5/1/2; `shadow_uniform()==0`; P1
  on/off; animated Link/palms/grass (no cache); near sharpness/contact/acne; far
  seam/caster lists; rollback checks (select Stability/Off).
- **Release/hygiene:** shader-template redistillation after mask source change
  (`update_shader_template.sh`, `attach_shader_template.sh pin`) **including both Stability and
  New mask variants**; remove temporary diag bits + `keyFor` terms + UI/debug rows together
  (keep the permanent mode key term and radio); rollback of split freeze also clears/
  invalidates the worker-cull launch snapshot (not just state clear). Fresh-install check: no
  `settings.ini` -> mode `new` internally, no key written at start, Dev tab hidden until `Show
  developer options`.

---

## 3. Mode radio, retained stability alternative, cleanup and exact mode predicates

Decision locked (2027-01-01): the new implementation is an **alternative** to the existing
shadow stability setting, selected by the saved Dev-tab radio of §1.1 (**Current shadow
stability** / **New: staircase motion fix** default / **Off**). All three modes stay permanently;
**do not flatten `shadow_stability()` or delete the legacy stability path** after acceptance.
During validation keep the radio and temporary stage switches; after acceptance remove only
the LOD map (Stage 1, all modes) and temporary diagnostics (`§5`). Keep player **Shadow maps**,
**Consistent shadow detail** and all perks. Fresh-install default changes only the shadow mode
to **New** (as requested); saved modes migrate as below. **Saved-off/on installs keep their
behavior:** `switchShadowStability=0` -> Off, `=1` -> Current stability, `switchShadowLod`
inert; state the migration/LOD removal in release notes/docs (precedent for removed keys).

| Item | Current gate/location | Disposition with the radio | Action/predicate |
|---|---|---|---|
| **Shadow LOD** (`switchShadowLod`, `shadowlod`, `WWHD_SHADOW_LOD`, LOD image/fill/shader/sampler slot4/binding/variant bit) | full list in Stage 1 (backend 1395-1587, 1612-1633, 211-216, 1642; draw 39,280,672-676,2727,2867-2868; shaders_dk 926,1397,1525-1538; dk_shaders.h 56,73-74; dk_surfaces.h 75; area_sample.h; settings/overlay/debug; docs) | Removed globally (owner constraint), not kept conditionally under Current stability; Off was already unaffected | Remove completely per Stage 1; keep `kKeyShadowLod` constant inert never-read (`settings_switch.h` precedent `switchShadowP1`); delete reader/debug/overlay/env; bump `kTransVersion`; template redistill; measured A/B incl. chainsaw/far horizon in both New and Current stability |
| Legacy **Shadow stability improvements** checkbox/setting | `renderer.cpp:92-94` atomic, `overlay_switch.cpp:531-543`, `debug_switch.cpp:455-459,654`, `settings_switch.cpp:310`, `switch_renderer.h`/`backend.cpp:2314-2322` | Replaced by the three-way radio but the legacy on/off *behavior* is retained as modes 1 and 3 | Add `ShadowMode` + `shadow_mode()`/`set_shadow_mode()`/`shadow_motion_fix()` and `switchShadowMode` (`"stability"`/`"new"`/`"off"`, default `"new"`); replace checkbox with radio (§1.1); `switchShadowStability` read-only migration (0->Off, 1->New, absent+no mode key->New); replace debug command with `shadowmode [stability|new|off]`; update docs/overlay. `shadow_stability()` becomes `mode != kOff` |
| `WWHD_SHADOW_STABLE=0` retail far-fit fallback | `interp_fx.cpp:3437-3466` (`stabilize_far_cascades` once_flag + env) | Unchanged dev-only env inside the shared stability baseline; not part of the radio | Keep as-is (call_once/pattern search/fail-open retail fit preserved); orthogonal to `shadow_mode()`; not removed |
| Static near-only 2x (shared baseline) | `surfaces.cpp:827`; memo Key field/equality/init `:867,870-876,895` | Shared by Current stability and New; Off keeps game scale | Keep `nearScale = shadow_stability() ? min(2, base*2) : base`; keep `shadowStability` in memo Key/memo equality/`:895`; no flattening. Add a `shadow_motion_fix()` key term only if a stage changes near sizing (none planned) |
| Receiver centre-depth/normal rewrite (shared baseline) | `shaders_dk.cpp:1497-1502`; `area_sample.h:735-832` | Shared by Current stability and New; still fail-closed; needed input for New bias/normal (Stage 2) | Keep `if (stability) rewrite...` with `stability = shadow_stability()`; thread its applied bool into `rewrite_shadow_area`; keep loud fail log; New-only analytic bias gated by `shadow_motion_fix()` + applied + valid (Stage 2) |
| Coarse/fixed box + stability-off single-compare path (shared baseline) | `area_sample.h:964-1403`; `shaders_dk.cpp:1497-1530` | Current stability and New keep fixed boxes/wide/near kernel (`coarse_box=true`); Off keeps the single-compare game path | Keep `const bool coarseBox = stability;` (not `true` unconditionally); keep `shadow_stability()` in mask key/arg; New-only kernel changes keyed by `shadow_motion_fix()`; bump `kTransVersion` for any source change |
| Fixed-world caster-bias reference vs near-relative fallback (shared baseline) | `interp_fx.cpp:3950-4001`; `shadow_bias.h:3-6` comment | Current stability and New use the fixed reference; Off keeps near-relative | Keep `fixedReference = shadow_stability()` (not `true`); keep `!shadow_uniform()` reset; update `shadow_bias.h:3-6` comment to modes |

**Exact mode predicate map (replace every "etc."):**
- `renderer.cpp:92-94`: replace `g_shadowStability` bool/`set_shadow_stability` with a
  `ShadowMode` atomic initialised to `kNew`, `shadow_mode()`/`set_shadow_mode()`,
  `shadow_stability() { return shadow_mode() != kOff; }`,
  `shadow_motion_fix() { return shadow_mode() == kNew; }`. Declare in `renderer.h`/
  `switch_renderer.h`; backend wrapper (`backend.cpp:2314-2322`) sets mode, invalidates
  variants, clears crop/split state, logs `[shadow] mode ...`; `shadow_lod*` helpers removed in
  Stage 1.
- `interp_fx.cpp:3643`: `uniformStability = shadow_uniform() && shadow_stability()` stays
  (Stability/New on, Off off); `:3644-3647` crop-state clear when `!uniformStability` stays.
- `interp_fx.cpp:3650`: `farCoverage = farActor && shadow_stability()` stays.
- `interp_fx.cpp:3950`: `fixedReference = shadow_stability()` stays.
- `surfaces.cpp:827`: `nearScale = shadow_stability() ? min(2, base*2) : base` stays; memo
  `Key` field/equality/init `:867,870-876,895` keep `shadowStability`.
- `shaders_dk.cpp:1395-1398`: keep the `shadow_stability()` key term (Stability/New on, Off
  off); remove the LOD key term in Stage 1; **add a `shadow_motion_fix()` key term** (or
  encode the 3-way mode) so `kNew`'s rewritten mask source never aliases `kStability`.
  `:1497`: `stability` bool stays `shadow_stability()`; `:1523`: `coarseBox` stays `stability`;
  `:1525` LOD args removed (Stage 1); new bias/normal/radius/kernel parameters emitted only
  when `render::shadow_motion_fix()`; `[shadow-filter]` log includes `mode new|stability|off`.
- `renderer.h:228`: `shadow_full_mask() = shadow_stability()` (P1 is always on in Stability
  and New, inert in Off; the P1 toggle, saved key read and debug command are removed);
  `:234` LOD helper removed (Stage 1).
- `renderer.h:216-221` comment/API updated to the mode semantics; `shadow_bias.h:3-6` comment
  updated (fixed reference in Stability/New, near-relative in Off).
- Settings/UI/debug: `settings_switch.h:49-50` keeps `kKeyShadowStability` as read-only
  migration and adds `kKeyShadowMode`; `settings_switch.cpp:310` reads `switchShadowMode` first,
  else legacy mapping (log it); `overlay_switch.cpp:531-561` radio + P1 checkbox (LOD row
  removed Stage 1); `debug_switch.cpp:455-459,654` `shadowmode` replaces `shadowstability`.
- Shader variant: Stability = baseline key bit on, motionfix bit off; New = baseline on,
  motionfix on; Off = both off. Never share a variant key between different generated sources.

**Kept (not redundant):** all current stability baseline features (near-only 2x, crop/holds/
anchor, near grid snap/depth hold, receiver rewrite, fixed boxes/wide/kernel, far coverage,
fixed caster-bias reference) in both Stability and New; new-mode-only Stage 2–4 fixes;
middle/far side/depth ladder hold + far coverage branch (with frozen splits diameter need
constant except FOV; existing ladder/headroom handles it; do not freeze at worst-case max need);
host-texel origin snap (`dimFixed`/quantizeDown) + full-slice crop geometry; near mode-1 extent
hold/grid snap/depth hold; **P1 final-resolution mask chain** (always on with the stability
baseline; `shadow_full_mask() = shadow_stability()`; no toggle); 60 fps split/fade interpolation
(`WWHD_INTERP_SHADOW_SPLIT`, hooks `027987BC`/`027FB678`, `SplitRec`) and exact-cull camera
copy (`kFixShadowCam`, `WWHD_INTERP_CULL_ALL_CAMS`); the three-way mode radio itself;
`shadow_trace`/logs.

**Cleanup only (after acceptance):** Shadow LOD map/code/keys/UI per Stage 1; temporary
testing switches and their `keyFor` terms/UI/debug rows together (`biasconst`,
`biasRadiusCap`, probe histogram, any temporary freeze/kernel toggle, `shadowdiag` temporary
bits if only for this work); never remove the mode radio, `shadow_stability()` baseline or
`shadow_motion_fix()` paths.

---

## 4. Gap/completeness checklist (decisions locked)

- [x] **Diagnosis table** mechanism × repro activity; LOD parity/radius/clamp/wide-rotation
      marked non-repro; blur chain added with `noblur` decision; citations corrected; texel size
      to be measured from trace; sun trace from shadow camera incl. day/night stale case.
- [x] **Shadow mode radio (§1.1/§3):** three choices in requested order (Current shadow
      stability / New default / Off); saved `switchShadowMode` values `"stability"`/`"new"`/
      `"off"`, default New; legacy `switchShadowStability` 0->Off, 1->New read-only
      migration; `shadow_mode()`/`set_shadow_mode()`/`shadow_motion_fix()` +
      `shadow_stability()` = baseline (Stability+New); Dev radio replaces checkbox,
      `shadowmode` debug command replaces `shadowstability`; live change invalidates variants,
      clears crop/split state, logs; `shadow_stability()` baseline sites and P1/`shadow_uniform`
      semantics unchanged (no flattening/deletion of stability path); Shader key has baseline +
      motion-fix terms; both Stability/New mask variants in template.
- [x] **Stage 0 trace:** mode radio implemented first with default New identical to today;
      drawn-values note from hooks/pass2; anchor/depth threaded; near C rows;
      shadow pass number; probe-variant histogram spec (uniform derivatives, sparse pixels,
      multiple views); diag bit plumbing + byte-identical-off constraint for no version bump;
      `[shadow-filter]`/trace include mode.
- [x] **Stage 1 LOD:** complete deletion list incl. `g_lodLogged`, startup load/log,
      begin_frame call, sampler array `d[5]→d[4]` only (reserved 16/1024 unchanged),
      `g_lastShadowMap`, `sunShadowMask` decision, glob CMake note, settings key precedent,
      docs lines, scale/painted-frame cost table, chainsaw/far-horizon A/B + abort criterion,
      perf default+demanding/scales, template redistillation, cross-surface LOD hazard noted;
      LOD removed for all modes (Stability loses it too; Off unaffected).
- [x] **Stage 2 bias (New-mode only under `shadow_motion_fix()`):** `biasconst` separate from
      wide-branch radius cap; near legacy; coarse-only analytic; normal/valid plumbing through
      Wide/WideD; layer row selection `6+4*layer`; texture-space rows/`1/texels`; relative
      determinant; floor-only degenerate; rewrite-applied+valid gating with legacy fallback;
      C++ mirror finite-difference test; Stability/Off keep legacy Jacobian source;
      plane-fit fetch count/weights/fallback/kill criterion tied to `normaloff`.
- [x] **Stage 3 split/fade (conditional, New-mode only under `shadow_motion_fix()`):** extracted
      header/truth-table tests; per-surface state; precedence freeze>blend>live (in New only);
      record-capture eligibility; pass-2 substitution in
      `02736C10`; fade tuple capture at `027FB678` (not derived); fail-open readable state +
      concrete epochs (including mode toggle); FOV/need recapture decision;
      non-tautological live-vs-frozen coverage; independent ΔM/ΔF bands; cull function identity
      resolution + launch snapshot mechanism; Stability/Off keep existing blend/live.
- [x] **Stage 4 (New-mode only):** threshold/blend trade-off with histogram gate (conditional
      earlier); min/max hierarchy demoted out of scope research; blur/P1 unchanged; Stability
      keeps current post-LOD kernel, both variants in template.
- [x] **Stage 5:** mode acceptance + migration/default checks; drawn trace acceptance in New;
      routes incl. all three modes, chainsaw/far horizon/slopes/doorway
      demos/GamePad map; perf scenes/scales (New default + Stability/Off spot checks);
      mandatory extraction + mirror tests; variant matrix offline compile across three modes;
      template redistillation incl. both variants; temporary-diag cleanup; worker rollback;
      fresh-install no-key default New.
- [x] **§3 mode retention/cleanup:** all `shadow_stability()` baseline sites kept with mode
      semantics; P1 always on with `shadow_stability()`; `WWHD_SHADOW_STABLE` call_once
      preserved; legacy saved-off/on behavior preserved via migration; LOD removal table
      complete; kept list explicit; no flattening/deletion of stability path.
- [ ] **Open console measurements before code cuts:** radio A/B New vs Current stability at
      repro; Stage 0 trace proves which continuous variable drives repro; branch histogram at
      repro/chainsaw/far decides Stage 4.1; `biasconst`/`noblur`/`normaloff` results decide
      Stage 2.2/2.3; split/fade drift at slopes/doorways decides Stage 3; `027C93A8` actual
      function/args resolved from build/gen before Stage 3 cull work; `shadowlod 0` A/B at
      chainsaw/far in both New and Stability decides Stage 1 abort/retune.

---

## 5. Summary

The new staircase-motion implementation is a **default third alternative to the current shadow
stability setting**: a saved Dev-tab radio selects **Current shadow stability** / **New:
staircase motion fix (default)** / **Off** (`switchShadowMode`, legacy `switchShadowStability`
migrated 0->Off, 1->New, absent->New). Both Stability and New run the shared
`shadow_stability()` baseline; only New runs this plan's fixes behind `shadow_motion_fix()`.
The existing stability path is never flattened or deleted; Off stays today's stability-off
game path; P1, Consistent shadow detail, Shadow maps and the existing LOD removal are as
specified. Implement and measure the radio first with New identical to today, then simplify
and measure: remove the min-depth Shadow LOD map completely for all modes (latent parity bug,
image/fill/2 barriers, sampler/variant plumbing; not the recorded-repro driver, and net perf
must be measured because `smax > 4` pixels return to the full-res wide kernel), trace drawn
values/branch activity, and test `biasconst`/`biasRadiusCap`/`noblur`/`normaloff` in New before
building anything. Add only what the measurements indict: wide-branch radius cap and, only if
indicated, a coarse-kernel view-space analytic centre bias from existing matrix rows + post-
rewrite normal with strict legacy fallback and floor-only degenerate handling (near stays
legacy), New-mode only. Freeze splits/fades only if trace shows drift, implemented across pass
0/pass 2/env fades, per-surface, fail-open on demos/events/cuts, with cull alignment resolved
from the real recompiled function, New-mode only. Handle kernel/far-threshold last if repro
still crawls, New-mode only; min/max hierarchy out of scope. No moments/VSM/float, full-res
mask, wide/adaptive taps, temporal, P0 group, split default hold, pixel cache, screenshots,
`decomp/` edits, or other default changes; all new fixes gated by the mode radio and temporary
Dev switches, host tests, drawn-value traces, stock-clock perf and player confirmation in all
three modes.
