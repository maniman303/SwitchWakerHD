# Shadow shimmer pivot: audit findings and implementation-ready ablation plan

Status: **diagnostic build implemented, console verification in progress (2026-12-25)**.
Bits 0-6 are implemented as dev-only switches; default `0` is the shipped picture. Bit 7
(mask target resolution) remains deferred per section 2.5. The previous step recorded the
audit and ready plan; the implementation record below records what actually landed and the
console checks so far.

Related:
[shadow-stabilization-plan.md](shadow-stabilization-plan.md) (gate history and
stop-at-each-gate rule),
[shadow-system.md](shadow-system.md) (current pipeline reference),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md).

## Implementation record (2026-12-25)

- **Switches (two existing shared options, no new checkbox):**
  - **Stability bits** (`lookup-single` 0x08, `lookup-3x3` 0x10, `lookup-footprint` 0x20,
    `middle-2x` 0x40) require the Dev tab option **Shadow stability improvements**
    (`render::shadow_stability()`, saved `switchShadowStability`, behind **Show developer
    options**, debug server `shadowstability [0|1]`).
  - **Continuity bits** (`receiver-own` 0x01, `normal-off` 0x02, `normal-clamp` 0x04) require
    **Consistent shadow detail** (`render::shadow_uniform()`, saved `switchShadowUniform`,
    the shared shadow continuity option, debug server `shadowuniform [0|1]`).
  - `render::shadow_ablate()` returns the active mask filtered by both options (each group is 0
    while its option is off); `render::shadow_ablate_requested()` returns the stored bits,
    exposed for the Switch through `gfxsw::{shadow_ablate,shadow_ablate_requested,set_shadow_ablate}`.
    `WWHD_SHADOW_ABLATE` parses numeric or names at start; `raw shadowablate [bits|names]` and
    `raw shadowablate status` toggle/report it live (status shows active vs stored and names
    the gates when inactive). Diagnostic only, never saved. The bits live in
    `runtime/src/gfx/shadow_ablate.h`; the bit 7 name is reserved for the deferred
    mask-resolution stage.
- **Version/key:** `kTransVersion` is 37; the sun-mask key includes `middlePixels` and
  `render::shadow_ablate()`. Mask-affecting changes call `invalidate_shader_variants()`.
  (37 is the shape-check fix below; 36's cached `normal-clamp` record had been translated before
  the filter rewrite matched it.)
- **Receiver bits (0-2, continuity):** `rewrite_shadow_receiver` in `area_sample.h` applies
  `detail::shadow_receiver_own` (shared `wwhdOwnDepth`/`wwhdOwnNormal` helpers, no depth key)
  and/or rewrites the `PV0ix = floatBitsToInt(20.0 * intBitsToFloat(R2i.w));` line to
  `PV0ix = 0;` or `PV0ix = floatBitsToInt(min(20.0 * intBitsToFloat(R2i.w), 2.0));`, all on a
  copy and fail-closed. The anchors accept both the strict decompiler `mul_nonIEEE1`/
  `mul_nonIEEE` spelling and the plain saved-mask spelling. The `rewrite_shadow_area` lookup
  shape check accepts the clamped form (found and fixed during console verification).
- **Lookup bits (3-5, stability):** baked booleans in the generated mask (`wwhdLookupSingle`,
  `wwhdLookup3x3`, `wwhdForceFootprint`); the default `0` path emits byte-for-byte the legacy
  kernel source. `lookup-single` returns the single 2x2 compare after the receiver bias;
  `lookup-3x3` returns the fixed 3x3 box for every layer; `lookup-footprint` skips the coarse
  box/blend above `smax > 0.5` and runs the SVD tap kernel unchanged (smax <= 0.5 still
  collapses to single/box).
- **Middle-2x (bit 6, stability):** `render::shadow_middle_map_pixels()` / three-argument
  `set_shadow_layer_pixels` (base/far, near, middle), pure scale rules in
  `shadow_ablate::layer_scales` (`surfaces.cpp`), per-layer width ratios/configs in
  `rewrite_shadow_area` (legacy two-way source when middle == far and near == allocation;
  three-way `wwhdShadowKernelNear/Middle/Far` when either differs), per-layer crop-origin snap
  (middle vs far contexts) and bias slope scaling in `interp_fx.cpp`, and `midPx` in the
  `shadowtrace` `B` row.
