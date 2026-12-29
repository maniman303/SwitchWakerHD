# Sun shadow system rewrite: world-stable, prefiltered middle/far shadows

Status: **failed experiment, 2026-12-29 — implemented as P3 and removed.** The P3 middle/far moment
shadow implementation wobbled/deformed while the player moved and raised GPU load; it was removed from
the code. This document is kept as the design record and analysis of why the approach failed. Target:
Switch deko3d 720p/30 fps first; desktop renderers keep their existing path unless later ported
deliberately. Primary prefiltered representation: **moment shadow maps (MSM, 4 moments)**; ESM is the
cheap fallback to benchmark, VSM is not the default (see 3.1 and 8).

## 1. Problem and root cause (what we actually know)

The visible artifact is not a moving shadow-map grid anymore. Traces while standing/walking
showed the middle/far cascade crop side, scale, x/y texel origin and (after the D16 snap)
depth grid stay world-fixed. What still moves is the **screen-space result** of sampling that
world-fixed map:

1. **Screen-space mask lattice.** The game evaluates the sun shadow into a 640x360 screen-space
   mask (primary), then Gaussian-blurs / downsamples / upsamples it. Each mask pixel reconstructs
   a world receiver from screen depth and samples the shadow map. Walking moves the camera, so
   the world shadow boundary is re-rasterised onto a different 640x360 screen grid every frame.
   The mask's blur/downsample/upsample lattice is screen-fixed too.
2. **View-dependent discrete kernel.** For footprints above the fixed boxes, the port's PCF
   kernel takes its orientation/width from the receiver's screen-space footprint (analytic
   `wwhdReceiverPdX/PdY`). As the camera/player moves, the footprint's singular values and
   eigen-axis change continuously and discrete compare taps slide/rotate over the world-fixed
   binary D16 map. The filtered contour therefore changes shape even though the map is static.
3. **No temporal or prefiltered world-space representation.** The game's map is D16, one mip,
   hardware compare 2x2 PCF only (no anisotropy for compare samplers, `descriptors.cpp`). Other
   games hide shadow-map staircasing with a world-stable prefiltered map (VSM/ESM/MSM/mips +
   hardware filtering) or temporal reprojection. We have neither, and the game renders sun
   shadows into a half-resolution screen-space mask rather than evaluating them in materials.

Attempts that only changed the PCF tap pattern or mask blur:

| Attempt (2026-12-28/29) | Result |
|---|---|
| Fixed map-axis PCF wide kernel | Under-covered diagonal grazing footprints; visible moving teeth |
| Footprint eigen-axis wide kernel | **Improved**; still moving residual |
| Extended bounded tap support (16x4 / 20x4) | No improvement, extra compares; reverted |
| P2 median mask filter (5-tap separable, 50% blend) | No improvement; reverted |
| Coarse strength x1.5 blur | Cosmetic only; does not ground the pattern |

Conclusion: **stop tuning discrete compare taps.** The receiver lookup for middle/far must
become a continuous, world-space prefiltered representation, with no per-pixel rotating tap
kernel and no extra screen-space taps.

## 2. Goals and non-goals

### Goals

- Middle/far sun shadows: the staircasing/shadow edge must be a **world-fixed filtered field**.
  As the camera moves, the edge may shift/rasterise on screen like any world texture edge, but
  the step pattern must not crawl, wave, or breathe.
- Near cascade stays sharp: no visible loss of near-shadow detail or close-ground sharpness.
- No temporal ghosting: moving casters (Link, foliage) must not leave trails; a pure per-frame
  solution preferred.
- Performance: **no regression** at stock clocks (CPU 1020 MHz, GPU 384 MHz, memory 1331 MHz);
  target GPU neutral or lower than the current mask pass. A/B must stay within current 30 fps
  budget on Outset village, Dragon Roost, Windfall, lava.
- Small, verifiable renderer change using existing deko3d facilities (custom fullscreen pass,
  renderer-owned image, shader rewrite, Dev A/B switch). No changes in `decomp/` or submodules.
- Preserve existing shadow behavior: AO/light buffer R, normal softness B, far fade, normal
  offset, consistent detail/crossfade, shadow map player scale, save culling.

### Non-goals

- Replacing the game's cascade caster draws, culling, bias scaling, or shadow-map array
  allocation. Those draws are ~66% of all draws and already work; rewriting them is a separate
  project with much larger CPU risk and no benefit to the receiver-side artifact.
- Temporal accumulation/temporal shadows (ghosting and history cost; rejected unless this
  design fails a gate and is revisited explicitly).
- Full scene-resolution shadow evaluation in every lit material (many material shaders and
  uniform layouts would need changes; too invasive).
- Desktop renderer parity in stage 1 (Vulkan/Metal can keep the existing D16 filter; port later
  only if desired).

## 3. Proposed architecture (drawn out)

```
 game shadow pass (unchanged)                 deko custom passes (new)                  mask pass (rewritten)
 ┌──────────────────────────┐   D16 slices   ┌──────────────────────────────┐ RGBA32F   ┌────────────────────────────┐
 │ cascade 0 near  (2048)   │───────────────▶│ middle/far moment fill:      │──mips────▶│ PS 68048F00 (2112) rewrite │
 │ cascade 1 middle (1024)  │   slice 1,2    │  z, z*z from D16 texels      │  array    │  near: existing D16 PCF    │
 │ cascade 2 far   (1024)   │                │  1024x1024 per layer, mips    │           │  middle/far: 1 moment fetch│
 └──────────────────────────┘                │  built once per frame/slice  │           │  with hardware linear/mip/ │
                                              └──────────────────────────────┘           │  anisotropic filtering     │
                                                                                          └─────────────┬──────────────┘
                                                                                                        │ G shadow
                                                                                      game mask Gaussian chain (unchanged)
                                                                                                        │
                                                                                      lit materials (unchanged)
```

Core idea: keep the game's D16 depth maps as the **producer**, and replace the receiver-side
consumer for middle/far with a **prefiltered moment-shadow-map (MSM/ESM) pyramid**. The shadow
lookup becomes one texture-sampling operation through the TMU (linear + mip + hardware
anisotropy), instead of per-pixel loops of 8-24 depth compares. The result is a continuous
visibility field defined in shadow-map/world space; there is no rotating discrete tap pattern
to crawl.

### 3.1 Prefiltered representation: moments (MSM first, ESM fallback)

