# Sun shadow system (Switch port): current reference

Status: **Default-only** as of 2026-12-23. The Picture tab has two shadow options:
**Shadow maps** (`0.5x` / `1x` / `2x`, saved as `switchShadowScale`; default Original) and the
single **Consistent shadow detail** checkbox (saved as `switchShadowUniform`; default **on**)
that controls the near/middle mask crossfade and caster-bias scaling (and is also required for
the stability improvements below). The far/actor cascade (cascade 2 / mask layer 2) deliberately
keeps the game's side, crop depth span and caster-bias reference (apart from the fixes listed
below) whether this option is on or off, so the middle/far handoff stays the game's; under the
Dev stability switch its crop centre/depth bounds use the unclipped full slice so scene caster
bounds cannot slide the far window and pop shadows on walls when geometry is partly off-screen.
The Dev tab (behind **Show developer options**) has a single
**Shadow stability improvements** checkbox (saved as `switchShadowStability`; default **on**)
that gates the shadow stability work as one A/B switch: static near-only 2x resolution (near
2048, middle/far 1024 at Original; off restores all layers at the player's **Shadow maps**
scale), the `79ad3cd`/`df12cfd` full-slice mode-2 crop geometry with side/depth-span holds and
grid anchor, the near mode-1 x/y extent hold/grid snap/depth hold, and the coarse-layer minimum filter box.
Turning it off restores the previous live shadow crop/filter and the pre-2x resolution; the
crossfade/bias from **Consistent shadow detail**, the receiver-plane bias (also gated by
**Consistent shadow detail**), the split range guard (`baf1aa3`) and the older shadow fixes
(host map-texel origin snap, far-cascade mode-2 projection, footprint-aware filter, 60 fps
split/fade interpolation) stay as they are. Turning **Consistent shadow detail** off also
disables the stability crop/depth/near-grid changes for the middle (and near) cascades (the
static near-only 2x resolution is gated by the Dev stability switch alone) and restores the
game's hard near/middle handoff and its own live crop side (the origin snap and other older
fixes stay on). All removed options (**Shadow
details** `Default` / `Continuous` / `Continuous+` / `Detailed`, `switchShadowDistance`,
`raw shadowdistance`; **Shadow filtering** `switchShadowFiltering`, `raw shadowfilter`; Dev
**Shadow fit** `shadowfit`; old **Shadow passes** / **High**) remain gone and their
`settings.ini` keys are never read.

This page is the current-state reference and collects details that were previously only in
code comments or scattered through the research logs. The older pages are historical design
records and still describe removed modes as if they existed:
[shadow-distance-plan.md](shadow-distance-plan.md),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md),
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md),
[shadow-multipass-rewrite.md](shadow-multipass-rewrite.md).

Stop-at-each-gate stabilization plan and acceptance criteria:
[shadow-stabilization-plan.md](shadow-stabilization-plan.md). Detailed postmortem and
implementation-ready diagnostic plan for the remaining edge shimmer:
[shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).

Near/middle detail mismatch and pop-in root causes and implementation review:
[shadow-near-middle-detail.md](shadow-near-middle-detail.md).
Close-to-ground magnified shadow staircasing (vanilla issue) and the new fix directions
reviewed for it: [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md).
Proposed near-shadow gradient blur, magnification trigger and dynamic near-resolution
interaction: [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md).

Middle/far handoff abruptness (lit bushes in far vs dark in middle) analysis and recommended
mask crossfade: [shadow-middle-far-handoff.md](shadow-middle-far-handoff.md).

> Console state (2026-12-23): the static near-only 2x working-tree build was deployed
> (`crc32 ok`) and structurally verified on the console: `[shadow-map] shadow maps: near 2048,
> middle/far 1024, image 2048 (player 1.00x)`, `[shadow-filter] ... near 2048 px (12 taps x 2
> rows, 1.25x), middle/far 1024 px (8 taps x 2 rows, 1.00x) ...`, 0 failed shaders, and
> `shadowtrace` `B` rows `mapPx=2048 nearPx=2048 basePx=1024` at the Outset failure view
> (`hd_height=60`, near/middle split ~420). High, Fast and the stability A/B toggle were also
> checked (new mask variants compile once, ~1.6-2.3 s on console, 0 failed). A bias-scaling
> regression found in that build (middle slope bias halved at Original, showing self-shadow
> acne on lit middle-range surfaces with **Consistent shadow detail** on) was fixed by
> compensating slice 0 slope by `nearPixels / 1024` and matching the middle scale to the near
> world bias; a receiver-plane depth bias was then added to the mask comparison (baked on
> with Consistent shadow detail on) to prevent the remaining middle self-shadow acne on lit
> slopes without raising the caster polygon offset. The receiver-bias build was deployed
> (`crc32 ok`): `[shadow-filter] ... coarse box on, receiver bias on, 32031 bytes`, one mask
> compile (1795 ms, 0 failed), `[shadow-bias]` slice 0 slope 2.000 / slice 1 restored
> (`units 0.386, slope 0.141 -> 30.844, 0.422` at Outset). Player visual confirmation of the
> middle acne fix is pending. Host tests pass (`area_sample: ok`, `shadow_crop: ok`) and the
> NRO builds locally (`built build\switch-dk\wwhd.nro`).

## 1. What the player sees and what is fixed

**Picture > Shadow maps** (`gfxsw::shadow_scale()`, `switchShadowScale`, environment
`WWHD_SHADOW_SCALE` for a test):

| Choice | Factor | Host image | Effective layer maps | Notes |
|---|---|---|---|---|
| Fast | 0.5x | 1024x1024 | near 1024, middle/far 512 | +5-7% fps in the busiest views (Outset tall grass, lookout), straight shadow edges are wavier |
| Original (default) | 1x | 2048x2048 | **near 2048, middle/far 1024** | static near-only 2x experiment (2026-12-23): near gets High's texels without rendering middle/far at 2x; array image/clear is still 2048x2048 |
| High | 2x | 2048x2048 | near 2048, middle/far 2048 | sharper shadows, about 17-20% slower in the busiest views |

The factor is clamped to `[0.5, 2]` in both `surfaces.cpp` and `set_shadow_scale`. The guest
always thinks the maps are 1024x1024; the host image is allocated at the largest layer scale
(`nearScale = min(2, factor * 2)`, `baseScale = min(2, factor)`), 3 layers of D16
(`format 5` in guest terms, mapped to `DkImageFormat_Z16`), one mip. Middle/far render at
`baseScale` into the lower-left sub-rect of each layer and the mask scales their UV by
`basePixels / allocationPixels`; the near layer renders at `nearScale` (the full image at
Original/Fast). The shadow map array is deliberately not resampled when the scale changes: its
contents are redrawn every frame, and only its size changes (`keepContents && !is_shadow_map`
in `surfaces.cpp`).

Everything else is fixed (not a setting), except the items marked below as gated by the
Consistent shadow detail option:

- the game's **Default** three-cascade layout;
- the built-in footprint-aware sun-mask filter (`rewrite_shadow_area`, always applied to the
  2112-byte sun mask; 8x2 taps at 1024 or smaller, 12x2 at 2048 or larger);
- **Consistent shadow detail** (Picture tab, default on; the shared shadow continuity option):
  - the near/middle mask crossfade (`rewrite_shadow_area` with `kShadowCrossfadeBand = 0.10`,
    smoothstep over ±10% of the first split; see section 4) and caster-bias scaling; the
    receiver-plane bias on layers 0/1; the far-cascade world/extra caster lists;
  - the continuity-group dev ablation bits: primary-mask receiver-own (own depth/normal
    instead of the farthest-of-four gather) and normal-offset off/clamp;
  - required together with **Shadow stability improvements** for the near/middle stability
    crop/depth holds (`stability = shadow_uniform() && shadow_stability()` in `hook_027C8270`).