- **Console checks so far (2026-12-25, session after deploy):** the build is deployed with
  stability bits under **Shadow stability improvements** and continuity bits under
  **Consistent shadow detail**.
  Baseline read
  `[shadow-filter] ... middle 1024 px ..., far 1024 px ...`, `2 calls rewritten`, `32285
  bytes` (same as the shipped mask) and `0 failed` shaders. Toggling single bits: bit 0
  (`receiver-own`) produced 35116 bytes with 2 calls rewritten and matched anchors; bit 1
  (`normal-off`) produced 32242 bytes, 2 calls, 0 failed; bit 3 (`lookup-single`) produced
  32918 bytes, 2 calls, compiled in 577 ms, 0 failed. Bit 2 (`normal-clamp`) initially exposed
  the lookup shape-check bug above (0 calls, 19548 bytes), and the stale 36 cached record
  reused the old source; after the fix and `kTransVersion` 37 it produced 32295 bytes, 2 calls
  rewritten, compiled (2560 ms, 0 failed), with `ablate 0x4 (normal-clamp)` logged. In the
  loaded Outset village benchmark state (`bench load outset_village`, clock frozen 200):
  baseline 37 again read 32285 bytes; bit 4 (`lookup-3x3`) produced 32918 bytes, 2 calls,
  compiled (787 ms, 0 failed); bit 5 (`lookup-footprint`) produced 32918 bytes, 2 calls,
  compiled (2566 ms, 0 failed); bit 6 (`middle-2x`) produced 35933 bytes, 2 calls,
  `[shadow-map] shadow maps: near 2048, middle 2048, far 1024, image 2048`,
  `[shadow-bias] split map widths: near 2048 middle 2048 far 1024, middle slope 0.311 far
  slope 0.155`, and compiled (4871 ms, 0 failed). All of those earlier checks had both
  **Shadow stability improvements** and **Consistent shadow detail** on. Final two-gate check
  in the Outset village state with stored `0x41` (`receiver-own+middle-2x`):
  `shadowuniform 0` gave active `0x40 (middle-2x)`, `[shadow-filter] ... ablate 0x40
  (middle-2x), 32241 bytes` with crossfade/receiver bias off, 0 failed; `shadowstability 0`
  (uniform still off) gave active `0x0`, map near/middle/far 1024/1024/1024 and filter
  `28581 bytes` with coarse box off, 0 failed; `shadowuniform 1` (stability still off) gave
  active `0x1 (receiver-own)`, filter `35104 bytes`, `ablate 0x1`, 0 failed; `shadowstability
  1` restored active `0x41`, middle 2048, 0 failed; `shadowablate 0` returned baseline. The
  console is left in the Outset village state with `shadowablate 0`, both shared options on,
  ready for the player's visual A/B judgments.
- **Redundant stubs cleaned:** removed `hook_027C9AFC` and `hook_027F1088` from
  `interp_fx.cpp` (the current `build/gen` defines `f_027C9AFC`/`f_027F1088` directly and
  never calls those hooks). `hook_02737D54`, `hook_02736390` and `hook_027984FC` remain
  because the current `build/gen` still calls them; `hook_0278FF3C` keeps its trace behavior.
  Do not remove the remaining stubs until `build/gen` is retranslated.
- **Tests/build:** `area_sample: ok` (parser/names, receiver-own both anchor spellings,
  normal-off/clamp, fail-closed, lookup bits, 3-way middle/far widths and config, clamp shape)
  and `shadow_crop: ok` (per-layer scale helper); pinned NRO built (`built
  build\switch-dk\wwhd.nro`), deployed (`crc32 ok`).

## 1. Why the Dec 23-25 stabilization work had small visible impact

The recent fixes corrected real defects, but they are **shadow-map-state** fixes, not
per-pixel edge-reconstruction fixes:

| Recent work | What it changes | What it cannot change |
|---|---|---|
| Full-slice mode-2 crop + side/depth holds + grid anchor | map projection size/centre/depth stops stepping with camera | receiver lookup jitter or screen-space aliasing |
| Near mode-1 x/y extent/grid/depth holds | near map stops rescaling/sliding | mask 960x540 sampling, normal offset, PCF reconstruction |
| Fixed world-space constant caster bias + 2-LSB D16 receiver floor | removes bias/acne breathing on flat/coarse maps | edge aliasing, receiver position jitter |
| Far depth-span hold, far world casters/bias alignment | stabilizes far map and middle→far consistency | edge flicker on near/middle thin shadows |
| Near/middle mask crossfade | hides cascade-switch seam | map magnification or screen-space edge boil |

Trace evidence already confirms map-state is static: in the 203-row Outset turn trace after
the depth-span/far fixes, near/middle/far `cp0`, `cp5`, `cp10` each had one unique value per
context.

### 1.1 The anti-aliasing kernel is mostly inactive at shipped Default resolution

Current Default Original map sizes are **near 2048, middle 1024, far 1024** (allocation
2048x2048x3). At Outset village:

- middle crop side ≈ **4466.7** world units -> middle world texel = `4466.7 / 1024 = 4.36`
  world units;
- the only quantified failure view (old Continuous+ 4608 map, side 10623.71) had a
  **4.21 host-texel footprint** per 960x540 mask pixel, i.e. `4.21 * (10623.71 / 4608) =
  9.71` world units per mask pixel;
- at Default middle this is `9.71 / 4.36 =` **2.23 host texels/mask pixel**; at the same
  trace's good angle (`2.19` texels on the 4608 map = `5.05` world units) it is **1.16
  host texels/mask pixel**.

Mask lookup branch conditions (`runtime/src/gfx/area_sample.h`):

- near layer: `smax <= 2.0` -> the game's single hardware 2x2 compare;
- coarse layers (middle/far): `smax <= boxLimit - 0.5`, where
  `boxLimit = 2 + 1/strength = 3` for the 1024 filter config -> **`smax <= 2.5` returns the
  fixed 3x3-host-texel box**;
- the v2 footprint-aware SVD/tap kernel only runs above those thresholds.

Therefore at the captured Default failure view (**2.23** and **1.16** host texels/pixel):

- the footprint-aware kernel is **not used** on the middle cascade;
- the middle cascade runs only the fixed **3x3 box** (four bilinear compares at ±0.5 host
  texel, total support ±1.5 texels);
- the near layer uses a single 2x2 compare for footprints ≤2 texels.

The v2 kernel was measured and tuned at 4.21 texels/px on the removed 4608-map modes; the
shipped Default configuration does not exercise it. That is why near fixes and bias/crop
holds can be log-correct while visible shimmer changes little. It also explains why
**Shadow maps: High** (middle/far 2048, world texel 2.18) visibly helps: it changes the
actual texel resolution/reconstruction regime.

### 1.2 The receiver lookup is still view-dependent

The sun mask (`PS 44D3BF00`/`2112` bytes) is a **960x540** screen-space pass over the
1280x720 scene. For each mask pixel it:

1. gathers a 2x2 scene-depth neighbourhood;
2. reconstructs a single receiver using the **farthest of the four gathered depths**;
3. rebuilds a normal from that gathered depth/ray data;
4. moves the lookup along that normal by the game's
   `20 * (1 - |N.L|)^9` world units — up to **20 world units = ~4.6 middle texels**;
5. selects a cascade and samples the shadow map.

A fixed world point therefore gets a different reconstructed receiver position/normal as
the camera translates/rotates, because the 2x2 depth quad and the farthest-depth choice
change. On smooth ground at moderate angles the offset is tiny (`~0.0014` world units in
the captured flat trace), but at rough/sloped/grazing surfaces the `(1-|N.L|)^9` term
amplifies normal error and can move the lookup by a fraction of a texel to several texels.
A shadow edge that is only 1-2 shadow texels thick turns that movement into boil/flicker.

The codebase already has a robust own-depth/own-normal path
(`wwhdOwnDepth`/`wwhdOwnNormal`, `detail::shadow_key` in `runtime/src/gfx/area_sample.h`),
but it is used **only for the optional depth-aware shadow-blur twins**
(`shadow_edges`/`shadow_rims`, Vulkan/Metal path), not for the primary mask lookup.
The primary mask still uses the game's farthest-of-four gather and noisy normal.