For each middle/far cascade layer (slices 1 and 2 of the game's shadow array at Original):

- Source: game D16 depth map, already rendered with the port's stable world-locked crop,
  origin snap, depth snap and caster bias.
- Base moment map: same effective pixel size as the layer (`shadow_base_map_pixels()`,
  1024 at Original, 512 Fast, 2048 High); cap the moment chain at 1024 and 2x2-average a
  2048 D16 if memory/bandwidth at High is unacceptable (test first; see memory below).
- **Primary representation: MSM (4-moment shadow map, Peters & Klein 2015).** Store
  `vec4(z, z², z³, z⁴)` (normalized depth in the same linear ortho metric the mask already
  compares; implicit `m0 = 1`), in **`DkImageFormat_RGBA32_Float`**.
  - Why MSM rather than VSM: a VSM needs `variance = E[z²] - E[z]²` in FP32. At flat/sloped
    D16 receivers the true variance can be as small as `(1/65535)²` (~2e-10), below FP32
    cancellation noise around `E[z²]≈0.25` (~1e-8); that causes self-shadow acne or spurious
    light leaks unless given a large bias. VSM also bleeds light at overlapping/thin casters.
    MSM reconstructs visibility from the filtered four-moment sequence with a Hankel-matrix
    weight (upper bound on occluder probability, clamped), is much more robust to light
    bleeding and thin casters, and costs only ALU after the single texture fetch.
  - **Fallback if MSM precision/ALU fails a gate: ESM (exponential shadow map)** in
    `DkImageFormat_R32_Float`, one channel `exp(c*z)` with a tuned `c` and bias; numerically
    clean (no subtractive variance), half the memory/bandwidth, but more light bleeding on
    overlapping casters. VSM is not a preferred fallback (precision/cancellation above); keep
    it only as a diagnostic baseline during the M0 numeric comparison.
  - Why 32-bit float: D16 depth spans a large ortho range; half-float (`RGBA16F`/`R16F`)
    cannot represent the small differences/high moments reliably. Verify `RGBA32F`/`R32F`
    color-renderability on Switch Maxwell in M0 (deko3d exposes the formats; test with a
    readback); if neither is renderable, stop and re-evaluate before writing game integration.
  - Why not store moments in the game's D16 texture: different format/content; a separate
    resource is required.
- Depth metric: use the same normalized clip-space depth the mask shader already compares
  (`p.w`/`p.z` of the shadow projection). Cascade projections are orthographic, so this depth
  is linear in light-space distance; moments of it are valid directly. Verify mode-1 near
  projection is also orthographic if near is ever included; middle/far are mode-2 ortho.
- Mip chain: levels down to 1x1, each level the 2×2 box average of the level above (moments
  average linearly: each moment is averaged with equal weights). Build with a tiny fullscreen
  pass per level (total pixels 1.33× base). No Gaussian blur pass needed; hardware bilinear and
  trilinear/anisotropic filtering of the moment texture gives the spatial filter.
- Memory at Original (middle/far only, 2 × 1024²):
  - MSM RGBA32F (16 B/texel): base 32 MiB, chain ×1.333 = **~43 MiB**.
  - ESM R32F (4 B/texel): **~10.7 MiB**.
  - Fast (512): MSM ~10.9 MiB, ESM ~2.7 MiB. High (2048): capped moment chain at 1024 keeps
    the same ~43/10.7 MiB (measure whether uncapped 2048 moments are worth ~171/43 MiB; do
    not default to it). This is separate from the D16 allocation and freed/rescaled with it.
- Near cascade (slice 0) is **not** converted; it keeps the game's D16 map and its sharp
  hardware-compare lookup (fixed 5-texel tent / small-footprint path).

### 3.2 Moment build pass (deko custom pass)

Model it on the existing renderer-owned passes (`fxaa_pass`, `radial_down_pass` in
`backend.cpp`; `g_radialImage`/`g_fxaaImage` in `surfaces.cpp`):
- New custom shaders, built into DKSH like the present/radial shaders:
  - `shaders/shadow_moment_fsh.glsl`: sample D16 source layer at texel centers
    (`texelFetch`/exact UV) and write `vec4(z, z*z, z*z*z, z*z*z*z)` for MSM (or `exp(c*z)` for
    ESM, selected by a compile-time/variant macro);
  - `shaders/shadow_moment_down_fsh.glsl`: read 2×2 texels of level `l`, write average to
    level `l+1` (or 4 bilinear taps / texelFetch). Source D16 is bound as a non-compare
    `sampler2DArray` and indexed by layer, so no per-slice source views are needed.
- Trigger: lazily at the first draw that samples the shadow map for the sun mask each frame
  (the mask draw is recognizable by program size 2112 / `Fix::GatherRays`), after the game's
  shadow pass for that frame has written the D16 slices. Deko already tracks shadow-map
  surfaces (`is_shadow_map` in `surfaces.cpp`), current shadow draw target/slice (`draw.cpp`),
  GPU write state and barriers (`sync_draw_sample`/`sync_barrier`, `forget_state()`). Build
  once per frame per middle/far slice; mark dirty/invalidate on shadow-map rescale/recreate,
  surface epoch change, or player shadow-resolution change. If a frame never draws the mask,
  build nothing.
- Synchronization/state: same pattern as `radial_down_pass`: `forget_state()`,
  `sync_barrier(DkBarrier_Fragments, DkInvalidateFlags_Image, ReadAfterWrite)`, render target =
  moment mip image view, fullscreen triangle through `present_vsh` (or a dedicated trivial
  fullscreen VS), bind source D16 layer view + sampler, UBO with source rect/scale/layer.
  After the last level, barrier before mask samples it (`sync_draw_sample`/explicit image
  barrier); mark moment images as renderer-owned (not in the game surface table) and prefetch
  them into the reserved image descriptor slots (`kReservedImageIds`), with a reserved sampler
  id for the moment sampler.
- Effective region/cropping: middle/far may render at `basePixels` inside a larger allocation
  (`coarseRatio = basePixels / allocPixels`). The moment pass reads the same effective rect
  and writes normalized moment UVs directly; the mask's existing `wwhdShadowLayerUv` ratio
  logic is replaced by a single layer/UV mapping helper. Unit-test the rect/layer mapping.
- Reuse: because the maps are world-locked, the same D16 frame produces the same moments;
  no temporal state, so no ghosting. Rebuilding every frame costs only the small fill pass
  below; skipping when the shadow surface was not written this frame is a later optimization.
- Cost estimate at Original: base fill 2 layers × 1024² = 2.1M texels; ~4 MB D16 read;
  ~32 MB RGBA32F write for MSM (~8 MB for ESM), mip chain ~11 MB reads/writes (~3 MB ESM)
  → ~50 MB/frame ≈ 1.5 GB/s at 30 Hz for MSM (well under Switch memory bandwidth), ~20M
  simple ALU ops. Expected **~0.3-0.7 ms GPU** for MSM (~0.2-0.4 ms ESM); this is dwarfed by
  the compare taps and loop/branch work removed from the mask pass. Gate on actual console
  timing.

### 3.3 Mask shader rewrite (middle/far -> moments, near unchanged)

`PS 68048F00/44D3BF00` (2112 bytes) is already rewritten by:
`rewrite_shadow_receiver` (center depth/normal + analytic receiver derivatives),
`rewrite_shadow_area` (two dithered compare calls -> `wwhdShadowWideD`), crossfade and
per-tap bias. Keep all receiver reconstruction and projection math. Change the middle/far
lookup only:

- In `runtime/src/gfx/area_sample.h`, add a mode to the mask rewrite (or a sibling
  `rewrite_shadow_moments`) that emits:
  - near branch (`layer == 0`): existing D16 hardware compare path, unchanged
    (`wwhdShadowKernelNear`, box5/eigen kernel config);
  - middle/far branches (`layer >= 1`): a moment lookup helper:
    ```
    vec4 m = textureGrad(wwhdSunMoments, vec3(momentUv, layer - 1), dMomentUvX, dMomentUvY);
    float z = receiverDepth - bias;          // biased receiver depth, same metric as D16
    float visibility = wwhdMomentVisibility(m, z);  // MSM weight (or ESM), clamped [0,1]
    ```
    - `wwhdMomentVisibility` for MSM: reconstruct the upper bound on `P(z_occluder > z)` from
      the filtered moment sequence `m1..m4` (Hankel/Toeplitz moment matrix, Cholesky or
      equivalent polynomial-root form per Peters/Klein; host-tested against brute-force binary
      coverage). It returns lit fraction in `[0,1]`; for ESM the helper evaluates
      `clamp(exp(-c*z) * m.r - k_bias, 0, 1)` instead. The implementation is selected by a
      variant constant so both can be A/B'd without touching the rest of the mask shader.
    - Use the game's normalized depth `p.w` and existing projection; the layer index selects
      moment layer 0/1 (`layer - 1`).
  - **Sampling filter:** the moment texture is non-compare, linear min/mag, linear mip, clamp,
    with hardware **anisotropy 4x/8x** set on the dedicated sampler (non-compare mipmapped
    linear samplers already accept `maxAnisotropy` in `descriptors.cpp`; the compare sampler
    cannot). LOD/gradients come from the analytic receiver-plane footprint derivatives
    (`wwhdShadowProjDeriv`) mapped into moment UV. Unlike the compare kernel, hardware
    anisotropic filtering is continuous and world-aligned: no rotating software tap pattern.
    Start at 4x, A/B 8x; if array-texture anisotropy is unsupported by the driver/hardware,
    fall back to isotropic `max(smax,smin)` mip with trilinear (still continuous, just softer
    on grazing minor axis) or a 3-4 tap world-aligned moment line, and log the choice.
  - **Bias / self-shadow avoidance:** existing caster bias stays in D16. In moment space,
    subtract a receiver-plane depth bias from `z` before the moment visibility test (reuse the
    existing `wwhdShadowReceiverBias` slope math with the moment footprint radius and the
    2/65535 D16 floor; the filtered moments account for slope over the footprint, but the
    receiver surface itself is in the D16 map for ground geometry, so a small bias is still
    required). Keep `mNoiseWidth=0`/existing 0.8/0.2 outer math, normal offset, softness B, far
    fade, depth split and cascade selection untouched. Validate with / without bias on flat and
    sloped Outset ground to avoid acne/light leaks.
  - **Crossfade:** near/middle and (disabled) middle/far alternates use the same moment helper
    with explicit derivatives (`wwhdShadowMomentD`); near-side stays D16 compare, middle/far
    side moment. Keep the existing fail-closed range guard and smoothing band.
  - **Near/middle softness handoff:** middle moment shadows at small footprint must stay
    reasonably crisp (LOD 0 + small bias), near remains sharp; tune `kShadowCrossfadeBand`
    only if the seam becomes visible after A/B.
- Remove the temporary `kShadowCoarseStrength` boost from the moment path (it was a stop-gap);
  keep it only for the P3-off fallback until cleanup. The eigen-axis kernel remains for near
  and for the off/fallback variant.
- Log a new `[shadow-filter] ... middle/far moment maps (<MSM|ESM>), aniso %d, ...` line once
  per variant; include moment on/off, representation (MSM/ESM) and aniso level in the mask
  shader key (`kTransVersion` bump) so toggling recompiles exactly one variant.

### 3.4 Deko binding of the moment texture (the one new shader resource)

The mask shader currently samples only `textureUnitPS0` (scene depth gather) and
`textureUnitPS1` (shadow map array, depth compare). The moment texture must be sampled **in
addition** to PS1 because near still needs the D16 compare map. Do not replace PS1 globally.

Proposed integration (concrete points to touch):
- The converter (`glsl_convert.cpp`) renumbers every `TEXTURE_LAYOUT(gl, set, vk)` sampler
  declaration by Vulkan binding and
  reports its deko slot in `ConvertedBindings::sampler`; it also rejects a Vulkan binding used
  by both a UBO and a sampler. In the real mask shader the guest bindings are: PS0 = binding
  0, PS1 = binding 1, and **`ufBlock` = binding 2** (`layout(set = 1, binding = 2) uniform
  ufBlock`), so the proposal's earlier binding 2 would collide and fail conversion. Use the
  next free binding **3**:
  `TEXTURE_LAYOUT(2, 1, 3) uniform sampler2DArray wwhdSunMoments;`.
  - Emit this declaration **outside** the `#ifdef VULKAN` blocks, next to the existing
    `TEXTURE_LAYOUT(0, 1, 0)` / `TEXTURE_LAYOUT(1, 1, 1)` declarations: `glsl_to_deko` drops
    the `#else` branch, expands macros on kept lines, and only processes the `#ifdef VULKAN`
    branch/outside lines. Existing mask dumps (`build/p0_mask_*`, `build/mask_dump.glsl`) show
    the exact shape; verify with a `glsl_to_deko` host test.
  - Record the resulting deko slot from `ConvertedBindings::sampler[3]`.
- `runtime/src/gfx/deko/dk_shaders.h`: add fields on `Shader`, e.g.
  `int8_t shadowMomentSlot = -1; bool shadowMoment = false;` and a `kShadowMomentBinding = 3`
  constant. In `set_bindings` (`shaders_dk.cpp`), record
  `sh->shadowMomentSlot = b.sampler[3]` for the moment-rewritten mask shader and mark it ready.
- `shaders_dk.cpp`: in the mask branch, after source rewrite, emit the declaration and helpers;
  the existing binding-agreement loop only checks `mapping.textureUnitToBindingPoint` guest
  units, so binding 3 is not expected there; keep the existing checks strict and add an explicit
  assertion that binding 3 is unused by the decompiler's UBO/sampler mapping. The shader key
  includes the P3 toggle/availability, representation (MSM/ESM), moment format/version and
  aniso level. Note `keyFor` currently hashes size-2112 mask inputs (alloc/base/near pixels,
  `shadow_uniform`, stability/P0, `normaloff` diag) and the 448-byte blur diag; P1 does **not**
  enter the mask key (P1 only scales mask-chain surfaces in `surfaces.cpp`), so P1 is not a
  mask-key input.
- `runtime/src/gfx/deko/draw.cpp`: after the guest texture-unit loop, if
  `sh->shadowMomentSlot >= 0`, first ensure the moment chain is built/current for the current
  frame and shadow map surface, then write `out.tex[slot] = dkMakeTextureHandle(moment.imageId,
  momentSamplerId)` and set its bit in `out.texMask`. Unlike guest units this does not read
  guest `SQ_TEX_*`/sampler words. Ensure the mask draw has the moment build barrier
  (`sync_barrier`/`sync_draw_sample`) and committed descriptor; follow the FXAA/radial
  renderer-owned image pattern for descriptor ownership. Call the ensure hook before the draw's
  packed state is finalized (building is a separate fullscreen pass that calls `forget_state()`,
  so the mask draw rebinds all its state afterwards).
- `runtime/src/gfx/deko/descriptors.cpp` / `dk_surfaces.h`: reserve two renderer sampler slots
  in `begin_commands`'s small reserved sampler table (present already uses slots 1/2/3 and the
  array currently has 4 entries written once per process; `kReservedSamplerIds = 16` leaves
  room): one **nearest/clamp** sampler for exact D16 texel reads in the moment fill pass, and
  one **non-compare linear/min/mip/clamp** sampler with `maxAnisotropy = 4` (A/B 8), LOD clamp
  0..levels-1 for the mask lookup. Do not route these through guest `SQ_TEX_SAMPLER` words or
  the Picture tab `aniso` option (the scene 1x default must not disable the moment sampler).