- **Shadow stability improvements** (Dev tab A/B, default on; the single shared dev option):
  - static near-only 2x resolution, full-slice mode-2 crop geometry with side/depth-span holds
    and grid anchor, near mode-1 x/y extent hold/grid snap/depth hold;
  - the coarse-layer minimum filter box in the mask rewrite (see section 4);
  - the stability-group dev ablation bits: lookup-single/3x3/footprint and middle-2x
    (middle cascade at 2048 inside the existing allocation).
- the far-cascade texel-quantized projection (`stabilize_far_cascades`);
- the mode-2 crop-origin snap to the **host** map texel grid for scaled maps (`hook_027C8270`);
- the 60 fps interpolation of cascade split distances and fade ranges.

Removed and no longer present in source, UI, settings, debug commands or CMake:

- `runtime/src/gfx/shadow_distance.h` and `runtime/tools/shadow_distance_test.cpp`;
- `runtime/src/gfx/shadow_fit.h` and `runtime/tools/shadow_fit_test.cpp`;
- `render::shadow_distance()` / `set_shadow_distance()`, `gfxsw::shadow_distance()` and the
  shader-variant invalidation for mode changes;
- `switchShadowDistance` / `kKeyShadowDistance`, Picture-tab rows and localized strings;
- `raw shadowdistance`, `raw shadowfilter`, `raw shadowfit`;
- `rewrite_shadow_multipass` and the per-mode mask key in `shaders_dk.cpp`.