### 1.3 Instrumentation gap

`shadowtrace` (`runtime/src/shadow_trace.cpp`) records CPU projection/crop ranges, Link and
camera transforms, cascade modes/matrices and fade/light fields. It does not record:

- which mask lookup branch actually executed (`single`, `3x3 box`, `footprint taps`);
- reconstructed receiver depth/normal or the normal-offset magnitude;
- a screen-space/mask comparison of two builds.

So recent changes were judged by whole-scene visual impression after bundling multiple
edits, with no measurement of each mechanism's share. The map-state traces looked good
while the dominant visible artifact was untouched.

## 2. Ready ablation build (one diagnostic build, independent switches)

Goal: quantify the visible contribution of each stage before investing in a fix. All
switches are **test-only Dev controls** (environment + debug server; optional Dev-tab row
behind **Show developer options**), off/default = current shipped behavior. They must not
change fresh-install defaults or saved player settings.

### 2.1 New dev lever API

Add a single dev-only ablation mask with named bits (or an enum), not a player option:

- `WWHD_SHADOW_ABLATE=<hex>` at start (environment, read in `runtime/src/gfx/renderer.cpp`
  alongside `shadow_uniform`/`shadow_stability`) and
  `raw shadowablate [hex|name]` in `runtime/src/platform/debug_switch.cpp`.
- Internal storage: `std::atomic<uint32_t> g_shadowAblate` in
  `runtime/src/gfx/renderer.cpp`, accessors `shadow_ablate()` / `set_shadow_ablate()` in
  `runtime/src/gfx/renderer.h` and `switch_renderer.h`.
- Changing a bit that affects the mask source calls `invalidate_shader_variants()` (same
  path as `shadow_uniform`); changing a map width/resolution calls the existing wanted-scale
  invalidation/surface epoch path.
- Add the mask-relevant bits to `shaders_dk.cpp`'s `keyFor` mask hash (next to
  `uniform`/`stability` bits, lines ~1369-1377) and bump `kTransVersion` (currently 35).
- Log the active mask once at start/change:
  `[shadow-ablate] mask 0x... ...` so runtime logs identify the build state.

Proposed bits (first diagnostic build):

| Bit | Name | Effect |
|---:|---|---|
| 0 | `receiver-own` | primary mask uses `wwhdOwnDepth` + `wwhdOwnNormal` (existing helper logic, no twin scale) instead of farthest-of-4 depth + gathered normal |
| 1 | `normal-offset` | bit set = disable the game's normal offset in the mask (`PV0ix = 0` replacement; diagnostic only) |
| 2 | `normal-clamp` | cap the normal offset scalar at a small value (start 2 world units) while keeping its direction |
| 3 | `lookup-single` | force the mask lookup to the game's single compare (`wwhdShadowKernel` returns `texture(t,p)` for every layer) |
| 4 | `lookup-3x3` | force the fixed 3x3 coarse box for all layers/pixels (regardless of `smax`) |
| 5 | `lookup-footprint` | lower the footprint-kernel trigger (`boxLimit`/threshold to ~0.5) so the SVD overlapping-tap kernel runs at typical Default footprints; log branch indirectly via resulting shader bytes |
| 6 | `middle-2x` | render middle cascade at 2048 inside existing 2048 allocation (far stays 1024); requires per-layer widths below |
| 7 | `mask-res` | (second diagnostic stage; see 3.3) scale the mask target to 1280x720 |

Do not combine unrelated bits in a run; check combinations one bit at a time. Bits 0/1/2
and 3/4/5 are orthogonal and can be tested singly against baseline `0`.

### 2.2 Implementation of `receiver-own` (bit 0)

Reuse the proven `shadow_key` helper code in `detail` (`runtime/src/gfx/area_sample.h`):

- Factor the injected GLSL helpers (`wwhdViewZ`, `wwhdOwnDepth`, `wwhdOwnEdge`,
  `wwhdOwnNormal`) out of `detail::shadow_key` so the same source can be inserted into the
  primary mask. The primary mask is 960x540 and scene depth 1280x720; the existing helper's
  `kShadowTwinScale = 0.75` conversion (`gl_FragCoord.xy / 0.75`) maps the mask fragment to
  the scene pixel grid exactly as the twin does, so no new scale needs invention.