- `runtime/src/gfx/deko/surfaces.cpp` / new `shadow_moments.{h,cpp}`: own the moment mipmapped
  images (RGBA32F MSM / R32F ESM), descriptor allocation (`image_descriptor_alloc`), free on
  scale/shadow surface change, expose `shadow_moments_build(depth surface, layer, basePixels)`,
  `shadow_moments_handle(layer)`; register an image-heap accounting hook like the FXAA/radial
  images (`*_frame_end` free idle memory). **Important codebase limitation:** `make_image` /
  `free_image` are in an anonymous namespace in `surfaces.cpp` (`~line 499/544`) and take a
  guest `Surface*`/`FormatInfo`; `shadow_moments.cpp` cannot call them as-is. Add a small
  renderer-owned image helper (exposed via `dk_surfaces.h` or in `shadow_moments.cpp`) using
  `DkImageLayoutMaker` + `image_tile_size_fix` + `image_alloc` + `image_descriptor_alloc/write`
  for arbitrary RGBA32F/R32F mipmapped/2D-array images, plus a view helper for a given
  mip/layer render target and `image_descriptor_free_later` on teardown. D16 source is bound as
  a non-compare `sampler2DArray` (layer in shader), avoiding per-slice view descriptors; the
  shadow map surface's default view is already a 2D array (`make_image` chooses
  `DkImageType_2DArray` when `slices > 1`), but `is_shadow_map` only requires `slices <= 3`:
  require at least the middle/far layers present (or fail closed to D16).
- `runtime/src/gfx/deko/backend.cpp`: load custom moment shaders. Custom renderer shaders are
  auto-globbed from `runtime/src/gfx/deko/shaders/*.glsl` by `cmake/SwitchPort.cmake` (names
  must end `_vsh.glsl`/`_fsh.glsl`; `nx_add_shader_program` generates `<name>_dksh.h` and embeds
  them via `deko_shaders`; this is separate from `shader_files.cpp`, which is the runtime
  WGS/WDK cache). Include the generated headers and `code_load` them in `load_shaders()`, then
  implement `shadow_moment_fill_pass` and `shadow_moment_down_pass` modeled on
  `radial_down_pass`/`fxaa_pass` (fullscreen triangle, `forget_state`, viewport, UBO, bind
  render target, barrier, `gpu_pass_mark`).

Risk: the added sampler declaration and binding slot must be verified with offline DKSH compile
on the real mask shader and on console (0 failed shaders) before any visual test. If binding
turns out to be too intrusive, an acceptable alternative is to build moments for **all three**
cascades and replace PS1 entirely with the moment array (near moments at its own resolution
would require a small array/resolution redesign; not preferred because of memory and near
sharpness).

### 3.5 Mask chain, materials, and settings

- Keep the game's mask Gaussian / downsample / upsample chain and P1 final-resolution chain
  unchanged in stage 1. Once middle/far visibility is smooth, the remaining screen-grid
  staircasing is ordinary screen aliasing that moves with the world edge (acceptable per
  player comment), not a crawling tooth pattern.