The old `Continuous` / `Continuous+` four-cascade code (extra guest cascade buffers, four-layer
mask selection, merged world band) is gone. `is_shadow_map()` is back to `slices <= 3` and the
map size is `1x` (times the player's Shadow maps factor). `hook_027C9AFC` and `hook_027F1088`
were removed after confirming the current `build/gen` calls `f_027C9AFC`/`f_027F1088`
directly. The weak pass-through stubs `hook_02736390`, `hook_02737D54` and `hook_027984FC`
remain only because the current `build/gen` still calls them; they are no longer in
`tools/recomp/hooks.txt` and can be deleted with the next translation. `hook_0278FF3C`
(`ShadowPrePass::updateUniforms`) also remains, and reads `mNoiseWidth` for the diagnostic `N`
trace row when tracing is on (no picture change).

## 2. The game's pipeline (what is being ported)

All paths are the HD renderer's `hdLayerShadow_c`
(`decomp/wwhd_src/hd/hd_layer_shadow.cpp`) built on `agl::CascadeShadow`.

- **Layout**: `constructLayerShadow` / `initializeLayerShadow` create `mCascadeCount = 3`,
  resolution `1024x1024`, `mDistance = 80`, `mFadeDistance = 3`, initial cascade distances
  `(1400, 1600, 3900, 4100)`, scales `(0.5, 2.0, 4.0, 2.0)`, bias parameters
  `(1.25, 1.75, 0.001, 0.0001)`, depth bias `-0.2`. Per-stage tuning comes from the
  `sLayerShadowTuning` data block (the 18-float pattern the port searches for; section 3).
- **Ranges**: `calculateShadowRanges` / `drawShadowPass` compute
  `middle = clamp(2.5 * |eye - target| - 4 * heightAdjustment, 300, 1000)`,
  `far = middle + clamp(2.5 * (middle - 30), 500, 2500)`, `near = 30`, `depth = 14000`, with
  `heightAdjustment = clamp(-2 * height, -100, 900)` and
  `height = camera->mHeight + camera->mHeightOffset - 70`
  (`hdShadowCamera_l +0x280` / `+0x7CC`). Typical play values are `30 / 1000 / 3425 / 14000`
  (the log often shows a drifting `middle`, e.g. 420, so `far` near 975). Event/demo cameras
  can use hard-coded small ranges. The splits are written to the surface's
  `mCascadeCount` (`+0x254`) and split array (`+0x264`); the depth is stored at
  `mpDistances[count]`.
- **Which casters**: `drawShadowCascade` (`02737D54`) draws the model list for every cascade;
  cascades 0 and 1 also draw world/extra/opaque/translucent/effect/last lists. The game's
  retail Default leaves cascade 2 models-only (`sLayerShadowDrawExtraCascades` at
  `0x101F89DC` off), which is why far foliage/world shadows pop out/lit at the far handoff.
  While **Consistent shadow detail** is on the port sets that flag for the shadow pass, so
  cascade 2 draws the same world/extra/etc caster lists as middle (see section 3.2/3.4).
- **Caster depth bias**: one state for the whole surface, set before the cascade loop:
  `setShadowDepthBias(layer->mFadeDistance = 3)` and
  `setShadowDepthSlope(layer->mDistance = 80)` (`3/80` in normalized depth). Its world-space
  reach scales with the cascade's texel size and light-space depth range, so the coarse far
  cascade pushes casters much farther than the near cascade. This is not a receiver constant
  offset and is separate from the mask's normal offset.
- **Cascade matrices and mode**: `drawShadowPass` size 2 builds the three matrices; size 0
  calculates ranges, configures the surface, copies matrices/distances/fades into the
  environment, applies depth bias, and draws. Cascade 0 uses projection mode 1 (the game's fit,
  no square crop); cascades 1/2 use projection mode 2 (the cropped projection with
  `mCropEnabled`), whose square side is the camera frustum slice's diagonal/footprint
  (`mWorkspace.mDiameter`, `ctx+0x10C`) and whose crop origin is snapped by
  `geometry::quantizeDown` (`027C81E8`). The port switches the retail far cascades'
  `mOtherMode` from 1 (the fit projection) to 0 (view mode 2, the texel-quantized crop); see
  section 3.
- **Mask/prepass**: a 960x540 screen-space pass (scales with internal resolution) builds the
  G channel of the light buffer. Each pixel gathers 2x2 scene depth, reconstructs view-space
  position and normal, moves the receiver along its normal by
  `20 * (1 - |N.L|)^9` world units (the mask's own normal offset; not `mCascadeScales`), selects
  the shadow matrix from the three split thresholds (hard per-pixel selection, no matrix
  crossfade), reconstructs shadow UV/depth, applies the screen-space-hash dither in normalized
  shadow UV, and does two hardware depth-compare lookups weighted 0.8 / 0.2; far fade is applied
  from `uf_remappedPS[18]`. The mask shader is pixel program `PS 44D3BF00` (2112 bytes on the
  Switch path), outputs `vec4(R4i.x, R4i.y, R4i.z, R4i.x)` where green is the shadow and blue is
  normal-based softness. The dither amplitude `0.01 * uf_remappedPS[19].x` is the game's
  penumbra; `mNoiseWidth` was read on the console on 2026-12-23 via the trace `N` row and is
  **0**, so the dither offsets are zero and the two compares coincide (the dither is not a
  middle-pass stability contributor in this build).
- **Mask chain**: the primary mask is blurred in place with a small screen-space Gaussian
  (for `mBlurWidth < 6`, 3-tap ~1.36 texels; wider uses a paired shader), optionally combined
  with SSAO, then half/quarter-size mip-blurred and enlarged; lit materials sample the result.
  The shadow depth maps themselves have one mip and no hardware LOD/aniso: the compare sampler
  is linear 2x2 PCF only (`descriptors.cpp` excludes anisotropy for compare samplers). The
  game's `ShadowMap::filterDepthTexture` VSM path is unreferenced in this build.
- **Inputs to the mask**: the mask uniform block (`ShadowPrePass::updateUniforms`,
  `0278FF3C`) layout used by the game is field 4 `convertedView`, field 6 `combined[3]` (12
  vec4: three 4x4 matrices; mask sees them as `uf_remappedPS[6..17]`), field 7 the three split
  thresholds (`uf[1..3].x`; these hold the three cascade distances in arbitrary slot order —
  the mask counts how many are crossed, and code needing the near/middle split must take their
  minimum, not index 1), fields 11/12/13 the far-fade start/end/inverse (left as the game
  writes them; do not overwrite them with the environment's material fade, which ends at the
  world band and fades the models-only far cascade out to lit), and field 18/19 fade/noise.
  The environment keeps `mMatrices[3]`, `mDistances[4]`, `mFadeParameters[4]` (`+0x1D4`:
  near start, 1/(near end-start), far start, 1/(far end-start)) for materials.
- **Two contexts**: the shadow layer keeps one `ShadowContext` per TV/GamePad surface (stride
  `0x5B4`), each with its own workspace/matrices/projection; the port's hooks touch both
  contexts through the same per-context state.

The original source review (decompiled addresses, mask semantics, `mUse16Unorm`, dead
`filterDepthTexture`, open questions) is preserved in
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) section 8.

## 3. Port hooks, stability fixes and deko integration

Only these shadow hooks remain in `tools/recomp/hooks.txt`:

| Address | Function | What the port does |
|---|---|---|
| `02736C10` | `hdLayerShadow drawShadowPass` | calls `stabilize_far_cascades()`, brackets the pass with `g_in_shadow_pass`, times it as `fprof::kShadow`, restores split values pushed by the split interpolation, and calls `shadow_trace::note_pass` on pass 0 |
| `027987BC` | `updateShadowSurface` (cascade splits) | blends split distances on 60 fps blended passes; restores the game's values after the pass |
| `027FB678` | `uploadShadowEnvironment` (fade ranges) | blends cascade fade ranges on blended passes; restores the game's values after the upload |
| `027C8270` | `agl::shadow::configureProjection` | temporarily gives mode-2 crop setup the host map width/height so `quantizeDown` snaps to whole host texels; restores the guest dimensions afterwards |

The cull job hook `027C93A8` and child-10 launch `0278FEBC` are in `interp.cpp` and are
described below.

### 3.1 Far-cascade stability (`stabilize_far_cascades`, `02736C10`)

Retail far cascades use the game's fit projection (`mOtherMode = 1`), which has no texel grid
quantization and shimmers on the low-resolution maps. On the first shadow pass the port scans
MEM2 `0x10100000..0x10200000` for the 18-float tuning signature

```
1000, 300, 2, 2500, 500, 200, 30, 900, -100, 2.5, 200, 1000,
1700, 70, 1800, -1800, 80, 30   (float32 words)
```

finds the block by values (not a fixed address; works for USA/EU), sets byte `base + 0x4A`
(`mOtherMode`) to 0, and logs
`[shadow] far cascades: texel-quantized projection (tuning XXXXXXXX)` once. If the block is not
found it logs `tuning block not found, retail fit kept`. `WWHD_SHADOW_STABLE=0` keeps the
retail fit for an A/B and logs `[shadow] far cascades: retail fit (WWHD_SHADOW_STABLE=0)`.
This is an always-on stability fix, not a player option.

### 3.2 Host map-texel crop snap (`027C8270`)

The game passes `ProjectionDimensions_l { width=1024, height=1024 }` to
`configureProjection`; mode 2's `quantizeDown(translateX, dimensions->mWidth / 2)` therefore
snaps the crop origin in `1024`-based clip steps. The host map has per-layer effective widths
(`render::shadow_base_map_pixels()` for middle/far, `render::shadow_near_map_pixels()` for
near; the allocation image width is `render::shadow_map_pixels()`), so a non-integer ratio
would make the map's world texel grid change phase every time the crop centre crosses a step
while walking (the "walking-speed waves" measured in
[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) section 8). The hook:

- only acts for mode 2 with `mCropEnabled` (`ctx + 0x5A0`) for the crop origin snap; the
  mode-0 near-fit path is handled separately below;
- if the guest dimensions differ from the **effective base** map width (middle/far), writes
  that width/height into the stack `ProjectionDimensions_l` for the call and restores the
  guest values after; logs once per map size:
  `[shadow-fit] map quantize 1024 x 1024 -> 512 px (host shadow map texel grid)`; at 1024 it is
  a no-op (no stores, no log);
- records a `shadow_trace` `B` row when tracing is on (with `mapPx` allocation and
  `nearPx`/`basePx` effective widths).

The stable crop geometry, side/depth holds and near grid snap are applied to the near and middle
cascades through `gfx/shadow_crop.h` and this hook while **Consistent shadow detail** and the
Dev tab's **Shadow stability improvements** option are on (both default on; commits `79ad3cd`
and `df12cfd`). The far/actor cascade (surface view index 2, mode 2) is recorded from
`updateShadowSurface` and skips the side/depth holds and bias normalization to near so its side
(`mDiameter`), depth-span reference and mask lookup stay the game's in both option states (the
always-on host-map origin snap and far-cascade texel-quantized projection still apply). Under
`shadow_stability()` the far cascade gets the **full-slice crop centre and full-slice
light-space depth bounds** (origin snapped to the host texel grid, side kept at the game's
`mDiameter`, constant caster-bias units scaled by clipped/held depth span) and since
2026-12-25 holds its **depth span** on the same rotation-invariant diameter need (1.5
headroom / 90-step window, centred on the full-slice z bounds): without that, the
game's clipped visible-caster bounds can slide or cut the far crop window and clamp receiver
depth when a cliff/wall is only partly in view, making far wall shadows pop in and out, and
the far depth span/D16 bias would breathe as the camera turns (console-verified 2026-12-25:
far `cp10` single-valued over a 203-row ~281-degree turn trace, 53 unique with
`shadowstability 0`). The
mode-2 crop for near/middle is computed from the unclipped frustum slice
(`mWorkspace.mCorners`), not from the clipped caster-bounds workspace. Console verification
2026-12-25: a scripted Outset-village rotation/walk produced 18 `[shadow-crop]` events before
the depth-need fix (middle depth span ping-ponging `3158 -> 4096 -> 1878 -> 2435 -> 3158 ->
4096 -> 1448 ...`) and 5 after the bench load (one load-reset per context plus one middle
resize when the band changed), with near/middle/far translation and depth scales held across an
84-row `B` trace (`cp0`, `cp5`, `cp10` each 1 unique value per context), 0 failed shaders and
stock clocks.

- the side (`shadow_crop_stable_side`) is the slice's 3D diameter (largest corner-to-corner
  distance), times the 1.06 coverage margin; that is invariant under all camera rotations (yaw,
  pitch and roll) for a fixed slice shape, and a square of that side centred on the slice's
  projected bounds centre covers the whole slice (non-orthographic light projections use the
  same diameter);
- the side is held per `ShadowContext` on an 8-step-per-octave ladder with a 1.5 s (45 logic
  step) consecutive-below-deadband window: first use uses the tight ladder, growth past the
  held side and shrink use the 1.25 headroom ladder, and shrink waits for the ~41% (6-step)
  deadband to hold for the whole window; the held side is never below the current need. The
  depth span's own hold has the 1.5 headroom / 90-step window described above;