- In `rewrite_shadow_area` (or a new `rewrite_shadow_receiver(src, bits)` called right
  before the filter rewrite in `shaders_dk.cpp` translate), when bit 0 is set:
  - replace the farthest-depth line
    `R2i.z = floatBitsToInt(mul_nonIEEE1(...backupReg1i..., -uf_remappedPS[0].x));` with
    `R2i.z = floatBitsToInt(wwhdOwnDepth(textureUnitPS0, uf_remappedPS[0].x, uf_remappedPS[0].y));`
    (exactly the replacement used in `shadow_key`);
  - after the normal normalization line
    `R126i.z = ...mul_nonIEEE(...R126i.z..., PS0i);`, insert the existing own-normal block
    calling `wwhdOwnNormal(textureUnitPS0, uf_remappedPS[0].x/y, passParameterSem0.xy,
    R1i.xy, R2i.xy, current_normal)` and write back to `R127i.x/R127i.y/R126i.z`.
- Do not touch the twin path; `shadow_edges` twins keep their own translation. For the
  primary mask, bit 0 replaces the receiver only; the normal offset, cascade selection,
  crossfade and filter path stay the same.
- Fail closed: if either exact source anchor is absent or out of order, leave source
  untouched and log `[shadow-ablate] receiver-own: mask shape not matched`.
- Bits 1/2: replace the mask line computing `PV0ix = 20.0 * R2i.w` with `0.0` (bit 1) or
  `min(20.0 * R2i.w, 2.0)` (bit 2), exact-string rewrite with fail-closed log.
- Test in `runtime/tools/area_sample_test.cpp`: generated source contains
  `wwhdOwnDepth`, `wwhdOwnNormal`, no duplicate helper definitions, normal-offset
  replacement anchors match, and invalid mask shape returns 0/unchanged.

### 2.3 Implementation of lookup ablation bits (3/4/5)

Pass a small `ShadowLookupAblate` flag set into `rewrite_shadow_area` (default 0); bake
the selected mode into the generated GLSL helper constants (so the same kernel source is
used, just thresholds changed):

- bit 3 (`lookup-single`): generated `wwhdShadowWide`/`WideD` call `texture(t,p)` directly
  (or bake a flag that makes each kernel return `texture(t,p)` at the top);
- bit 4 (`lookup-3x3`): make the kernel return `wwhdShadowBox(t,p,ts)` for every layer and
  every `smax` (bypass single/line branches);
- bit 5 (`lookup-footprint`): pass `force_footprint = true` and lower the branch threshold
  so the existing SVD overlapping-tap kernel runs for `smax > 0.5`; do not alter the
  actual tap math/strength; for `smax <= 0.5` it still collapses to single/box. This tests
  whether the kernel's shape at current Default footprints helps or hurts.
- Include the ablation bits in the mask variant key and `kTransVersion`; translation
  logs must print the active ablation flag and resulting mask byte size.
- Update `area_sample_test` for each generated-source variant and fail-closed behavior.

### 2.4 Middle-map 2048 ablation (bit 6)

Current allocation is already 2048x2048x3 at Original (because of near-only 2x), so
middle-2x adds **no VRAM**, only middle-pass fill. Plumbing needed:

- `renderer.h/cpp`: add `shadow_middle_map_pixels()` and set it alongside
  `set_shadow_layer_pixels`; current `shadow_base_map_pixels()` means middle/far; split
  into `middle_pixels` and `far_pixels` while keeping old getter for compatibility (used by
  `shadow_bias.h`, `interp_fx.cpp`, `shaders_dk.cpp`, `shadow_trace.cpp`).
- `surfaces.cpp::wanted_scale_uncached`: when bit 6 is set, middle scale = `min(2,
  base*2)` (at Original base1 -> middle 2048), near same as now (2048), far = `base`
  (1024), allocation = max(near, middle, far)=2048; include ablation bit in the wanted
  scale memo key (already includes `shadow_stability`; add bit) and invalidate shader
  variants/log `[shadow-map] ... middle ...`.
- `deko/draw.cpp` already selects `render::shadow_layer_scale(depthSlice)`; change
  `shadow_layer_scale` to return near/middle/far widths.