- Stage-2 (only after core perf measurement): the old full-2x primary mask failure
  (`~-28-31% fps`, GPU ~24 → ~48 ms) was dominated by the expensive 8-24-compare mask kernel
  per pixel. With one moment fetch + hardware filtering per pixel, evaluate a 1280x720 primary
  mask or other resolution scaling only if the residual is clearly the 640x360 mask lattice;
  gate strictly on `perf_test.py` and a new Dev toggle. Do not bundle it into the core change.
- New Dev group toggle: **Shadow P3: prefiltered middle/far shadows (moment maps)**,
  saved key `switchShadowP3Moments`, debug `shadowp3 [0|1]`, default **off** for initial A/B
  (diagnostic default per repo rule), gated under Shadow stability improvements and inert if
  stability is off. Once the player accepts it, decide default-on/default and remove obsolete
  middle/far tap machinery only after a second checkpoint.
- Logging: `[shadow-moments]` image allocation/format/levels; `[shadow-filter]` mask variant
  line with moment format/aniso/bias; `[shadow] P3 ... on/off`.

### 3.6 Options, Dev/non-Dev UI, and no-UI compatibility

The rewrite must be correct in every option state, including when the overlay/UI is never
drawn or compiled into a headless/test run. The switch state lives in renderer atomics with a
built-in default; settings/UI/debug/env only call the same setters. No renderer behavior may
depend on the Dev tab having been opened, on `hostui` callbacks having run this frame, or on
any UI text/drawing.

**Effective state (one rule everywhere):**

```
p3_requested = settings key / env / debug / UI state (default off initially)
p3_effective = shadow_stability() && p3_requested && shadow_moments_available()
shadow_moments_available = format + shader build feasible (resolved before mask variant key/source)
```

- `shadow_stability()` off: P3 is **inert** exactly like P0/P1. No moment images are allocated
  or built; no moment sampler is bound; the mask uses the existing D16 path (including current
  middle/far kernel/coarse boost fallback). The saved/requested P3 value is preserved and takes
  effect when stability is turned back on; logs say `P3 inert (stability off)` once.
- `p3_effective` off: zero new GPU work, zero moment memory, byte-identical existing D16 mask
  behavior. This is also the automatic fallback if moments are unavailable/fail.
- `p3_effective` on: moment path for middle/far, near still D16; P3 toggle invalidation
  rekeys/recompiles the 2112 mask variant and lazily allocates moment images; turning it off
  frees/recycles them on the FXAA/radial idle pattern.
- `shadow_moments_available` is decided **before** the mask shader key/source is chosen (e.g.,
  format renderability probe at renderer init or first use; allocation failure disables
  availability, logs once, invalidates variants so the D16 mask compiles). Never bind a
  P3-variant mask with missing/black moments; never skip the mask draw. If the P3 shader
  rewrite fails its shape check, the source stays D16 (fail-closed), logs once, and P3 is
  marked unavailable for that run. All of this works with UI closed/absent and debug server
  off; the log is the only diagnostic needed.

**Option interaction matrix** (must be tested at least one offline compile + one console
boot/log check per group; visual/perf checks on the key combinations):

| Option | Values | Required behavior with P3 |
|---|---|---|
| Shadow stability improvements (`switchShadowStability`) | on / off | off: P3 forced inert, D16 path, no moment allocation; on: P3 effective per its switch |
| Shadow P3 (`switchShadowP3Moments`) | on / off | off: D16 path, byte-identical baseline; on: moment middle/far; included in mask key |
| Consistent shadow detail (`switchShadowUniform`) | on / off | independent; P3 must compile and work with crossfade+bias on and with hard near/middle handoff + no crossfade off; moment alternate crossfade uses `wwhdShadowMomentD`; P3 key includes this bit via existing uniform key |
| Shadow P0 (`switchShadowP0`) | on / off | independent; off uses GPU `dFdx/dFdy` derivatives and center bias for moment UV/LOD and bias; on uses analytic receiver-plane derivatives + center bias adapted for moments; both variants compile |
| Shadow P1 (`switchShadowP1Mask`) | on / off | independent; P1 only scales mask-chain levels 160x90/320x180; P3 evaluates primary mask and does not depend on P1; test both |
| Shadow maps (`switchShadowScale`, `WWHD_SHADOW_SCALE`) | 0.5 / 1 / 2 | moment chain resizes to effective `basePixels` (512/1024/2048, or capped 1024 policy at High), reallocates on change, variant key includes base/alloc/near pixels; Fast/Original/High each tested, no use-after-free on rescale; default Original unchanged |
| Diag normal offset off (`normaloff`) | on / off | mask source rewrite order (receiver -> normaloff -> moments) must still match and compile both ways; P3 key includes diag bit; no shape regression |
| Diag no mask blur (`noblur`) | on / off | 448 Gaussian passes unchanged by P3; P3 does not touch 448; must work on/off with P3 and P0/P1 |
| Removed diagnostics (P2 median, coarse boost) | n/a | not reachable; no keys/commands/UI remain; coarse boost only in P3-off D16 config |
| Dev tab "Show developer options" | on / off | off hides P3 checkbox only; saved `switchShadowP3Moments` is still applied at start and debug/env still work; on exposes the checkbox and help text |
| Dev UI never opened / UI absent / headless | n/a | renderer default + saved key + env + debug command set the same state without any UI draw or `hostui` callback; no crash/assert/skip; logs state; headless/perf runs use env/ini/debug |
| Debug server and commands | on / off | `shadowp3 [0|1]` (reports requested and effective, inert note if stability off), `shadowstability`, `shadowp0`, `shadowp1`, `shadowuniform`, `shadowdiag`, `shadowtrace` all work without UI; debug server off changes nothing |
| Desktop Vulkan/Metal | n/a | P3 is deko3d/Switch-only; `WWHD_SHADOW_EDGES/RIMS` and desktop mask behavior remain untouched; no shared header rewrite changes their output when P3 is not compiled/enabled |
| Fresh install / missing or invalid settings | no file, empty, malformed key | no `[dev]` section created; no debug server/FPS overlay; P3 default is off initially (decision after acceptance may change default; saved "0"/"1" wins); invalid value treated as default, not as enabled; no crash |

**Three configuration paths (all must reach the same state):**

1. **Dev UI** (Dev tab, behind **Show developer options**): checkbox with help text; toggling
   calls `gfxsw::set_shadow_p3_moments(on)`, saves `switchShadowP3Moments` via `hostui::post`,
   invalidates variants, logs. It is the only new UI control; no player-facing UI changes.
2. **Non-Dev UI** (normal player overlay; Dev options hidden): no new control appears; the
   saved key from a previous Dev session or `settings.ini` is still honored on start, and
   turning Dev options off must not reset/clear it. Existing player options (Shadow maps,
   Consistent shadow detail, Picture/Switch tabs) work as above.
3. **No UI at all** (headless/test run, UI never drawn, or UI code absent):
   - default state in `renderer.cpp` gives the documented default without any UI;
   - `settings_switch::apply_at_start()` reads `switchShadowP3Moments` (and existing shadow
     keys) unconditionally, not only when the overlay exists; parse `"0"`/`"1"`, invalid/missing
     → default;
   - add an env override for tests/headless: `WWHD_SHADOW_P3=0|1` (and for M0/M3 evaluation
     maybe `WWHD_SHADOW_MOMENT_REPR=msm|esm` and `WWHD_SHADOW_P3_ANISO=4|8` as non-player test
     overrides), read at startup before shaders/state; define and test precedence explicitly:
     current `WWHD_SHADOW_SCALE` is a static default in `surfaces.cpp` and a saved
     `switchShadowScale` later overwrites it via `settings_switch::apply_at_start()`
     (`main_switch.cpp:328`), whereas some enums/env switches are read directly; choose one rule
     for P3 (recommended: saved key wins only when present, env supplies the no-key default,
     debug/UI setters change the live state) and never write env back to settings;
   - the network debug server command `shadowp3 [0|1]` works whether or not the debug server
     was enabled via settings; it calls the same setter and logs; no UI dependency;
   - automatic fallback/logging requires no user action: availability failure/invalid shader
     logs once to `wwhd.log` and keeps D16 shadows rather than showing black/missing shadows;
   - headless/scripted/perf test builds compile and run with all UI paths untouched (no
     `ui_text_switch` strings required for behavior; help text only in the overlay).