- the light-space depth span (the projection z row) is held the same way, centred on the
  current full-slice z bounds with the held span (never below the slice's depth), so D16 depth
  quantisation and the normalized caster bias do not breathe with camera orientation/band.
  Since 2026-12-25 its **need** is the slice's projected 3D corner diameter
  (`max(bounds.depth, bounds.diameter)`), which is invariant under camera yaw/pitch/roll for a
  fixed band, instead of the light-axis z extent (which changed ~2x while turning in place and
  made the hold shrink and regrow). The depth hold uses 1.5 headroom and a 90-step (3 s)
  consecutive-below-deadband window, and shrinks onto the headroom ladder; the near mode-1
  depth span uses the same diameter need. Like the rest of this crop work it is gated by both
  **Consistent shadow detail** and the Dev tab's **Shadow stability improvements**, so
  `shadowstability 0` disables it for an A/B;
- after the original call the hook patches `mCroppedProjection` rows 0/1/2 to the full-slice
  centre, held side and held depth span, before the caller composes `mSecondProjection`; the
  crop centre is snapped to a world-fixed texel grid anchored at the slice's near-plane centre
  (the grid boundary nearest the near/middle seam is preserved across a side change), and
  `mCropOrigin*`/`mCropSpan*` are updated; the game's `mDiameter` is restored after the call,
  and the worker cull job calls the same hook/state;
- the near cascade's mode-1 fit projection is also stabilised while the option is on: its x/y
  extents are held per-axis from the full-slice projected bounds with the tight 1.0 headroom
  ladder (preserving near sharpness; console-verified 2026-12-25: 1024 x 608.9 held for a
  977.1 x 597.2 need, and near `cp0`/`cp5`/`cp10` single-valued across a 409-row ~356-degree
  turn trace; `shadowstability 0` restores the live fit with 54/53/54 unique values), its x/y
  translation is snapped to whole host map texels (using `nearPixels`, with a 1 + 2/N side
  expansion so the snap cannot clip the fitted rectangle) so its texel grid no longer slides
  continuously while walking, and its light-space depth span is held the same way.

The walking/running side-lit rationale (why these terms are most visible when the shadow
direction is near a right angle to the camera) and the trace evidence are in
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md), "Why this set
targets walking/running with shadows near a right angle to the camera".

A resize logs `[shadow-crop] XXXXXXXX crop side A -> B (game G, tight T, band far F)` or
`[shadow-crop] XXXXXXXX depth span A -> B (need N, band far F)`; `shadow_trace` `B` rows record
the real game/need/used values, `C` rows record the full-slice vs clipped-workspace crop
centre/extents, full/held depth and raw coverage ratio, and `N` rows record `mNoiseWidth` when it
changes. If the running `build/gen` was translated without the `027C8270` hook, the loop logs once:
`[shadow-fit] build/gen has no 027C8270 hook ... rebuild with make_sd.py`.

`render::shadow_map_pixels()` is a simple atomic in `renderer.cpp` (default 1024), set by
deko `surfaces.cpp` when it sizes/uses a shadow map. The Vulkan/Metal/GL renderers do not set
it, so the hook/quantize fix is a no-op there until those backends expose their actual shadow
map width.

### 3.3 60 fps split/fade interpolation (`027987BC`, `027FB678`)

The split distances and fade ranges are computed once per 30 Hz logic step, so at 60 fps their
edges would step while the camera moves smoothly. On a blended pass, while `g_in_shadow_pass`
is true and `split_blend_on()` is true (environment `WWHD_INTERP_SHADOW_SPLIT` not `0`, and the
interpolation bit 16 enabled), the hooks:

- read the game's current split array (`surface + 0x254` count, `+0x264` pointer) or fade pair
  (`environment + 0x1D4`, four floats: start/1-over-width pairs);
- keep a per-surface / per-environment `SplitRec` (previous and current values, keyed by
  logic step, under `g_split_lock`; TV and GamePad surfaces have separate records);
- on the logic pass's record, set `before` from the last `after` when consecutive, `after` to
  the current values; at display fraction `t < 1` (not record or blended-record) linearly
  interpolate both values;
- for splits: if any value is non-finite, the changed amount exceeds half the magnitude, or the
  current values differ from the recorded `after`, it draws the game's exact values (camera
  cut/event ranges); fade pairs interpolate their start and end positions and rebuild
  `1/(end - start)`, failing closed on invalid widths or >50% changes;