- `shaders_dk.cpp::translate`: nearFilter uses nearPixels; add middleFilter from
  middlePixels and farFilter from basePixels, with separate coarse UV ratios
  (`middle/alloc`, `far/alloc`) and pass all three into `rewrite_shadow_area`. The mask
  needs a 3-way layer dispatch (`p.z <= 0.5` near, `p.z <= 1.5` middle using middle
  config/ratio, else far using base config/ratio). Keep the single coarse path unchanged
  when middle == far.
- `interp_fx.cpp` snap/bias scaling: mode-2 origin snap for middle/far uses their own
  layer width; `update_shadow_bias_scales` metric widths use middlePixels for slice1 and
  basePixels for slice2; fixed units/slope formulas use each layer's width. Keep the old
  behavior when ablation off.
- `shadow_trace` `B` rows: add `midPx` beside `nearPx`/`basePx`.
- Tests: pure width/helper tests in `shadow_crop_test` and generated-source tests in
  `area_sample_test` for middle 2048/far1024; verify log `[shadow-map]` and no failed
  shaders.

### 2.5 Mask-resolution stage (bit 7; second stage, after 2.2-2.4)

Only if the first ablation points to screen-space mask sampling:

- Identify the sun mask and its blur-chain targets (960x540 light buffer G/mask, 240x135 /
  480x270 steps) in deko's target sizing path (`runtime/src/gfx/deko/surfaces.cpp`,
  `target_scale`-like logic used for `Full-size torchlight`/AO). Add a dev-only target
  scale of `4/3` for the mask/light-buffer chain so the primary mask renders at 1280x720
  (with the chain scaled consistently), keeping guest shaders' normalized coordinates.
- Verify `uf_tex0Scale`/`wwhdGatherRay` still sample the scene depth correctly and that
  the blur chain's mip sizes and material sampling scale match. Check rendered logs for
  target sizes and 0 failed shaders. This is a larger plumbing change; do not start until
  bits 0-6 show screen-space aliasing is the remaining share.

## 3. Measurement protocol (when console is available)

For each ablation run use the same saved reference state/scene and camera pose where the
player sees bad shimmer:

1. Deploy the diagnostic build (`build/switch-dk/wwhd.nro` via pinned toolchain), verify
   `crc32 ok`, `[dk] clocks` stock (CPU 1020 / GPU 384 / memory 1331), 0 failed shaders.
2. Start with `raw shadowablate 0` (baseline). Confirm the shimmer is visible.
3. Toggle one bit at a time with `raw shadowablate <bitmask>`; wait for shader/variant
   invalidation/log, then ask the player for a relative judgment:
   - unchanged / slightly better / clearly better / gone / worse.
   - For receiver bits 0/1/2 also watch for new artifacts (halo lines at silhouettes,
     detached shadows, changed shadow shape).
4. Record `[shadow-ablate]`, `[shadow-filter]` mask bytes, `[shadow-map]` widths, GPU pass
   timings (`shadow`, `shadow clear`, `draw 960x540`), and 0 failed shaders in a log.
5. Control: `raw shadowstability 0/1` and `raw shadowuniform 0/1` on the baseline; if the
   player sees little/no difference, map-state fixes are confirmed non-dominant.
6. Stop as soon as one mechanism explains the majority; do not bundle further fixes.

Expected diagnostic decision tree:

- **Bit 0/2 changes the artifact a lot** (receiver-own / normal-offset/clamp):
  -> primary-mask receiver reconstruction/normal offset is the root cause; implement the
  robust receiver path permanently (below).
- **Bit 4/5 or existing `raw shadowscale 2` changes it a lot** while bit 3 does not:
  -> sampling/filtering/resolution in the Default magnified regime is the root cause;
  implement middle-2x or a magnitude-aware filter that actually runs at smax 1-2.5.
- **Bit 7/mask scale changes it a lot**:
  -> screen-space mask resolution/aliasing is the root cause; implement scaled mask chain.
- **Few/no bits change it**:
  -> re-check test scene/capture; do not add more bias/crop/far work; look at caster/content
  or mask post-chain with a capture.

## 4. Ready implementation plans after ablation chooses a winner