**Variant/key checklist:** the mask key includes `stability`, `P0`, `uniform`, `normaloff`,
`base/alloc/near` map pixels (for UV/coarse ratio), `P3 requested/effective`, representation
(MSM/ESM), aniso, and `kTransVersion` (currently 42 in `shaders_dk.cpp`, must bump). P1 does
not enter the mask key (P1 only scales mask-chain surfaces in `surfaces.cpp`); the 448-byte
blur key gets `noblur` only and must not be changed by P3. `shadow_moments_available` must be
known before key generation; if it flips at runtime, invalidate variants and rebuild. Note
`tools/switch/dksh_cache/translate.cpp` currently mirrors only
`gfx::area_sample::rewrite(glsl, areaFix, false, false)` (the generic area fix), not the
mask-specific receiver/area/diag rewrites; if P3 should be in the offline DKSH cache, that
tool must mirror the full mask translation path (including the P3 rewrite and key inputs).

## 4. Codebase changes (file by file)

| File | Change |
|---|---|
| `runtime/src/gfx/deko/shaders/shadow_moment_fsh.glsl`, `shadow_moment_down_fsh.glsl` (new) | D16 -> moments base pass; 2x2 moment mip downsample pass |
| `runtime/src/gfx/deko/backend.cpp` | Embed/load new shader blobs; `shadow_moment_fill_pass`/`shadow_moment_down_pass`; reserved sampler setup; pass timing markers |
| `runtime/src/gfx/deko/shadow_moments.h/.cpp` (new) | Own moment images (RGBA32F MSM / R32F ESM, mip chain), descriptor handles, per-layer build/ensure per frame, format/representation fallback, rescale/free, frame-end cleanup, budget/log |
| `runtime/src/gfx/deko/surfaces.cpp` | Hook shadow-map surface lifecycle/scale/epoch invalidation; expose `is_shadow_map`/layer info; add a generic renderer-image allocate/free/view helper (current `make_image`/`free_image` are anonymous, `Surface*`-bound); image heap accounting |
| `runtime/src/gfx/deko/draw.cpp` | Track last shadow-map target/slices; run moment ensure before the mask draw's `prepare_stage`/state packing (not inside the texture loop); synthetic binding after guest texture loop; dependency/barrier with moment build; source layer/scale handoff |
| `runtime/src/gfx/deko/dk_shaders.h` | `Shader` fields for synthetic sampler/slot (`shadowMomentSlot`, binding 3); key fields; prefetch/caches |
| `runtime/src/gfx/deko/shaders_dk.cpp` | Mask source rewrite for moment middle/far, sampler declaration (`TEXTURE_LAYOUT(2, 1, 3)` outside Vulkan branch) / binding record, key/moment variant, logs, `kTransVersion` bump |
| `runtime/src/gfx/deko/descriptors.cpp` | Two custom samplers (nearest for D16 fill; linear/mip/aniso for moment lookup) in reserved sampler slots; keep guest compare/aniso paths unchanged |
| `runtime/src/gfx/area_sample.h` | New moment mask rewrite helper (`wwhdShadowMoment*`), moment layer/UV/derivative mapping, MSM/ESM visibility eval, bias; tests; keep D16 kernel for near and fallback |
| `runtime/src/gfx/renderer.h/.cpp`, `gfx/switch_renderer.h`, `gfx/deko/backend.cpp` | P3 requested/effective state, `WWHD_SHADOW_P3` (+ test representation/aniso env), availability flag, variant invalidation, logs; defaults work with no UI |
| `runtime/src/platform/settings_switch.h/.cpp`, `overlay_switch.cpp`, `debug_switch.cpp` | Saved `switchShadowP3Moments` applied at start regardless of UI; Dev checkbox behind Show developer options; `shadowp3 [0|1]` debug command and status output; help text only in UI; no UI callbacks required for state |
| `runtime/tools/area_sample_test.cpp` (and new `shadow_moments_test.cpp` if helpful) | Rewrite shape/fail-closed tests; CPU moment visibility numeric check vs brute-force/PCF reference; UV/layer/rect mapping; MSM/ESM/bias sanity; config/key checks |
| `tools/switch/dksh_cache/translate.cpp` | Only if mask rewrite is mirrored for offline cache (same as prior mask changes) |
| `docs/shadow-system.md`, `docs/shadow-flat-surface-shimmer-ideas.md`, this doc | Update status/limits/results; remove stale experimental claims |

Explicitly unchanged: game shadow-map draws, cascade projection/crop/depth holds/snaps,
`shadow_crop.h`/`interp_fx.cpp` hooks, shadow bias scaling (`shadow_bias.h`), AO pass and its
fix, bloom/distance mip chain, material shaders, game memory addresses.

## 5. Numeric and behavioural checks

### 5.1 Host tests

- `area_sample_test`: moment rewrite finds the two compare calls, preserves near
  path/crossfade guards, fails closed on unexpected mask shape, emits sampler
  declaration/helper with correct layer mapping and derivatives; verify generated source for
  both analytic and fallback derivative forms; verify `TEXTURE_LAYOUT(2, 1, 3)` declaration and
  `ConvertedBindings.sampler[3]` slot recording in the conversion test if available
  (`glsl_to_deko` must accept it alongside `ufBlock` binding 2).
- Small CPU model (in a new test or `shadow_moments_test`): generate synthetic D16 depth
  steps/slopes on a grid, build moment mips, evaluate MSM (and ESM/VSM for comparison) at
  receiver positions across the edge; assert monotonic visibility, bounded [0,1], stable values
  under sub-texel shifts when sampled with bilinear/mip interpolation, no NaN/degenerate
  moment matrix on uniform/flat depth, and compare against brute-force binary coverage / box
  PCF reference error; check bias floor behavior at flat and sloped depth.
- Memory/format math: layer count, mip sizes, byte accounting (2 layers × sum levels ×
  wi×hi×16 for MSM / ×4 for ESM) for 512/1024/2048 and High cap.

### 5.2 Offline/console compile and runtime checks

- DKSH/UAM offline compile of new mask variant (P3 on/off, MSM/ESM), custom moment shaders, 0
  failures; `kTransVersion` bump; shader manifest/cache update as required.
- Console log on load: moment images allocated (format RGBA32F/R32F, levels, MiB), mask variant
  shows `middle/far moment maps (MSM|ESM)`, 0 failed shaders, P3-off variant still compiles.
- No GPU hang/crash under warp/cutscene/scene change, shadow resolution toggle
  (0.5/1/2x), stability off/on, P1 toggle, crossfade/consistent detail toggle.
- **Option matrix check:** generate/offline-compile every mask variant for the relevant
  combinations of `{stability off/on, P3 off/on, uniform on/off, P0 on/off, P1 on/off,
  normaloff on/off}` (minimum P3×uniform×P0×P1 = 16 plus stability-off and diag cases); verify
  `noblur` 448 variants unchanged; verify every combination's log shows the expected
  requested/effective state and 0 failed shaders. On console run at least: stability off
  (P3 inert), P3 off, P3 on, each shadow-scale setting (0.5/1/2x with rescale), uniform off,
  P0 off, P1 off, normaloff on, noblur on.
- **No-UI / configuration-path check:** boot with no `settings.ini` (fresh default), with
  `switchShadowP3Moments=0/1`, with an invalid value, with `WWHD_SHADOW_P3=1` (headless run
  or UI never opened), and with only the debug command; confirm identical renderer state and
  logs without opening the Dev tab. Headless/scripted perf run with P3 on/off must compile and
  measure without any UI interaction. Verify hidden Dev options do not reset/clear the saved
  key, and absent toast/overlay code cannot block fallback.
- Memory log/image heap figures: moment memory allocated once per shadow map size/changed
  only on scale change, freed when shadow maps are recreated/idle and when P3 is turned off.

### 5.3 Visual checklist (player, no agent screenshots)

Outset village low-camera flat ground walking (the failing view), Outset beach/near ground
close-up, Dragon Roost lava/cavern, Windfall town, night/torch scene, moving Link and
animated foliage/grass/palm shadows, near/middle split band, far fade band, sloped/cliff
walls, water/sea horizon. Check: moving teeth eliminated/world-grounded; near sharp; thin
foliage shadows still present; no light-bleed halo around casters; no acne at grazing; no
seam pop; no shadow fade changes.