- write the interpolated splits into the surface for the pass and restore the game's exact
  values after `drawShadowPass` (the next pass's culling job `027C93A8` reads them); write
  interpolated fades into the environment before `uploadShadowEnvironment`, then restore the exact values
  after the upload (the main scene/materials upload the same object again later);
- log the first 14 split blends as
  `[interp-fx] shadow split XXXXXXXX t ...: middle A -> B, drawn C; far ...`.

This keeps the game's Default layout; no layout transform remains. `fog_pin.cpp` uses
`interp_fx::in_shadow_pass()` so its fog copy on the shadow pass reads the normal scene fog
(the shadow pass sets no fog itself), and `fog_pin` keeps the `shadow` counter in its
`[fogpin]` report.

### 3.4 Shadow culling and the exact camera (`interp.cpp`)

Actor culling counts an actor as drawn when it is in the camera view or in any shadow cascade.
The cascade setup job `027C93A8` runs on a worker from per-frame child 10
(`hook_0278FEBC` -> `shadow_cascades_launch`). It reads the camera view (`r5`, 0x30 bytes) and
projection (`r6`, 0x80 bytes) through pointers while the main thread may already be drawing the
next pass. On passes whose cull result belongs to a 30 Hz step (the record pass and a 40 fps
blended record pass), the port copies the step's exact view/projection into the fixed guest
memory slot `mem::kFixShadowCam` and points `027C93A8` at that copy (`hook_027C93A8`), so the
next logic pass culls with the same cascades the 30 fps frame used. `WWHD_INTERP_CULL_ALL_CAMS=0`
restores the old per-pass camera choice for A/B; if the saved camera is not in the exact camera
image the worker logs
`[interp] shadow cascades: camera ... not taken from the exact camera` once. This hook is kept
even though the shadow modes are gone because the same mechanism serves 60 fps interpolation.

### 3.5 Deko map allocation, clearing and draws

`runtime/src/gfx/deko/surfaces.cpp`:

- `is_shadow_map(s)` matches `renderTarget && isDepth && format == 5 && width == 1024 &&
  height == 1024 && slices <= 3 && mips <= 1`;
- `wanted_scale_uncached` returns `min(g_shadowFrame, 2.0)` for the host image scale, sets
  `render::set_shadow_map_pixels(1024 * want)` and calls `invalidate_shader_variants()` when
  the pixel width changes (the mask filter bakes the map width); logs
  `[dk] shadow map XXXXXXXX: 1.00 -> 2.00 (2048x2048 image)`;
- `g_shadowFrame` is latched at frame start from `g_shadowRequested` (`WWHD_SHADOW_SCALE` /
  `set_shadow_scale`), and a scale change bumps `R.surfaceEpoch` so the next use resizes;
- shadow targets are excluded from content resampling on resize and from generic 2D/array
  rules; `is_shadow_target()` is the same predicate used by draw/pass marks;
- clear logging (first three clears of a run):
  `[shadow-layer] shadow map clear: first N, M slices`; GPU pass marks use `shadow` for draws
  and `shadow clear` for clears (`backend.cpp` maps those to `kGpuDraw` / `kGpuClear`).

Deko draw path facts that affect the shadow pass:

- guest viewport/scissor are scaled from the guest 1024 clip space to the host map image by
  the **per-slice effective scale** for shadow targets (`render::shadow_layer_scale(depthSlice)`:
  near `nearPixels/1024`, middle/far `basePixels/1024`), not the array allocation scale
  (`draw.cpp`); middle/far therefore render into the lower-left `1024*baseScale` region of
  their 2048 layers; the map's viewport/scissor is not resized in guest memory;
- the shadow map array is allocated at the largest layer scale (`nearScale`); the clear path
  still clears the whole image per slice (`bind_whole`), so at Original the clear writes
  2048x2048x3 (a known cost to measure/optimize before keeping this);
- depth-only false-pixel-shader optimization (`WWHD_DK_DEPTH_ONLY`): a depth-only draw whose
  pixel shader cannot change depth/stencil/memory (no discard, alpha test, `gl_FragDepth` or
  stores) runs an empty pixel shader; alpha-tested foliage casters keep theirs. In a recorded
  run only ~185 of ~3,700 shadow draws qualified (the rest discard for cutouts);
- shared-surface texture-cache optimization (`WWHD_DK_TEX_SHARED_CACHE`) caches lookups of
  shadow-map addresses while their write counter is unchanged;
- shadow casts are ~66% of all draws in busy views (~3,670-4,150 draws, ~534 per cascade in a
  forest sample) and over half the draws in a typical frame; the depth pass is a large fixed
  GPU cost. In Default at 1024 the four-spot profile (`docs/nonpgo-4-spot-profiles.md`) measured
  the shadow pass at ~0.8-1.5 ms and the shadow clear at ~0.4-0.6 ms, much cheaper than the
  removed large-map modes.
- `slot_depth_bias` / zcull handling in `draw.cpp` covers depth-biased shadow draws
  (`WWHD_DK_ZCULL_BIAS_FIX`); the game's shadow pass disables near-plane clipping
  (`PA_CL_CLIP_CNTL.ZCLIP_NEAR_DISABLE`), so casters behind the light's near plane are clamped
  rather than clipped on the host.

## 4. Built-in footprint-aware mask filter

This is the surviving stability/angle fix. It is not optional and has no UI/setting. The
shader rewrite lives in `runtime/src/gfx/area_sample.h` and is applied in
`runtime/src/gfx/deko/shaders_dk.cpp` after the area-sample gather-rays rewrite for every
pixel shader with `areaFix.fix == Fix::GatherRays && size == 2112` that is actually the sun
mask shape. The near/middle crossfade is gated by **Consistent shadow detail**; the
coarse-layer box floor is gated by the Dev tab's **Shadow stability improvements** option
(baked as `wwhdCoarseBox` in the mask source and in the mask variant key, so toggling it
re-translates the mask).

Configuration (`shadow_filter_config(map_pixels)`), selected per layer from the effective map
width (near: `nearPixels`; middle/far: `basePixels`):

| Effective map width | Major taps | Minor rows | Strength | Max line support |
|---|---:|---:|---:|---:|
| `<= 1024` (Fast 512/1024, Original middle/far 1024) | 8 | 2 | 1.00 | 9 host texels |
| `>= 2048` (Original near 2048, High 2048) | 12 | 2 | 1.25 | 13 host texels |

The rewrite generates two kernels (`wwhdShadowKernelNear`, `wwhdShadowKernelCoarse`) and a
layer-dispatch wrapper. Middle/far sample UV is multiplied by `wwhdCoarseUvRatio` (the
`basePixels / allocationPixels` ratio, 0.5 at Original) so it reads the lower-left sub-rect of
the allocated layer; its footprint uses the effective base map width while the near kernel uses
the full allocation width. `ts` (one host texel in texture UV) is `1 / allocationPixels` for
both kernels.

Algorithm (`rewrite_shadow_area` -> generated GLSL helper `wwhdShadowWide`):

- It expects the decompiled mask's sampler declaration `uniform sampler2DArrayShadow
  textureUnitPS1`, the `R127i.z/w` base UV, a normal-offset form
  (`floatBitsToInt(20.0 * intBitsToFloat(...))` or `PV0ix = 0;`), and exactly **two**
  `texture(textureUnitPS1, vec4(...))` calls. If the shape is absent or counts differ the
  source is left untouched (fail closed; `[shadow-filter]` log reports 0 calls).
- Each of the two calls is replaced with
  `wwhdShadowWide(callArgs, vec2(intBitsToFloat(R127i.z), intBitsToFloat(R127i.w)))`, so the
  game's dithered `p.xy`, layer `p.z`, compare depth `p.w`, and the 0.8/0.2 blend remain the
  game's. Only the tap kernel changes.
- The helper computes `dx = dFdx(baseUv) * mapPixels`, `dy = dFdy(baseUv) * mapPixels`
  (derivatives of the **undithered** base UV; silhouette/cut spikes are clamped to
  `taps + 1` host texels per column), then the 2x2 Jacobian singular values `smax/smin` and
  the major eigen-axis in UV space, exactly mirrored by the pure host-tested
  `shadow_footprint_plan`:
  - `smax <= 2`: the near layer returns one `texture(t, p)` (the game's single 2x2 compare;
    near/magnified pixels stay sharp); the coarse layers (middle/far, `p.z > 0.5`) instead use
    the 3x3-host-texel minimum box described below;
  - `smax > 2`: `W1 = 2 + strength * (smax - 2)` texels; fixed `taps` centers spaced
    `d1 = clamp((W1 - 2)/(taps - 1), 0, 1)` along the major eigenvector, each a bilinear PCF
    triangle of radius 1 so overlapping taps produce support `(taps-1)*d1 + 2` (<= W1, capped
    at `taps + 1`);
  - `smin > 2`: the same line is repeated on `minorTaps` rows along the perpendicular
    eigenvector with `W2 = 2 + strength * (smin - 2)`, spacing
    `d2 = clamp((W2 - 2)/(minorTaps - 1), 0, 1)`; as `smin -> 2+` rows collapse onto the line
    with no transition pop;
  - the average is returned as the compare result (the game's `0.8/0.2` weighting is outside
    the helper).
- **Coarse-layer minimum box floor** (when the Dev tab's **Shadow stability improvements** is
  on, `wwhdCoarseBox = true`): for the middle/far layers (`p.z > 0.5`) when the footprint
  is magnified (`smax <= boxLimit - 0.5`, `boxLimit = 2 + 1/strength`), the kernel samples a
  uniform 3x3-host-texel box (four bilinear compares at +-0.5 texel) instead of the game's
  single 2x2 compare; between `boxLimit - 0.5` and `boxLimit + 0.5` it smoothstep-blends the
  box with the footprint kernel. The near layer keeps its `smax <= 2` single compare. This
  targets the magnified coarse middle/far map seen face-on while walking/running (e.g. 0.68 /
  0.13 host texels per mask pixel in the captured run).
- The map widths and texel literals are baked at translation time from
  `render::shadow_map_pixels()` (allocation), `render::shadow_base_map_pixels()` and
  `render::shadow_near_map_pixels()`. The mask variant key in `shaders_dk.cpp` mixes all three
  widths for `!vertex && size == 2112`; changing any of them calls
  `invalidate_shader_variants()` (drops draw memos, keeps translated programs/compiled codes).
  `kTransVersion` is currently 35; bump it if the generated helper source changes.
- **Middle/far crossfade** (`kShadowFarCrossfadeBand = 0.25f`, **DISABLED in the shipped
  shader since 2026-12-25**, `kTransVersion` 33; `docs/shadow-middle-far-handoff.md`):
  the experiment is kept in `rewrite_shadow_area` (third projection `uf[14..17]`, far-side
  only blend, dither transfer, range guard) but `shaders_dk.cpp` passes `0`. Blending
  middle/far by view depth requires both maps to contain the same casters and aligned
  crop/bias; the far cascade is models-only and cascades 1/2 cull different actor bands,
  so the blend made cliff-wall shadows slide with camera distance and dropped far actor
  shadows near the split. Gating when re-enabled must follow the far alignment plan
  (section 6 of the page); do not turn it on before that.
- **Near/middle crossfade** (`rewrite_shadow_area(..., kShadowCrossfadeBand = 0.10f)`):
  around the first split (the smallest of the three distance thresholds in `uf_remappedPS[1..3].x`; the mask only counts them, so their slot order is not fixed) the rewrite computes both near and middle
  projected shadow UV/depth unconditionally with `wwhdShadowProject`, takes their
  `dFdx/dFdy` pairs unconditionally, and inside the ±10% split smoothstep band samples the
  alternate cascade with `wwhdShadowWideD` using the same normalized-UV dither offsets as the
  primary lookup. It writes the mixed result into both `R3i.x` and `R0i.x` so the game's tail
  `0.8/0.2 + farFade` stays intact. It matches the exact mask statement/marker shape and
  fails closed (source untouched) otherwise; only layers 0/1 crossfade, layer 2/far fade is
  unchanged. Gated by **Consistent shadow detail**: when off the mask is translated filter-only
  (no crossfade, log `crossfade off`) and the variant key differs, so toggling the option calls
  `invalidate_shader_variants()` and re-keys the mask. **Verified root cause of the first console
  regression:** using `uf_remappedPS[1].x` as the near/middle split was wrong — in the tested layout
  that slot held the far split (~1395), so layer-1 pixels evaluated `wwhdW = 0`, took the
  `layer == 1 && w < 1` branch with `blend = 1`, and sampled the near cascade instead of the middle
  map. The split must be `min(uf_remappedPS[1..3].x)`. Details and diagnostic traps are in
  `docs/shadow-near-middle-implementation.md` section 6.
- **Receiver-plane depth bias** (`wwhdReceiverBias`, gated by **Consistent shadow detail**):
  a lit receiver's shadow-space depth changes across the filter's tap footprint, so comparing
  the centre depth against neighbouring stored caster depths can self-shadow a lit slope
  (shadow acne; visible in the middle cascade with the reduced middle caster bias). For each
  lookup the kernel computes the depth gradient per effective shadow texel from the
  footprint Jacobian (`dx`/`dy`) and the receiver depth derivatives (`dFdx/dFdy(p.w)` for the
  primary lookup, explicit `dFdx/dFdy` of the alternate projection depth in the crossfade),
  multiplies by the tap-support radius (1.0 single compare, 1.5 coarse box, `0.5*W1`/`0.5*W2`
  footprint), adds a constant 2-LSB D16 floor (`2.0 / 65535.0`, required with the fixed
  world-space caster-bias reference; a degenerate Jacobian returns that floor) and subtracts
  `min((|gu|+|gv|)*radius + floor, 0.005)` from the compare reference `p.w`.
  It applies to the near, middle and far layers (`p.z` 0/1/2): far now receives world casters
  and a near-reference caster bias under **Consistent shadow detail**, and its receiver-plane
  bias is needed to stop far self-shadowing/acne when that caster bias is scaled down.
  With **Consistent shadow detail** off the generated mask bakes `wwhdReceiverBias = false`
  (the A/B keeps the game's larger caster bias there). This is a receiver-side comparison
  fix, not a caster polygon-offset increase; the crossfade alternate sample passes its own
  depth derivatives (`wwhdAltDwx/Dwy`).
- **Per-cascade caster bias normalization** (`runtime/src/gfx/shadow_bias.h`, `interp_fx.cpp`
  `update_shadow_bias_scales`, `deko/draw.cpp` shadow-target bias): the game uses one polygon
  offset for every cascade in normalized depth, so the middle map's larger light-space depth
  span and coarser texels give it a several-times-larger world-space caster bias than the near
  map. That suppresses middle wall/bush self-shadowing and makes it appear suddenly when the
  near cascade takes over. While **Consistent shadow detail** is on, the middle slice's deko
  depth-bias units/slope are scaled by the near/middle depth-span and texel ratios read from
  the cascades' `mCroppedProjection` (near slice 0 is the reference). The far slice 2 uses the
  middle slice's normalized scales (same depth-bias floor; the near/far world-span ratio sits
  below D16 quantization and made unshadowed far surfaces partially self-shadow). Gate 2
  (`shadow_bias_fixed_units`, `kShadowBiasReferenceSpan = 790`) fixes only the **constant
  polygon-offset term** to a world-space span reference under `shadow_stability()`
  (`shadowstability 0` falls back to near-relative units for A/B). The **slope term** is always
  geometry-derived (`nearSlope = nearPixels/1024`, `middleSlope = near.texel/middle.texel *
  basePixels/1024`) because it must cover the current held texel footprint; fixing it to the
  low-band reference reduced middle/far slope from 0.149 to 0.089 at band far 3425 and caused
  terrain-angle acne. The first constant-term attempt also fell below the D16 quantization
  floor, fixed on the receiver side: `wwhdShadowReceiverBias` adds a constant 2-LSB D16 floor
  (`floorBias = 2.0 / 65535.0`) to its slope term in both the normal and degenerate-determinant
  paths (`kTransVersion` 35). Console check 2026-12-25: mask bytecode 32,285 bytes compiled
  once (1796 ms, 0 failed); bias scales log fixed constant units with geometry slope
  (`near units 1.683 slope 2.000`, `middle/far units 0.546 slope 0.162` at the boot band);
  player visual confirmation pending. The stability-only far coverage patch preserves the
  game's game-depth constant scaling only when Consistent shadow detail is off. With near-only 2x the near map renders at a different
  effective width, so the near slice's slope scale is compensated by `nearPixels / 1024` and
  middle/far slopes are the 1024-reference side ratio times `basePixels / 1024`: all cascades
  keep the game's 1024-map world-space slope bias (the first console build omitted this
  compensation, halving the middle slope bias at Original and producing middle self-shadow
  acne). Under **Consistent shadow detail** `hook_02736C10` also sets the game's
  `sLayerShadowDrawExtraCascades` flag (`0x101F89DC`) for the shadow pass so cascade 2 draws
  the world/extra/opaque/translucent/effect/last caster lists too (bushes/foliage/terrain
  shadows exist in the far map instead of far being models-only/lit); this is gated by
  Consistent shadow detail, not the stability switch. Option off resets the scales to 1 and
  leaves cascade 2 models-only (the game's normalized bias).
- **Alternate-cascade range guard:** `wwhdShadowProject` returns raw `(u, v, z, w)`; before the
  crossfade samples the alternate cascade it requires `w > 0`, UV inside `[0,1]` and raw z inside
  `[0,1]`. Outside that range the alternate compare would hit the shadow-map border and return lit,
  diluting a real shadow into a light line along the split (the slope/angle missing line); the
  blend is multiplied by 0 there, keeping the primary cascade. Inside the range the crossfade still
  blends normally. `kTransVersion` 26 (`27` adds the coarse-box stability gate; `28` adds the
  near-only 2x per-layer widths/UV ratio; `29` adds the receiver-plane depth bias; `30` limits
  receiver bias to layers 0/1; `31` adds the middle/far mask crossfade; `32` makes it far-side
  only; `33` disables it in the shipped shader pending far-map alignment; `34` applies the
  receiver-plane bias to the far layer too; `35` adds the 2-LSB D16 receiver-plane floor for
  the fixed world-space caster bias; `36` adds the dev-only ablation bits and the per-layer
  middle width/config; `37` accepts the clamped normal-offset form in the lookup shape check).
  The dev-only ablation bits 0-6 (default `0`) are toggled with
  `WWHD_SHADOW_ABLATE` or `raw shadowablate`; see
  [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).
- Log on translation:
  `[shadow-filter] sun mask built-in footprint filter: near 2048 px (12 taps x 2 rows, 1.25x),
  middle 1024 px (8 taps x 2 rows, 1.00x), far 1024 px (8 taps x 2 rows, 1.00x), image 2048,
  2 calls rewritten, crossfade 10%, far crossfade off, coarse box on, receiver bias on,
  ablate 0x0 (none), NNNN bytes` (`middle` is 2048 under the dev `middle-2x` ablation bit;
  `coarse box off` when **Shadow stability improvements** is off; `far crossfade off` and
  `receiver bias off`/`crossfade off` when **Consistent shadow detail** is off). The
  `[shadow-map]` line likewise reports `near N, middle N, far N, image N (player Fx,
  stability on/off, ablate 0x...)`.

Host tests in `runtime/tools/area_sample_test.cpp` cover the config boundaries (512/1024 ->
8x2/1.0; 2048/4096 -> 12x2/1.25), the eigen/SVD plan (line/grid/cap/clamp), the generated
source shape and both texture calls, the normal-offset-removed and clamped forms, the off
config leaving the source untouched, the crossfade block and fail-closed shapes, the
coarse-layer box helper, the near/coarse per-layer config and UV ratio, the dev ablation
parser/names, receiver-own (both decompiler spellings), normal-off/clamp, lookup-single/3x3/
footprint branches, and 3-way middle/far widths/configs. Build with the pinned zig C++20:
`zig c++ -std=c++20 -D_USE_MATH_DEFINES -UNDEBUG -Iruntime/src runtime/tools/area_sample_test.cpp`.
`runtime/tools/shadow_crop_test.cpp` tests the crop side/depth-span holds, diameter side,
slice bounds, coverage, projection patch, grid anchor/snap, near mode-1 translation snap and
the `shadow_ablation::layer_scales` per-layer scale rules (`ctest -R shadow_crop`). The
removed `shadow_distance` and old `shadow_fit` tests do not exist.

Known limits of the filter (do not treat as fixed):

- **Regime gap in the shipped Default resolution:** with middle/far at 1024, typical
  footprints at the captured Outset failure view are `smax ~1.2-2.2` host texels/mask
  pixel. Coarse layers return the fixed 3x3 box for `smax <= 2.5` and the near layer returns
  one 2x2 compare for `smax <= 2`, so the v2 footprint-aware kernel is barely/not active
  there; it was tuned on removed 4608-map modes at `4.21` texels/px. The remaining edge
  shimmer is therefore mostly screen-space mask sampling and receiver reconstruction
  (farthest-of-four depth + noisy normal offset), not map-grid state. See
  [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).
- **Diagnostic build available for the regime question (2026-12-25):** dev-only bits 0-6
  (`raw shadowablate`, default `0`) isolate receiver-own, normal offset off/clamp (continuity
  bits; active only while **Consistent shadow detail** is on), lookup single/3x3/footprint and
  middle 2048 in the existing 2048 allocation (stability bits; active only while the shared Dev
  option **Shadow stability improvements** is on). Baseline `0` is the shipped 32285-byte mask.
  Mask-resolution scaling (bit 7) is deferred until bits 0-6 show screen-space aliasing is the
  remaining share; see the implementation record in
  [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md).
- The fixed tap count caps support at `taps + 1` host texels along the major axis and
  `minorTaps + 1` along the minor (9/3 at 1x, 13/3 at 2x). Extremely grazing/far receivers
  with larger footprints stay under-covered; the historical adaptive tap loops were removed
  for frame-rate loss, and a future LOD/prefiltered visibility map is the documented fallback
  (see [shadow-far-edge-waves.md](shadow-far-edge-waves.md) 3.7 B).
- Performance of this always-on filter in the Default-only build has not been measured with
  `perf_test.py` since it became unconditional; the historical filter-level measurements were
  on the removed Continuous/Continuous+ modes.
- The game's screen-space dither and normal offset are unchanged. `mNoiseWidth` was measured
  as **0** on the console (trace `N` row, 2026-12-23), so S5 dither normalization was skipped:
  its world radius is zero in every cascade and it is not a stability contributor. The
  `mUse16Unorm` runtime parameter remains an open measurement question in
  [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) 8.6.
- Default still has three cascades with a near/middle crossfade now, but the far actor seam is
  still a hard switch, the models-only far cascade remains, and caster-bias differences are not
  unified yet (deferred pending console measurements; see
  `docs/shadow-near-middle-implementation.md`). The footprint filter and coarse-layer box soften
  sampling aliasing and the crossfade hides the near/middle switch, but none recovers missing
  middle detail or fixes bias mismatch; future work is A/B'd after console verification.
- The near cascade's fitted **x/y extents** (mode 1) are now held per-axis from the full-slice
  projected bounds with the tight 1.0 headroom ladder (2026-12-25, host tests and console trace
  pass; player visual check pending), so camera yaw no longer re-scales the near rectangle; its
  translation stays snapped to host texels and its depth span is held on the rotation-invariant
  slice diameter. The light-view axes still turn with the camera (game behaviour), so a turn
  still re-rasterises the map orientation.
- **Close-to-ground blocky staircasing** is a vanilla magnification issue (present with the
  stability option and Consistent shadow detail off): when the camera is low, the near
  cascade's texel (~0.45-0.91 world units) covers several screen pixels on the ground between
  Link and the camera, and the game's single 2x2 compare cannot reconstruct a sub-texel
  silhouette. The existing filter is inactive at `smax <= 2`, and the coarse-layer box does not
  cover near. **Static near-only 2x** (recommended point 1) is implemented and gated by the Dev
  tab's **Shadow stability improvements** switch: with it on, Original allocates a 2048 image
  and renders near at 2048 while middle/far stay 1024 (High remains all 2048; Fast near
  1024/middle-far 512); with it off, all layers use the player's **Shadow maps** scale (the old
  Original 1024/High 2048/Fast 512 behavior), and the `[shadow-map]` log reports the widths.
  The array clear is still full-image and the camera-height trigger (point 2) is not
  implemented; see
  [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) section 4a for the design,
  dynamic trigger/hysteresis and review of the other directions. A proposed per-pixel
  gradient blur on magnified near pixels and its trigger/dynamic-resolution interaction are
  researched in [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md) (not implemented).
  Side effects of static near-only 2x to watch in the player's visual check (console logs,
  traces and variant checks are done; see section 4a.6 of
  [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md)): the slope caster bias is
  now compensated to keep the game's 1024-map world reach in both near and middle (slice 0
  slope scale = `nearPixels/1024`, slice 1 matched to it; without this the middle slope bias
  halved at Original and showed self-shadow acne on lit middle surfaces); the mask samples
  middle/far's 1024 sub-rect with clamp-to-edge filtering on the 2048 image, so the outermost
  half-texel of a coarse layer can blend with cleared texels (expected to sit under the
  cascade fade).

## 5. Diagnostics and debug controls that remain

| Control | Effect |
|---|---|
| Picture > **Shadow maps** (`switchShadowScale` 0.5/1/2) | live player option, saved |
| Picture > **Consistent shadow detail** (`switchShadowUniform` 1/0, default 1; the shared shadow continuity option) | live player option, saved; gates near/middle mask crossfade, near/middle caster-bias scaling, receiver-plane bias on layers 0/1, far world/extra caster lists, the continuity-group dev ablation bits (receiver-own, normal-off, normal-clamp), and is required for the stability crop/depth-span/near changes (the far/actor cascade is left on the game's values in both states); toggling logs `[shadow] consistent shadow detail on/off` and invalidates shader variants |
| Dev > **Shadow stability improvements** (`switchShadowStability` 1/0, default 1; behind Show developer options) | Single shared Dev A/B switch saved in `settings.ini`; gates static near-only 2x resolution plus the `79ad3cd`/`df12cfd` stability work (full-slice mode-2 crop/side/depth hold/anchor, near mode-1 x/y extent hold/grid snap/depth hold, coarse-layer box floor) and the stability-group dev ablation bits (lookup-single/3x3/footprint, middle-2x; active mask group forced to 0 when off); toggling logs `[shadow] stability improvements on/off`, invalidates shader variants, clears the crop hold state and rescales the shadow map (`[shadow-map]` log); applies from the next shadow pass |
| debug server `shadowscale [0.5\|1\|2]` | live test, not saved; reports current scale |
| debug server `shadowstability [0\|1]` | A/B: same as the Dev tab's Shadow stability improvements switch, not saved; reports on/off |
| debug server `shadowuniform [0\|1]` | A/B: same as the Picture tab's Consistent shadow detail switch, not saved; reports on/off |
| debug server `shadowtrace [on\|off\|mark TEXT]` | diagnostic trace, off by default; writes `[shadow-trace]` rows to the log |
| `WWHD_SHADOW_SCALE=0.5\|1\|2` | startup test override for the map scale |
| `WWHD_SHADOW_STABLE=0` | A/B: keep retail far-cascade fit instead of mode-2 quantized projection |
| `WWHD_INTERP_SHADOW_SPLIT=0` | A/B: disable 60 fps split/fade interpolation |
| `WWHD_MOD_ACTOR_SHADOW_PROOF=1` (+ optional `WWHD_MOD_ACTOR_SHADOW_DRAW_FUNCTIONS=hex,...`) | diagnostic proof that mod actors' models produce draws in `drawShadowCascade`; logs at most 64 `[mod_actor_shadow] model=... gx2_draws=... elements=...` lines |

`shadowtrace` rows (`runtime/src/shadow_trace.{h,cpp}`, one atomic load per hooked call when
off, no picture change):

- `S` once per active shadow-world draw pass (`info->mPass == 0`): layer/surface offsets,
  cascade count, fade/bias/resolution fields, split array, environment fade/intensity, sun
  vectors (`mLightDir`/`mSunPos`/`mMoonPos`) and light parameters;
- `V`: Link position/velocity/angles/eye, `last_camera` and the game camera used by the shadow
  layer (including `+0x258`/`+0x264` shadow camera fields);
- `B`: each `configureProjection` call with real dimensions (1x1 reset calls skipped): context,
  mode, width/height, crop flag, game/need/used diameter, allocation host map pixels (`mapPx`)
  and effective layer widths (`nearPx`, `basePx`), crop origin/span, cropped matrix;
- `C`: the full-slice vs clipped-workspace crop centre/extents, full and held depth span and raw
  coverage ratio (stable-crop coverage diagnostic);
- `N`: `ShadowPrePass` `mNoiseWidth` (`uf_remappedPS[19].x` source) when it changes (measured
  `0` on the console, 2026-12-23);
- `M`: per active pass, each cascade's view mode and uploaded 4x4 environment matrix;
- `MARK`, `START`, `STOP` boundaries and wall time/logic step/pass.

Log lines to look for in a Default verification boot:

```
[shadow-ablate] mask 0x0 (none)
[shadow-map] shadow maps: near 2048, middle 1024, far 1024, image 2048 (player 1.00x, stability on, ablate 0x0)
[shadow-filter] sun mask built-in footprint filter: near 2048 px (12 taps x 2 rows, 1.25x), middle 1024 px (8 taps x 2 rows, 1.00x), far 1024 px (8 taps x 2 rows, 1.00x), image 2048, 2 calls rewritten, crossfade 10%, far crossfade off, coarse box on, receiver bias on, ablate 0x0 (none), 32285 bytes
[shadow-crop] 3B5A71CC crop side A -> B (game G, tight T, band far F)
[shadow-crop] 3B5A71CC depth span A -> B (need N, band far F)
[shadow] consistent shadow detail on/off
[shadow] stability improvements on/off
[shadow-fit] map quantize 1024 x 1024 -> 512 px (host shadow map texel grid)   (only at Fast/High)
[shadow] far cascades: texel-quantized projection (tuning XXXXXXXX)
[dk] shadow map XXXXXXXX: 1.00 -> 1.00 (1024x1024 image)
[shadow-layer] shadow map clear: first N, 3 slices
```

No `[shadow-distance]`, `[shadow-multipass]`, old crop-side `[shadow-fit] ... crop side` lines or
removed-option shader variants should appear. `shadow_trace` `B`/`M` rows for Default should
show cascade 0 mode 1 and cascades 1/2 mode 2 with host map scale.

## 6. Addresses and offsets (retail RPX, debugging reference)

| Item | Address / offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `updateShadowSurface` / cascade splits | `0x027987BC` |
| `uploadShadowEnvironment` / fades | `0x027FB678` |
| `ShadowPrePass::updateUniforms` | `0x0278FF3C` (removed hook; mask uniform layout reference) |
| shadow cascade cull setup (`updateShadowView`) | `0x027C93A8`, worker child 10 `0278FEBC` |
| `agl::shadow::configureProjection` | `0x027C8270` (r3 context, r4 view, r5 mode, r6 `ProjectionDimensions_l*`) |
| `geometry::quantizeDown` | `0x027C81E8` |
| `configureProjection` mode-2 crop origin | `ctx + 0x5A0` crop; `ctx + 0x10C` diameter |
| `ShadowContext::mCroppedProjection` / `mCropOriginX/Y` / span | `ctx+0x284` / `0x5A4`/`0x5A8` / `0x5AC`/`0x5B0` |
| `hdShadowSurface_l::mCascadeCount` / `mpDistances` | `+0x254` / `+0x264` |
| `hdLayerShadow_c::mSurface` | `+0x610` |
| `hdLayerShadow_c::mResolution` | `+0x1BDC` (guest 1024x1024) |
| `hdShadowEnvironmentParameters_l::mFadeParameters` | `+0x1D4` (4 floats) |
| caster polygon offset registers | `layer+0x1B9C` (fade distance 3), `layer+0x1B98` (distance 80) |
| `sLayerShadowTuning` 18-float block | searched in `0x10100000..0x10200000`; `mOtherMode` at `base+0x4A` |
| `hdShadowCamera_l` height fields | camera `+0x280` / `+0x7CC` |
| `kFixShadowCam` guest slot | view 0x30 bytes + projection 0x80 bytes (`mem::fixed_slot`) |

## 7. Historical documentation index (removed modes retained as research record)

These pages explain how the port got here; all mode names and options in them that are not
**Shadow maps** are historical unless this page says otherwise:

- [shadow-distance-plan.md](shadow-distance-plan.md) — the removed Shadow details modes
  (Continuous/Continuous+/Detailed), original Default cascade math, density tables, shimmer
  history.
- [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) — original Wii U shadow code
  review, sampling chain, v2 footprint filter implementation record (filter levels UI is
  historical; the kernel and source shape review still apply).
- [shadow-far-edge-waves.md](shadow-far-edge-waves.md) — receiver footprint at grazing angles,
  trace capture and open follow-ups (B LOD/prefilter, C pass mismatch/far-cascade coverage).
- [shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) — crop-size analysis, host texel
  lattice, deadband/hold history; the host-texel snap survives, the crop hold does not.
- [shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) — removed
  Continuous/Low cost research.
- [shadow-multipass-rewrite.md](shadow-multipass-rewrite.md) — removed four-cascade
  Continuous/Continuous+ plan and implementation notes.