### 4.1 Primary-mask own-depth/own-normal receiver (highest expected win if bit 0/2 works)

- Keep `wwhdOwnDepth`/`wwhdOwnNormal` in `area_sample.h` as shared helper source; apply it
  to the primary shadow mask behind a Dev option (new `switchShadowReceiver` or fold into
  `Shadow stability improvements` with a logged subflag; default on only after player
  accepts). Keep `shadow_edges` twin behavior unchanged.
- Update `area_sample_test` and `kTransVersion`; log
  `[shadow-filter] ... receiver own`; verify no silhouette halo/detached shadow and
  compare GPU cost (mask pass is one 960x540 draw).
- If own-normal alone is insufficient but bit 1/2 shows normal offset is causing jitter,
  clamp/scale the normal offset using the stable own normal (cap e.g. 2 world units, or
  fade it with a robust grazing measure) rather than disabling the game's penumbra
  uniformly; test terrain slopes and silhouettes.

### 4.2 Middle-cascade 2048 in existing allocation (if resolution is the dominant win)

- Implement the per-layer middle/far split in section 2.4 as a permanent dev-gated
  option first; measure fill/GPU cost and 30 fps at Outset village/grass with the console
  GPU pass log and stock clocks. If cost is acceptable, make it default under the
  stability or a new player-visible option as appropriate; if not, keep mask-only or
  filter-based fix.
- Do not rely on full High (both middle/far and near already 2x) unless cost is measured
  acceptable.

### 4.3 Screen-space mask resolution (if bit 7 wins)

- Scale the mask/light-buffer chain to output resolution using the renderer target-scale
  infrastructure, preserving the blur chain's ratios and `uf_tex0Scale` gather math;
  gate behind a Dev switch; measure GPU cost and 0 failed shaders.
- If mask scaling is too expensive, try a cheaper higher-quality reconstruction of the
  mask at material sample time (edge-aware upscale) only after measuring.

### 4.4 Temporal stability (fallback only)

- Do not start with temporal accumulation. If spatial receiver/filter/resolution fixes
  still leave thin-edge shimmer, add a dev-only temporal mask accumulation with camera
  motion reprojection and cut rejection; measure ghosting and 30/60 fps behavior. This is
  a fallback, not the first implementation.

## 5. Verification checklist / file map

Files for the diagnostic build:

- `runtime/src/gfx/renderer.{h,cpp}`, `runtime/src/gfx/switch_renderer.h`: ablation atomic
  getters/setters; new middle map width accessor; mask scale claim if added.
- `runtime/src/platform/debug_switch.cpp`: `shadowablate` debug command; optionally a
  Dev-tab row behind Show developer options (not saved).
- `runtime/src/gfx/area_sample.h`: receiver rewrite (`wwhdOwnDepth`/`wwhdOwnNormal`
  shared source), normal-offset replacement bits, lookup force bits, per-layer middle/far
  filter configs; fail-closed shape checks.
- `runtime/src/gfx/deko/{shaders_dk.cpp,surfaces.cpp,draw.cpp}`: mask variant key and
  translation flags; per-layer widths/scale; middle 2048 allocation/logging; mask target
  scale stage.
- `runtime/src/interp_fx.cpp`: per-layer map widths in crop snap and bias scaling.
- `runtime/src/shadow_trace.cpp`: `midPx` and `[shadow-ablate]` state in trace/logs.
- `runtime/tools/area_sample_test.cpp`, `runtime/tools/shadow_crop_test.cpp`: generated
  source variants, own-depth/normal anchors, 3-way layer widths, fail-closed cases.
- Docs: `docs/shadow-system.md` (current pipeline/known limits update),
  `docs/shadow-stabilization-plan.md` (link/status), this page.

Acceptance for the diagnostic phase:

- Host tests pass (`area_sample: ok`, `shadow_crop: ok`), pinned native build
  `built build\switch-dk\wwhd.nro` exit 0, deploy `crc32 ok` when console returns.
- Every ablation bit compiles with 0 failed shaders and logs its active state/resolved
  branch; baseline `0` reproduces the shipped look.
- Player records one relative judgment per bit at the agreed failure view; decision tree
  in section 3 selects the single next implementation. No piled-up fixes before that.