### 5.4 Performance gate (stock clocks: CPU 1020, GPU 384, memory 1331; check `[dk] clocks`)

- Pass timing: `[dk] shadow moments` build pass GPU/fill + mask pass cost via `fprof` / frame
  profile and `perf_test.py`.
- A/B P3 on vs off, interleaved boots, multiple scenes (Outset village, Dragon Roost,
  Windfall, lava, beach) with 4 boots per variant; verdict lines as printed; never call a
  difference inside the printed interval a gain/loss. Budget: P3 on should not lose fps;
  expected mask savings ≥ moment build cost; if not, try 4x vs 8x aniso, MSM vs ESM, moment
  resolution cap 1024 at High, or skip moment rebuild when D16 unchanged (only if frame-safe).
- Compare near-only PCF intact and GPU memory headroom (heap figures) at Original and High.

## 6. Risks, unknowns, and mitigations

1. **Light bleeding and thin-caster loss (MSM/ESM).** Prefiltered moments average over the
   footprint; thin/sub-texel foliage or post shadows can fade or bleed, and ESM is especially
   prone to light leaks on overlapping casters. Mitigations: MSM is primary (much lower
   bleeding than VSM/ESM); tune bias/representation at M3; test Outset palm/grass/bush/rope
   shadows; if MSM still degrades thin casters, consider keeping thin/animated casters in a
   separate D16-style path only if it can be targeted cheaply, otherwise reject P3 rather than
   ship lost details.
2. **Float format renderability and MSM precision.** `RGBA32F`/`R32F` renderability and MSM
   moment precision on Switch Maxwell are not yet verified. M0 writes/reads back a small
   target; CPU test covers synthetic D16 steps/slopes and degenerate moments (uniform depth,
   near-equal moments); if precision fails, try depth rescaling/reference subtraction or ESM,
   and if no float format renders, stop before game integration.
3. **Sampler binding into decompiled mask shader.** Adding `wwhdSunMoments` via
   `TEXTURE_LAYOUT(2, 1, 3)` relies on `ConvertedBindings` and strict binding-agreement checks
   (binding 3 is free; binding 2 is `ufBlock`); if a synthetic binding is rejected or conflicts
   with guest state, fallback: replace PS1 with an all-cascade moment array (requires
   near-resolution/memory decision) or use a tiny separate resolve draw (does not fix crossfade
   cleanly; avoid). Prototype offline compile + console log before visual test.
4. **Hardware anisotropic filtering on 2D array moment textures.** Verify with a small runtime
   probe/log or visual test; fallback to trilinear + isotropic footprint LOD or 2-4 shader taps
   along the footprint major axis (still continuous moment filtering, no binary compare comb).
5. **Acne/self-shadow and bias.** Moment maps include the receiver's own surface in the map;
   bias/receiver-plane slope and D16 quantization need tuning. Keep D16 path as A/B fallback;
   check flat/sloped ground and moving camera; allow per-cascade bias constants in UBO if
   needed (avoid recompiling shader per tune).
6. **Crossfade mismatch near PCF vs middle moments.** Different softness/shape at the split
   band. Test split band at low camera; tune moment LOD/bias and crossfade band; if needed bias
   moment result toward near side only in band (existing alt guard already handles out-of-range).
7. **Performance unexpectedly higher.** Moment build pass adds GPU work; mask fetch with 8x
   aniso may cost more than expected; High shadow scale moments may blow memory/bandwidth.
   Mitigations: 4x aniso first, MSM vs ESM, moment resolution cap, lazy/skip rebuild, measure
   with toggle; reject if perf regresses beyond noise, per repo perf gate.
8. **Shadow map resolution/scale changes and dynamic resolution.** Moment maps must resize
   with `g_shadowFrame`, reuse allocation safely like game surfaces, free/rebuild on rescale;
   avoid image heap fragmentation (own small fixed set, reuse same-size images). Test 0.5/1/2x
   and scene loads.
9. **Memory budget.** MSM ~43 MiB / ESM ~11 MiB at Original (capped 1024 at High); still a
   noticeable fixed addition to the image heap. Measure heap figures/pressure; if high
   pressure, prefer ESM or lower moment resolution before accepting.
10. **Near cascade rotation.** Not addressed here; near still uses rotating mode-1 light axes.
    If near-only moving staircasing remains in A/B, take a separate small stage to make near
    axes world-fixed (previously `nearfixed` no visible effect at tested view, so lower priority)
    or include near in moment maps at 2048 (memory/precision cost, not first choice).
11. **View-dependent LOD/aniso is still smooth, not strictly world-fixed.** Hardware moments
    remove the rotating discrete tap comb, but mip/anisotropic LOD still changes continuously
    with camera distance/angle. That matches standard filtered shadow maps and should look
    stable; if the player still sees breathing, consider fixing LOD per cascade or reducing
    anisotropy; list as a tuning knob, not a blocker.

## 7. Milestones and gates

- **M0 — feasibility probes (no game change):** allocate/render/read back a small
  RGBA32F/R32F (and RG32F for comparison) mipmapped target; test hardware maxAnisotropy sampling
  on a 2D array non-compare texture; CPU-test MSM/ESM/VSM precision on synthetic D16 steps;
  verify deko pipeline creation and offline shader compile in a throwaway debug path.
  Gate: format + chosen representation + aniso supported (or documented fallback).
- **M1 — moment build pass:** implement `shadow_moments` images, shaders, fullscreen passes,
  build at first mask draw; debug dump/readback hash or simple debug visualization (player
  check or numeric readback); perf/time pass; ensure no state corruption with game draws.
  Gate: 0 shader failures, correct moments/edge positions, cost within estimate, no crashes on
  scale/scene transitions.
- **M2 — mask moment rewrite + P3 toggle:** `rewrite_shadow_moments` for middle/far, sampler
  binding, bias/fallback, host tests + offline compile, console deploy; player visual A/B at
  low camera. Gate: player confirms teeth/waving gone/world-grounded and no regressions; if not,
  iterate LOD/aniso/bias/representation (MSM/ESM) before M3.
- **M3 — performance and quality checkpoint:** stock-clock A/B 4 boots multiple scenes; verify
  budget; test all visual checklist scenes including foliage/light bleed; decide MSM vs ESM
  and whether keep default on; document verdict lines.
- **M4 — cleanup / optional stage 2:** remove obsolete middle/far D16 wide-kernel code and the
  temporary coarse strength boost only after acceptance; consider full-res mask primary or
  near-axis stability only with a separate measured perf gate; update docs and commit summary.

## 8. Review

Self-review against the codebase and hardware constraints (2026-12-29). Findings and their
dispositions in this document:

1. **VSM was the wrong default (revised).** `RG32F` variance has cancellation noise on flat or
   sloped D16 receivers (true variance ~2e-10 vs FP32 ulp ~1e-8 at `E[z²]≈0.25`) and VSM bleeds
   light with overlapping/thin casters. Revised primary to MSM (RGBA32F, 4 moments), ESM
   (R32F) as cheap fallback; VSM kept only as diagnostic baseline. (Sections 3.1, 6, 7.)
2. **Sampler binding path was vague (revised after code check).** `glsl_to_deko` renumbers
   `TEXTURE_LAYOUT(gl, set, vk)` bindings and records `ConvertedBindings::sampler[vk]`, but in
   the real mask shader PS0=0, PS1=1 and `ufBlock`=**2**, so binding 2 collides with the UBO
   and is rejected. Use binding **3**: `TEXTURE_LAYOUT(2, 1, 3) uniform sampler2DArray
   wwhdSunMoments;`, record `Shader::shadowMomentSlot = bindings.sampler[3]`, and place the
   declaration outside `#ifdef VULKAN` next to existing sampler declarations (verified against
   `build/p0_mask_nocross.glsl` and `glsl_convert.cpp`). (Section 3.4.)
3. **Source layer sampling simplification (revised).** The moment fill pass can bind the D16
   image array as a non-compare `sampler2DArray` and index the cascade layer directly; no
   per-slice D16 image views are needed. (Section 3.2.)
4. **Performance attribution needed care (kept, refined).** Full 2x primary mask failed at
   ~-28-31% fps (GPU ~24 → ~48 ms), which proves the mask pass/compare kernel is dominant but
   does not directly give a 640x360 millisecond figure; the design therefore treats the
   moment-build cost as an estimate (0.3-0.7 ms MSM) and gates on stock-clock A/B rather than
   assuming savings. Stage-2 full-res mask is explicitly not bundled. (Sections 3.2, 3.5, 5.4.)
5. **Custom pass scheduling/state is feasible but must be deterministic.** Building moments
   lazily at the first mask draw uses existing `forget_state`/barrier patterns
   (`fxaa_pass`/`radial_down_pass`), but must handle re-writes to the shadow map later in the
   same frame, scale changes (`g_shadowFrame`), scene/mode loads, and renderer-owned image
   lifetime/descriptor slots. Added explicit dirty/frame/epoch conditions and M1 checks.
   (Sections 3.2, 3.4, 6.8.)
6. **UV/layer/coarse-rect mapping is a real correctness trap (added).** Middle/far currently
   apply `wwhdCoarseUvRatio = basePixels/allocPixels` and the player's shadow-scale path changes
   layer widths; the moment chain at `basePixels` needs its own mapping helper and tests against
   the actual projection/UV trace, not the old `wwhdShadowLayerUv` ratio. (Sections 3.2, 3.3,
   5.1, 6.8.)
7. **`kTransVersion`/offline cache and `glsl_to_deko` binding count.** Adding a sampler changes
   the converted bindings count and shader hash; the mask variant must bump `kTransVersion`
   (currently 42), update `tools/switch/dksh_cache/translate.cpp` if the rewrite is mirrored
   there, and verify offline UAM compile of both P3 variants. `translate.cpp` today only calls
   the generic `gfx::area_sample::rewrite` and does not mirror the mask-specific rewrites, so
   P3 offline caching requires extending it to the full mask path. Also verify the extra
   sampler does not exceed `kMaxSamplers`/binding limits (binding 3, after PS0/PS1 and UBO
   binding 2). (Sections 3.4, 4, 5.2.)
8. **LOD/aniso remains slightly view-dependent (documented, not overclaimed).** Hardware
   moment filtering removes the discrete rotating tap comb, but mip/anisotropic LOD still varies
   continuously with camera view. This is standard and should be visually stable; if the player
   still sees breathing, fixed per-cascade LOD or reduced anisotropy is a tuning knob. (Section
   6.11.)
9. **Bias/self-shadow needs its own gate.** MSM/ESM auto-integrates over the footprint; the
   D16 caster bias/slope scaling (`shadow_bias.h`) still applies to the map, while the receiver
   compare needs a center-slope bias with the 2/65535 floor. Keep per-cascade bias constants
   uniform-driven so tuning does not recompile shaders; test flat/sloped ground and moving
   camera. (Sections 3.3, 5.3, 6.5.)
10. **Near path and crossfade retained explicitly.** Near keeps the D16 compare path and
    `rewrite_shadow_area` near kernel; crossfade alternate uses the moment helper with explicit
    derivatives. The temporary coarse strength boost is removed only for the P3 path and kept
    for the P3-off fallback until cleanup. (Sections 3.3, 3.5, 4.)
11. **Options/no-UI compatibility added (revised).** The first draft only named a Dev checkbox
    and debug command and left P0/P1/uniform/diag/scale interactions, hidden Dev options,
    settings.ini/env/headless paths, and automatic fallback without UI implicit. Added the
    effective-state rule (stability && P3 && availability), a complete interaction matrix,
    three configuration paths (Dev UI, non-Dev UI, no UI), env test overrides, fail-safe
    availability resolved before mask key/source, and option-matrix compile/console checks.
    (Section 3.6, 5.2.)

Remaining open questions for M0/M1 (not blockers to starting the prototype): actual `RGBA32F`
renderability and MSM precision on Switch, hardware anisotropy on 2D array textures, and the
real 640x360 mask pass milliseconds on the test console.

## 9. Review against the current codebase (2026-12-29)

Files inspected: `runtime/src/gfx/deko/{glsl_convert.cpp,shaders_dk.cpp,draw.cpp,
surfaces.cpp,descriptors.cpp,memory.cpp,backend.cpp,dk_shaders.h,dk_surfaces.h,shaders/*}`,
`runtime/src/gfx/area_sample.h`, `runtime/src/platform/{main_switch.cpp,settings_switch.cpp,
overlay_switch.cpp,debug_switch.cpp}`, `cmake/SwitchPort.cmake`,
`tools/switch/dksh_cache/translate.cpp`, and mask dumps under `build/p0_mask_*`.

### Confirmed as proposed

- `glsl_to_deko` (`glsl_convert.cpp:117-192`) strips the `#else` branch, keeps the Vulkan
  branch/outside lines, expands `TEXTURE_LAYOUT(gl, set, vk)` macros, renumbers samplers in
  order and records `ConvertedBindings::sampler[vk]`. Existing sampler declarations live
  outside the `#ifdef VULKAN` block, so an extra declaration must go there too.
- `shaders_dk.cpp` `set_bindings` (`~line 905`) fills `textureSlot` only from the decompiler's
  `resourceMappingVK` units; adding a separate `Shader::shadowMomentSlot` avoids changing the
  guest unit list. The key builder (`~line 1369`) currently hashes size-2112 mask inputs
  (alloc/base/near pixels, uniform, stability/P0, normaloff diag) and excludes P1; 448-byte
  blur key has only the `noblur` diag. `kTransVersion` is 42 (`line 105`).
- `is_shadow_map` (`surfaces.cpp:794`) matches rendered D16 (`format == 5`) 1024-guest maps
  with `slices <= 3`, `mips <= 1`; `make_image` picks `DkImageType_2DArray` when `slices > 1`
  and its default descriptor covers all layers, so non-compare `sampler2DArray` sampling is
  structurally possible. `draw.cpp:2715` computes per-slice `shadow_layer_scale(depthSlice)` for
  shadow targets; middle/far render at base scale into the lower-left sub-rect.
- `switch_settings::apply_at_start()` is called unconditionally in `main_switch.cpp:328`; it
  reads `switchShadow*` keys from `settings_switch.cpp:305-320` without consulting the UI or
  Dev-options flag. `debug_switch.cpp` registers commands independently. The no-UI/debug/config
  path in 3.6 is therefore achievable without changing the overlay; only the new key, setter,
  env default and checkbox need adding.
- Custom renderer shaders are native GLSL 460 files in `gfx/deko/shaders/*.glsl`, auto-globbed
  by `cmake/SwitchPort.cmake` (must be named `_fsh.glsl`/`_vsh.glsl`) and compiled to embedded
  `<name>_dksh.h`; backend includes and `code_load`s them. `shader_files.cpp` is the runtime
  WGS/WDK cache and is not the generator for these passes.
- `fxaa_pass`/`radial_down_pass` (`backend.cpp:1273/1311`) provide the correct precedent for
  fullscreen custom passes (`forget_state`, `sync_barrier`, `bind_pass_state`, `set_view`,
  fullscreen triangle via `present_vsh`, `gpu_pass_mark`).

### Issues found and corrections made in this document

1. **Binding 2 collides with `ufBlock`.** Mask dump `build/p0_mask_nocross.glsl` has
   `layout(set = 1, binding = 2) uniform ufBlock` and PS0/PS1 at bindings 0/1.
   `glsl_to_deko::slot` rejects a binding used by both a UBO and a sampler. Fixed throughout to
   binding **3** (`TEXTURE_LAYOUT(2, 1, 3)`, `ConvertedBindings::sampler[3]`,
   `kShadowMomentBinding = 3`), and documented declaration placement outside `#ifdef VULKAN`.
2. **Moment pass trigger placement is under-specified.** `prepare_stage` (`draw.cpp:488`) is
   called at `draw.cpp:2858` before `pack_uniforms`, `commit_descriptors` (2930),
   `sync_draw_check` (2936) and render-target binding (2957+). `fxaa_pass`/`radial_*` currently
   run at HUD/present boundaries, not mid-draw. Ensure the moment build runs **before**
   `prepare_stage` for the mask draw (or an equivalent pre-draw hook) so `forget_state()` does
   not invalidate state that this draw already packed; track the last shadow-map target/slices
   from the draw path (the shadow surface is sampled through guest unit PS1, not a render
   target of the mask draw). Add this as an M1 gate check.
3. **No generic renderer-image allocator exposed.** `make_image`/`free_image` are anonymous in
   `surfaces.cpp:499/544` and require a guest `Surface*`/format. New code needs an exposed
   helper for arbitrary `DkImageFormat_RGBA32_Float`/`R32_Float` mipmapped/array images, with
   `image_tile_size_fix`, `image_alloc`, `image_descriptor_alloc/write`, per-mip/layer
   `DkImageView` targets, and `image_descriptor_free_later`/`image_free_later` teardown.
   Update file table/section 3.4 accordingly.
4. **Shadow map layer/UV details need exact handling.** `is_shadow_map` allows `slices <= 3`
   (not strictly 3): require the middle/far layers or fail closed to D16. Middle/far D16
   sampling uses the guest-projected UV scaled by `coarseUvRatio = basePixels/allocPixels` into
   the lower-left sub-rect of the 2048 allocated layer; the moment chain at `basePixels` is
   normalised to the effective layer, so the moment UV must **not** include that ratio. Add a
   single mapping helper + tests for Original/Fast/High and ask for a `shadowtrace` projection
   cross-check in M1.
5. **Image heap memory risk is larger than a raw MiB count.** `memory.cpp` uses 64 MB image-heap
   chunks with LRU/pressure eviction (`issue #11`); a 43 MiB MSM allocation at Original can
   trigger a new 64 MB chunk and evict/re-upload game textures. M1 must log chunk count/free
   space/evictions and M0/M3 should compare ESM (~11 MiB) and capped 1024 moments; avoid
   assuming 43 MiB is free. (Risk #9 strengthened.)
6. **Custom sampler slots.** `begin_commands` (`backend.cpp:1407-1431`) initializes only four
   reserved samplers (1/2/3 used by present/overlay); custom moment passes need **two** more
   (nearest/clamp for exact D16 reads, linear/mip/aniso for sampling). `kReservedSamplerIds=16`
   is available but the initialization array and `sampler_descriptors` writes must be extended;
   `descriptor.cpp` guest sampler cache starts at 16 and is unaffected.
7. **Offline cache mirroring is incomplete today.** `tools/switch/dksh_cache/translate.cpp:277-293`
   only calls `gfx::area_sample::rewrite(glsl, areaFix, false, false)`; it does not call the
   mask receiver/area/diag rewrites. P3 offline DKSH caching would need that path extended;
   otherwise expect one console compile per P3 variant (and note it in the offline cache plan).
8. **Env/settings precedence differs from the draft.** `WWHD_SHADOW_SCALE` is read as a static
   initial value in `surfaces.cpp:767`, then `settings_switch::apply_at_start()` calls
   `set_shadow_scale` if the saved key is present, so the saved key can override the env default.
   The draft claimed env "wins over settings"; revised to define/test explicit precedence
   (recommended: saved key if present, env as no-key default, live debug/UI setters).
9. **Custom shader build/table accuracy.** `shader_files.cpp` is not the code generator for
   custom shader passes; `cmake/SwitchPort.cmake` auto-globs `gfx/deko/shaders` and generates
   `<name>_dksh.h`; backend `load_shaders` includes/loads them. The file table and backend text
   were corrected. Also note `noblur` (`shaders_dk.cpp:1527`) only affects 448-byte blur
   variants and is independent of P3, as the option matrix states.

### Verdict

The architecture (MSM/ESM moment pyramid for middle/far, near D16, mask shader rewrite, Dev
toggle, no-UI config paths) is compatible with the current codebase after the corrections
above. The highest remaining implementation risks are the mid-draw custom-pass hook/state
ordering (item 2), renderer-owned mipmapped image helper + descriptor lifecycle (item 3), the
43 MiB image-heap/chunk effect of MSM (item 5), and actual RGBA32F/anisotropy support on the
Switch GPU; all are explicit M0/M1 gates rather than design blockers.

## 10. Mini performance test (2026-12-29, stock clocks, console)

A throwaway prototype (`shadowp3 [0|1|2|3]` debug command, default off) was built to measure
the proposal's GPU/CPU budget before committing to the full implementation:

- **Mask side:** bit 0 of `shadowp3` replaces the middle/far wide compare loop with **one**
  hardware D16 compare lookup (`rewrite_shadow_moment_proto` in `area_sample.h`, patched after
  the normal mask rewrite). This models one filtered moment fetch; it does **not** bind a
  moment texture yet, so the actual RGBA32F/aniso/MSM lookup cost is not included in these
  numbers (the proposal's M2/M3 gate still has to measure that).
- **Moment build side:** bit 1 builds a 2-layer RGBA32F **1024x1024 7-mip** moment image
  (`z,z²,z³,z⁴`) from the middle/far D16 slices once per frame before the mask draw; 43 MiB
  image allocated on first use (`DkImageFlags_UsageRender | Usage2DEngine`, console-logged
  `[shadow-proto] moment image 1024x1024 x2 layers RGBA32F 7 mips, 42.7 MiB`). No format or
  runtime crash on Switch Maxwell; `DkImageFormat_RGBA32_Float` renders and blits.
- **First version (14 fullscreen render passes):** one base pass + 6 downsample passes per
  layer, `sync_barrier` between each. 300-frame toggle at `outset_village`: GPU 26.5 -> 33.1 ms,
  fps 27.96 -> 26.27 (**-1.69 fps**), rejected. The cost was the render-pass/barrier chain, not
  the fill math/bandwidth.
- **Optimized version:** base level filled for **both layers in one MRT pass** (two RGBA32F
  render targets), mip levels generated by **2D-engine linear image blits**
  (`blit_moment_proto_mips`, `dkCmdBufBlitImage` 2x2 box average per level, both layers), one
  custom pass + 12 cheap blits per frame. Moment image stays 1024x1024x2, 7 mips, 43 MiB.

Proper stock-clock toggle measurements (`perf_test.py toggle`, 600 frames per recording,
ABBA x2 = 4 recordings each, `--nro build/switch-dk/wwhd.nro`, console on default 384 MHz GPU;
source artifacts in `build/perf/toggle_base_vs_proto_20261229_024943.json`):

| Scene | Build | fps (sd, n=4) | 95% CI vs base | main ms | GPU ms |
|---|---|---:|---|---:|---:|
| outset_village | base (`shadowp3 0`) | 28.20 (0.05) | - | 34.10 | 26.4 |
| outset_village | proto (`shadowp3 3`) | 28.11 (0.02) | **-0.09 (+-0.09) fps** (-0.3%) | 34.22 (+0.12) | **25.8 (-0.6)** |
| windfall | base | 29.78 (0.03) | - | 31.93 | 25.4 |
| windfall | proto | 29.83 (0.06) | **+0.05 (+-0.10) fps** (+0.2%) | 31.87 (-0.06) | **24.9 (-0.5)** |

Component probe (300 frames, `outset_village`, mask-only vs base):
`build/perf/toggle_base_vs_maskonly_20261229_023644.json`: GPU 26.4 -> 25.85 ms (the
single-fetch mask saves ~0.5 ms); adding the optimized moment build (`shadowp3 1` vs `3`,
`build/perf/toggle_maskonly_vs_full2_20261229_024117.json`) adds only ~0.1 ms GPU, net GPU
~0.4-0.6 ms lower than the current multi-tap mask.

**Verdict against the rule (max 1 fps loss):** passes on this mini test; worst printed verdict
is -0.09 fps at `outset_village` (well inside the 1 fps allowance; per repo reporting rule it
is inside the +-0.09 CI and must not be called a loss), and `windfall` is flat/positive with
GPU 0.5 ms lower on both scenes. Caveats before treating this as the final gate: the
prototype's mask lookup is one D16 compare fetch rather than the real RGBA32F anisotropic
moment/MSM lookup; the moment build adds ~0.1 ms main/render-thread overhead at
`outset_village`; and only two scenes were measured. Full implementation must still measure
the real moment lookup, other demanding scenes, and image-heap/chunk pressure, but the design
has clear headroom and the mip/barrier optimization removed the only large cost found.

Temporary prototype code currently in the tree (uncommitted, off by default): new
`shadow_moment_{fsh,down_fsh}.glsl`, `dk_shadow_proto.h`, prototype pass in `backend.cpp`/
`surfaces.cpp`, mask proto rewrite in `area_sample.h`, `shadowp3` debug command and
`renderer` mode atomics. None of it is a shipped feature; full MSM/moment binding, settings/UI
and no-UI paths remain the planned M2/M3 work.
