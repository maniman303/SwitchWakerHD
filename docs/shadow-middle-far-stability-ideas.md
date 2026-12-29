# Middle/far sun shadow stability: analysis and new performant ideas

Status: **Idea 2 (conservative min-depth half-resolution LOD map) implemented and deployed (2026-12-29);
other ideas are proposals targeting the chainsaw effect on thin shadows / shadows at angle**. Current
reference: [shadow-system.md](shadow-system.md). Related history:
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-middle-far-handoff.md](shadow-middle-far-handoff.md),
[shadow-p3-debug-log.md](shadow-p3-debug-log.md),
[shadow-p3-issues-research.md](shadow-p3-issues-research.md).

Scope: what the sun shadow is, how it is constructed, placed and rendered, why the middle and far
cascades still wobble/deform/pop while moving, what previous experiments proved or failed, and new
performance-conscious ways to stabilize them.

> Test-scene rule: use Outset village/beach (trees, bushes, rocks, sloped ground, town silhouettes),
> not a sea/title save. Player confirms appearance; agents use logs/traces/counters, never screenshots.
> Stock clocks CPU 1020 MHz / GPU 384 MHz / memory 1331 MHz; check `[dk] clocks`; any GPU-visible idea
> needs `perf_test.py` at stock clocks.

**Design constraint (player, 2026-12-29):** **Consistent shadow detail is the default system and must
keep every perk of shadow stabilization.** Do not remove, move out of, or weaken any Consistent shadow
detail feature (near/middle crossfade, far extra caster lists, receiver-plane bias, crop/depth holds,
near fit snap, bias scaling). The default configuration is stability on + Consistent shadow detail on
+ P1 on, with all perks active. There is **no decoupling**: do not move, reduce, or split any
feature out of Consistent shadow detail, and do not propose stability-only variants of its perks.
No idea may depend on or assume any state of Consistent shadow detail; all ideas target the default
system with all perks active.

---

## 1. What the sun shadow is

The game's sun shadow is **not** a lighting calculation done in each material. It is a two-stage
screen-space visibility pipeline:

1. **Three cascade depth maps** are rendered from the sun's orthographic view (D16, one layer each:
   near, middle, far). They contain only caster depth; the sun direction is fixed.
2. **A screen-space shadow mask prepass** (PS 2112) reconstructs each mask pixel's world receiver
   from the scene depth buffer, selects one cascade per pixel, projects the receiver into that
   cascade's shadow map, and does a hardware depth compare against the D16 map. The result is written
   to the G channel of the game's light/mask buffer (B is normal softness).
3. The game **blurs and downsamples** that mask in screen space (3-tap Gaussian, half/quarter levels).
4. Lit materials sample the resulting **shadow mask texture**, not the shadow maps.

So "the shadow" the player sees is a **binary D16 depth comparison, evaluated on a lower-resolution
screen grid, then blurred and upsampled**. Middle and far are the second and third cascades of that
same pipeline. Their depth maps are mode-2 square crops (fixed light axis), not the near cascade's
camera-rotated fit projection.

---

## 2. How it is constructed, placed and rendered

### 2.1 Cascade layout and ranges

From `hd_layer_shadow.cpp` and `runtime/src/interp_fx.cpp`:

- 3 cascades, guest resolution 1024x1024 per layer, D16 depth (format 5), 3-layer array.
- Ranges (`calculateShadowRanges`):
  - near = 30
  - middle = `clamp(2.5 * |eye - target| - 4 * heightAdjustment, 300, 1000)`
  - far = `middle + clamp(2.5 * (middle - 30), 500, 2500)`
  - depth = 14000
- The three split thresholds are copied into the mask uniform block; the mask selects a cascade per
  pixel by comparing view depth against them (near/middle split = minimum threshold, middle/far split =
  median). The selection is a hard branch per pixel; near/middle has a 10% crossfade under Consistent
  shadow detail; middle/far crossfade is disabled in the shipped shader.

### 2.2 Middle/far map placement: mode-2 cropped orthographic projection

- Near uses mode 1 (`fitProjection` + tight rectangle), light-view axes rotate with the camera.
- Middle and far use mode 2 (`mCropEnabled`): a square orthographic crop around the frustum slice,
  fixed light axis (`GetProjectionWithAxis`), origin snapped to host shadow-map texels.
- Port stability work (`runtime/src/gfx/shadow_crop.h`, `hook_027C8270` in `interp_fx.cpp`):
  - crop side = full-slice projected 3D diameter * 1.06, held on an 8-step/octave ladder with 1.25
    growth headroom and a 45-step shrink deadband;
  - depth span need = `max(slice.depth, slice.diameter)` (rotation-invariant), held with 1.5 headroom
    and 90-step window, centered on the full-slice z bounds;
  - crop center = full-slice projected bounds center snapped to a world-fixed host-texel grid anchored
    at the near-plane center;
  - depth projection translation snapped to whole D16 steps (`2/65535` clip z) so the 16-bit depth
    grid is world-fixed too.

### 2.3 Resolution and placement in the host image

`runtime/src/gfx/deko/surfaces.cpp` (`is_shadow_map`, `wanted_scale_uncached`):

| Shadow maps | Host image | Near | Middle/far |
|---|---:|---:|---:|
| Fast (0.5x) | 1024x1024x3 | 1024 | 512 |
| Original (1x, default) | 2048x2048x3 (24 MiB) | 2048 | 1024 |
| High (2x) | 2048x2048x3 | 2048 | 2048 |

- Near renders at its own scale into the full layer; middle/far render at the player's scale into a
  lower-left sub-rect of each 2048 layer. The mask scales middle/far UV by
  `basePixels / allocationPixels` (0.5 at Original) and uses the effective width for its filter config.
- Shadow targets are excluded from internal-resolution scaling/resampling; they are re-rendered every
  frame.
- Shadow map clears are whole-allocation per slice (2048x2048x3 at Original; measured ~0.8-0.9 ms in
  earlier logs); per-layer region clear is an open performance idea (Gate 6).

### 2.4 How casters are rendered

- `drawShadowCascade`: every cascade draws the model list; cascades 0/1 also draw
  world/extra/opaque/translucent/effect/last. Retail far (cascade 2) is models-only; the default port
  system sets `sLayerShadowDrawExtraCascades` during the shadow pass so far draws the same
  world/extra lists as middle. This adds shadow draw submission (shadow draws are already ~66% of all
  draws in busy views) and is part of the default system.
- Caster depth bias: one normalized-depth polygon offset state for all cascades
  (`mFadeDistance=3`, `mDistance=80`). The port scales it per slice in `shadow_bias.h`; under
  stability the constant term uses a fixed world-space reference (`kShadowBiasReferenceSpan=790`) and
  the slope term is geometry-derived; far uses middle's normalized scale. This stops bias breathing
  with depth span/crop.
- Shadow maps are rendered depth-only; the port's depth-only draw path runs an empty pixel shader for
  non-cutout draws. Shadow map draws are a large fixed GPU/CPU cost and a known submission bottleneck.

### 2.5 Mask prepass (the receiver side)

At the 720p target the game's sun-shadow mask chain is RGBA8 (format 0x1A):

- **640x360 primary/temp** (the PS 2112 sun mask pass),
- **320x180 half** (sampled by lit materials with P1 off),
- **160x90 quarter** (P1 scales the 160x90/320x180 levels to 2x so materials sample 640x360; P1 costs
  about -0.4% fps and is currently off in `build/user_settings.ini`).

The game's 960x540 light buffer is a separate surface; the mask chain above is the shadow mask chain.

Each mask pixel:

1. Gathers scene depth (game: 2x2 `textureGather`; port `rewrite_shadow_receiver` under stability:
   8 `texelFetch` of a 3x3 neighborhood, bilinear-interpolated center depth, rebuilt center normal).
2. Reconstructs view position/normal; applies the game's normal offset
   `20 * (1 - |N.L|)^9` world units (up to 20 world units, several middle/far texels).
3. Selects a cascade by view-depth thresholds (hard per pixel; near/middle crossfade is part of the
   default system; far crossfade disabled).
4. Projects into the cascade's shadow map, applies the caster bias, does two hardware depth-compare
   lookups weighted 0.8/0.2 (dither `mNoiseWidth` measured 0, so both compare UVs coincide; the port
   reuses the first filtered result when they are equal).
5. Writes shadow visibility in G and normal softness in B.

The mask pass runs at 640x360 over a 1280x720 depth buffer: a fixed lower-resolution screen grid. The
receiver rewrite fixes the corner/center depth mismatch, but the shadow result is still evaluated on
that grid, then blurred/downsampled.

### 2.6 Lookup filter in the mask shader

`runtime/src/gfx/area_sample.h` rewrites the mask's shadow lookup:

- The shadow sampler is a hardware **depth compare** sampler: D16, one mip, linear 2x2 PCF only;
  deko3d excludes anisotropic filtering for compare samplers.
- The software rewrite replaces the game's two compare calls with a footprint-aware kernel:
  - screen-space `dFdx/dFdy` receiver-plane footprint (the P0 analytic footprint was removed);
  - SVD of the shadow-UV Jacobian gives `smax/smin` and the major eigen-axis;
  - wide kernel: fixed tap count (8 taps x 2 rows at 1024, 12 x 2 at 2048; middle/far coarse strength
    x1.5), taps along the major eigen-axis spaced <= 1 texel, support `2 + strength*(smax-2)` capped at
    `taps+1`;
  - fixed boxes under stability: **near/middle `wwhdShadowBox5`**, now a true 5-tap cross (center + 4
    neighbors) for `smax <= 4`, blended to the wide kernel over `smax 4..5`; **far `wwhdShadowBox`**
    (4 bilinear compares at +-0.5 texel) for `smax <= boxLimit-0.5` (about 2.17 at 1024), blended over
    about 2.17..3.17;
  - receiver-plane depth bias (`wwhdReceiverBias`, legacy center bias) is active in the default
    system; per-tap bias was removed with P0;
  - duplicate compare reuse when both game compare UVs are equal.
- Middle/far crossfade is disabled; near/middle crossfade is part of the default system (Consistent
  shadow detail).

---

## 3. Why middle and far shadows are still not stable

The earlier map-state drift (crop side breathing, center/depth jumps, host-texel fractional phase,
D16 depth re-rounding) is mostly fixed. What remains is a combination of **sampling**, **handoff**,
and **caster coverage**.

### 3.1 Binary D16 compare + bounded PCF + no mip/aniso

The shadow map is a binary D16 depth map. The compare sampler has one mip and no anisotropic
filtering. The mask's software filter is a bounded approximation:

- Middle/far texels cover roughly 3-10 world units at Original (middle side ~4.4k world units over 1024
  texels; far much larger). A mask pixel's footprint at grazing/far can be 1-4 shadow texels, and at
  extreme grazing 20-50 texels along the view direction.
- `wwhdShadowBox5` covers only `smax <= 4` (near/middle) and the far box only about `smax <= 2.17`.
  Above that, the wide eigen-axis kernel is capped at 8 or 12 taps along the major axis and 2 minor
  rows, with support capped at `taps+1` (9/13 texels). Extreme footprints exceed the cap.
- Each tap is a hardware 2x2 bilinear compare. With a binary compare, sampling a minified map at
  discrete taps produces low-frequency moire beats; as the camera moves, the footprint size/orientation
  and tap phases change, so the beat pattern moves: multi-pixel waves/deformation, not pixel noise.
- Fixed box -> wide kernel branch transitions change kernel shape/orientation with footprint; even
  with blend bands, crossing them changes the filtered edge. The P1 group failure showed that raising
  map resolution/tightening crop without matching filter support makes the moire worse, not better.

### 3.2 Screen-space mask grid and mask chain

The mask is evaluated at 640x360 over 1280x720 depth, then blurred/downsampled. P1 (part of the
default system) raises the small downsample levels to 2x so materials sample 640x360 instead of
320x180, but the primary pass remains 640x360. A world-space shadow edge is resampled onto this fixed
lower-resolution grid before lighting. As the camera moves, the edge sweeps across mask pixels and the
blur/downsample chain; this adds stair steps and low-frequency beating independent of shadow-map state.
Full 2x primary mask failed the perf gate (~-30% fps); P1 costs about -0.4% fps.

### 3.3 Cascade split movement and middle/far handoff

- The middle/far split distance moves with camera boom/height (`middle` depends on `|eye-target|` and
  `heightAdjustment`; `far` follows `middle`). The mask hard-switches cascade per pixel at the split.
- The far map is coarser and has a different crop. The default system draws the same world/extra
  caster classes in far and aligns far bias, so content matches better than in earlier attempts;
  far crossfade remains disabled in the shipped shader because earlier attempts slid cliff-wall
  shadows and dropped far actor shadows before that alignment.
- Result: as the split moves, the seam between middle (1024 map, 5-tap cross) and far (huge crop,
  4-tap box) sweeps across stationary ground/walls and foliage; shadows can change sharpness/darkness
  at the seam, and far is coarser than middle.

### 3.4 Thin/animated alpha-tested casters

Grass, palms, bushes and twigs are alpha-tested in the shadow map; coverage is binary per texel. As
the camera moves or foliage animates, texels flip in/out of the map, so thin shadows change shape and
flicker. Box/wide filters soften the pattern but cannot recover sub-texel coverage; this remains the
documented "palm/grass shadows still change with animation/walk" residual.

### 3.5 Receiver-side normal/offset/bias

- `rewrite_shadow_receiver` rebuilds the normal from center/+u/+v differences of the 3x3 neighborhood;
  on rough/angled/silhouette pixels, finite differences and D16 quantization can jitter the normal.
  The game's normal offset `20*(1-|N.L|)^9` can move the lookup by up to 20 world units, i.e. several
  middle/far shadow texels. Normal jitter therefore shifts the lookup by multiple texels.
- The default system has receiver-plane bias active; P0 (analytic footprint and per-tap bias) was
  removed because it had no conclusive effect and cost performance. Remaining receiver-side effects
  are the normal jitter and the large normal offset, plus filter branch transitions changing tap
  geometry.

### 3.6 Far cascade density

The far cascade is a huge square crop (diameter proportional to far range) over 1024 texels; its texel
world size is several times middle's. Its filter cap is the tightest (4-tap box up to ~2.17 texels).
The default system draws the extra world/extra lists in far so caster content matches middle (this
costs extra shadow draw submission). Far side/depth holds are on, so far map-state drift is mostly
fixed; the remaining far issues are sampling and handoff.

---

## 4. What previous experiments proved and what failed

Use this list to avoid repeats:

- **P3 moment maps (removed as failed experiment):** 512x512x2 RGBA32F, 5 mips, fill pass sampling
  D16 with nearest, mip blits, mask `textureGrad` with aniso 4x. It wobbled/deformed while moving
  (512-capped point-sampled map, 2-moment VSM light bleeding/variance, view-dependent aniso/mip
  filtering, coverage normalization) and raised GPU load (RGBA32F 16 B/texel, aniso/trilinear
  sampling, 8 blits + 4 barriers/frame, 10.7 MiB image). Lessons: no point-sampled prefilter, no VSM
  light bleeding, no expensive float targets/aniso mips, no per-frame full barriers unless tiny.
- **P1 stability group (reverted):** near fixed light axes, rectangular crop, middle/far 2x,
  weighted normal, alpha bias, split/cull alignment, split hold as one group made flat/right-angle
  waves worse. Raising map texels per mask pixel without matching world-space filter support
  amplified moire. Wide split hold widened the layout and was visibly worse.
- **Full 2x primary mask:** failed perf hard (~-30% fps, GPU ~24 -> ~48 ms).
- **Near gradient blur:** prototyped and removed; not visibly effective, added cost.
- **Global wide fixed boxes / adaptive 1-texel tap loops:** blur near, under-cover grazing, or destroy
  frame rate; rejected.
- **Dither normalization:** `mNoiseWidth` measured 0; dither offsets are zero; not a contributor.
- **Normal-offset removal (`normaloff`):** ablation showed little change at steep angles; do not
  remove globally. `noblur` exposes raw staircase; blur participates but is not the whole cause.
- **VSM/ESM/MSM, coverage/MSAA maps, PCSS, temporal accumulation/TAA, perspective/trapezoidal maps:**
  rejected for cost/bleeding/ghosting/complexity.
- **What worked and should be kept:** crop/depth holds + host-texel origin snap + D16 depth snap;
  receiver center-depth/normal rewrite; fixed boxes; eigen-axis wide kernel; far side hold/depth
  snap; fixed world-space caster bias; P1 final-resolution mask chain (small cost, part of the
  default system); 5-tap cross optimization (performance); min-depth half-resolution LOD map (Idea
  2). P0 (analytic footprint, per-tap bias) was removed.

---

## 5. Ideas

Status: **Idea 2 is implemented and deployed** (details below). The other ideas target the chainsaw
effect on thin shadows and shadows at angle. "Zero GPU" means CPU/uniform only; "ALU only" means no
extra texture reads or passes.

### Idea 1 (targeted caster state): thin-caster coverage stabilization

**What:** for shadow-map draws of alpha-tested foliage/grass/twigs, lower the alpha-test threshold
slightly (e.g. 0.5 -> 0.35) or use conservative coverage if available, so thin leaves/grass cover more
texels instead of flipping binary as the camera or foliage animation moves. Apply only to foliage
caster classes (or all shadow draws), not near solid geometry.

**Why it targets the chainsaw:** thin shadows saw-tooth because thin casters are binary in the D16
map; at grazing angles one texel flip moves a long shadow line. Stable/thicker coverage removes the
binary flips. No extra pass or target; state-only per caster class if the game's alpha-test reference
is accessible in the shadow draw path.

**Risk:** thicker/darker foliage shadows, shape change; A/B foliage views; do not apply globally
without check. No extra fill cost.

### Idea 2 (implemented): conservative min-depth half-resolution LOD map

**What:** renderer-owned 2-layer Z16 image at `basePixels/2` (512x512 at Original, 256 at Fast, 1024
at High), filled from the game's D16 middle/far layers (layers 1/2) with the **minimum depth** of each
2x2 block. The mask samples it with the existing hardware compare sampler (compare function 3 =
Lequal, linear/clamp) and the normal filter when the full-res footprint `smax` exceeds 4 full-res
texels; otherwise it keeps the full-res path. At half-res the LOD footprint is half, so the fixed
5-tap cross covers full-res `smax` 4..8, and the wide eigen-axis kernel covers above that at half-res
scale (full-res 8..16+). LOD layer 0 = middle, layer 1 = far; LOD UV is the effective layer UV
(`p.xy / wwhdCoarseUvRatio`), layer `p.z - 1.0`.

**Why it targets the chainsaw:** the teeth come from the rotating eigen-axis wide kernel and binary
compare map at larger footprints. Using the half-res min-depth map keeps the fixed, view-independent
5-tap cross for the common chainsaw range (full-res `smax` 4..8), and extends the bounded kernel cap
to 2x the world footprint. Min depth (nearest occluder) is conservative: thin casters never disappear
from a block; shadows may be slightly thicker at coarse levels. No moments/VSM, no RGBA32F, no
aniso/mip sampling, no mip blits. The fill is 2 layers x 512x512 = 524k fragments, 4 D16 fetches each
(~2.1M fetches), 1 MiB output, plus two Fragments barriers per frame.

**Implementation facts:** `runtime/src/gfx/deko/shaders/shadow_lod_fsh.glsl` writes min depth via
`gl_FragDepth` to the Z16 LOD image; `runtime/src/gfx/deko/dk_shadow_lod.h` / `backend.cpp` own the
image, source D16 R16_UNORM 2D views, fill pass and per-frame trigger; `draw.cpp` binds the synthetic
sampler at Vulkan binding 3 for the mask shader (`sunShadowMask`/`shadowLodSlot`); `area_sample.h`
generates `wwhdShadowKernelCoarseLod` and dispatches at `smax > 4`; `kTransVersion` 83. Dev tab
checkbox **Shadow LOD: min-depth half-resolution middle/far** (`switchShadowLod`, on by default,
saved), debug `shadowlod 0|1`, and `WWHD_SHADOW_LOD=0` in `[dev]` for startup A/B; `shadowstability
0` disables all stability work. Threshold 4 was chosen so the chainsaw range uses fixed box5 instead
of the rotating wide kernel.

**Next tuning/extension:** quarter-resolution LOD (256x256 at Original) for extreme grazing/thin
shadows; choose LOD level by major footprint (anisotropy-aware) so the minor axis is also covered;
measure fill pass and mask cost at stock clocks; check thin palm/grass shadows and no LOD transition
pop. Min-depth thickens shadows at coarse levels; blend full/LOD over a narrow `smax` band or use
min/max (Idea 3) if visible.

### Idea 3 (optional refinement): conservative min/max depth hierarchy for thin-caster edges

**What:** store min and max depth per coarse block (e.g. 256x256 and 64x64, RG16_UNORM) from the D16
layers. In the mask, for large footprints, fetch min/max of the covering blocks: below min -> lit,
above max -> shadowed, inside -> fallback to D16 PCF. Also gives a cheap ambiguity/edge diagnostic.

**Why it targets the chainsaw:** min/max preserves thin casters (min is the caster, max the
background) and can identify blocks that contain a depth step (thin/edge) so the expensive filter is
only used there; it complements the min-depth LOD by avoiding over-thickening or by detecting
thin-caster coverage. Conservative: no light bleeding.

**Cost:** small fill pass, 2 channels, no float; mask adds coarse fetches and a branch. **Risk:**
edge pixels still use full-res kernel; extra pass/barrier; prototype only if Idea 2 needs refinement.

### Idea 4 (research, perf-gated): sub-texel edge-fit shadow reconstruction

**What:** along the receiver's footprint major axis, sample two adjacent shadow-map texels (or a
small 4-tap cross) and detect the depth step; estimate the sub-texel edge position and compute a
smooth coverage instead of a binary compare. Only for pixels with a detected depth discontinuity
(thin/angled edges), so most pixels keep the cheap box5/LOD path.

**Why it targets the chainsaw:** the teeth are binary compare transitions; an edge-fit produces a
continuous edge position that moves smoothly as the camera moves, instead of jumping texel by texel.
**Cost:** 2-4 extra fetches/ALU only on edge pixels; must be bounded and perf-gated. **Risk:**
research-grade, foliage/corner ambiguity, fail-closed; not first-line.

### Idea 5 (small mask pass): edge-directed mask smoothing

**What:** in the existing mask chain (or a small pass on the mask), blur along the local shadow-edge
direction instead of isotropically: compute the mask gradient (G channel) and take 2-3 taps along the
edge tangent, weighted to avoid crossing the edge. Could reuse the existing 3-tap Gaussian pass or add
a tiny 640x360 pass.

**Why it targets the chainsaw:** the chainsaw teeth are multi-pixel sawtooth along the shadow edge;
an edge-directed filter smooths along the edge without blurring across it, reducing teeth visibility.
**Cost:** small screen-space pass, no extra shadow-map taps; much cheaper than full-res mask.
**Risk:** can soften thin shadows; gradient estimate noisy at thin edges; A/B; keep P1 final mask chain
(default on).

### Idea 6 (small pass): depth-aware final mask upsample

**What:** the game's final mask enlarge (160x90 -> 320x180 or the P1 equivalent) is bilinear; use a
4-tap depth-weighted filter (scene depth) so the low-res mask does not bleed across silhouettes and
thin shadow edges are reconstructed more sharply. Cost: small pass (57k pixels, 4 depth taps).
**Why it targets the chainsaw:** reduces screen-grid stair steps/teeth from the mask chain for thin
shadows; complements Ideas 2/5. **Risk:** depth binding/rewrite; may slightly sharpen/ring; A/B.

### Idea 7 (targeted caster state): thin-caster depth thickness / per-class caster bias

**What:** for thin alpha-tested foliage casters, add a small depth bias or minimum depth thickness so
the caster depth does not sit right on the receiver compare boundary and flip as the map grid phase
changes; apply per caster class only. **Why it targets the chainsaw:** reduces thin-shadow
dropout/flicker at angle. **Risk:** contact/acne/detachment; A/B; no extra GPU cost. Skip if Idea 1
coverage is enough.

### Idea 8 (bounded tap/ALU): anisotropy-aware fixed line on the LOD map

**What:** for high-anisotropy footprints (thin shadow at grazing angle), instead of the rotating wide
eigen-axis kernel on the full-res map, use the min-depth LOD map with a **fixed line of 5-7 taps
along the footprint major axis** (spacing <=1 LOD texel, support bounded) and 2 minor rows only when
needed. Since the LOD map halves the footprint, the line is shorter; quantize/blend the line
orientation to avoid per-frame rotation. **Why it targets the chainsaw:** attacks the teeth on long
thin shadows at angle while staying within the existing tap budget. **Cost:** same or fewer taps on
the LOD map; ALU for footprint; measure. **Risk:** orientation quantization could pop; test; maybe
combine with Idea 2 quarter-res.

**Budget note:** per-layer shadow clear (Gate 6) and a static caster cache can free budget for the
LOD fill/mask work; the LOD fill is tiny (1 MiB output, ~2.1M fetches) but measure stock-clock perf.

---

## 6. Suggested order and decision tree

Baseline for every idea: the **default system** (stability on + Consistent shadow detail on + P1 on)
must keep all perks and show no regression.

1. **Idea 2 (implemented):** A/B `WWHD_SHADOW_LOD=0` vs `1` at stock clocks; check thin palm/grass
   and angled shadows, LOD transition, fill pass time, `[dk] clocks`. Tune threshold 4, quarter-res,
   or anisotropy if residual.
2. **Idea 3** (min/max) if Idea 2 thickens thin shadows or needs edge detection.
3. **Idea 1** (alpha-test coverage) for remaining thin foliage chainsaw.
4. **Ideas 5/6** (edge-directed mask smoothing / depth-aware final upsample) for residual screen-space
   teeth; cheap.
5. **Ideas 4/8** (edge-fit / anisotropy line) only if residual and perf budget.
6. **Idea 7** if thin-caster depth flipping remains.

Stop when the player accepts the residual; do not stack unmeasured GPU work. Every GPU-visible idea
needs stock-clock `perf_test.py` and `[dk] clocks`.

---

## 7. Explicitly not recommended / repeats

- P3 moment maps (VSM/2-moment, RGBA32F, point-sampled, aniso/mip) — removed as failed experiment.
- VSM/ESM/MSM, coverage/MSAA maps, PCSS, temporal accumulation/TAA, perspective/trapezoidal maps.
- Full 2x primary mask (failed perf); full-res mask without a cost budget.
- Raising middle/far map resolution or tightening crop without matching filter support (P1 group
  failure).
- Wide split hold (widened layout, visibly worse); global wide fixed boxes; adaptive 1-texel tap
  loops; dither normalization (mNoiseWidth=0); normal-offset removal.
- Extra shadow passes/draws (third/fourth world cascade, far extra lists across the whole far range)
  without measured CPU budget.
- Screenshots for verification; use logs/traces/counters and player confirmation.

---

## 8. Measurement checklist

- Scene: Outset village/beach, TV and GamePad contexts.
- Logs/traces: `shadowtrace` `S/V/B/M/C/N` rows; `[shadow-crop]`, `[shadow-filter]`, `[shadow-bias]`,
  `[shadow-map]`, `[shadow-lod]`, `[dk] clocks`, `[dk] GPU passes` (look for `shadow LOD fill`),
  `[dk] surfaces` uploads/evictions.
- A/B: `shadowstability 0|1`, `shadowp1 0|1`, `shadowlod 0|1`, `shadowscale 0.5|1|2`,
  `WWHD_INTERP_SHADOW_SPLIT=0`; temporary diagnostics only behind Dev/off by default, removed before
  shipping. Every A/B option has a Dev tab switch (shared or unique).
- Performance: `tools/switch/perf_test.py` at stock clocks; check `[dk] clocks`; report verdict lines
  as printed; do not call differences inside the interval gains/losses.
- Host tests: `area_sample_test` (`area_sample: ok`), `shadow_crop_test` (`shadow_crop: ok`), offline
  DKSH/UAM compile of changed mask variants, NRO build/deploy, `0 failed` shaders.
- Player acceptance: walking/running, turning, low camera/grazing ground, middle/far seam, thin
  palm/grass shadows, cliffs; no regression near sharpness/contact/acne.

---

## 9. Fundamental fix plan: stop shadows changing shape with camera movement

Status: **plan only** (2026-12-29). The recent workarounds were tried and reverted:
P0 removed as inconclusive/costly; anisotropy-aware half/quarter LOD + LOD line reverted (eroded
angled edges); steep-angle blur (1.5x/1.75x, footprint or terrain-camera angle) reverted as a
workaround. The accepted baseline is back to `kTransVersion` 83: half-res min-depth LOD at
`smax > 4` + P0 removed.

### 9.1 Why the shadow changes shape

The shadow map is now world-fixed (crop/depth/host-texel snap, D16 depth snap, fixed caster bias),
so map drift is no longer the main cause. The shadow **value** is still not a fixed function of
world position. These stages depend on the camera:

1. **View-dependent filter:** the mask lookup uses screen-space `dFdx/dFdy` to pick kernel width,
   orientation, LOD level, and blur strength. Moving the camera changes the footprint and therefore
   the filtered shadow edge even with a perfectly static shadow map.
2. **Screen-space receiver reconstruction:** the mask rebuilds receiver position/normal from a 3x3
   depth neighborhood finite difference, then applies the game's normal offset (up to 20 world
   units). At grazing angles, small depth/normal errors shift the shadow lookup by several shadow
   texels; that jitter moves with the camera/depth-grid phase.
3. **Moving low-resolution mask grid:** the mask is evaluated at 640x360, then blurred, downsampled
   and upsampled. As the camera moves, that grid sweeps across world-space shadow edges.
4. **Non-band-limited visibility:** binary D16 compare + linear 2x2 PCF sampled at moving phases is
   not a smooth world-space signal; discrete taps produce moire/chainsaw patterns that move.

Full HD (internal 1920x1080 scaled to 720p) greatly reduces the issue because it makes the mask
grid and depth texels 1.5x finer and shrinks the footprint. That confirms the problem is
screen-space sampling/reconstruction, not shadow-map texel density. Full HD tanks performance
because every pass scales.

### 9.2 Required invariant

For a fixed receiver world position and depth, the shadow result must be **identical regardless of
camera position/orientation** (apart from ordinary screen-pixel resampling). It must not depend on
screen-space derivatives, camera distance, reconstructed-normal noise, or mask-grid phase.

### 9.3 Plan (in order)

1. **Isolate the dominant camera-dependent stage with existing diagnostics**
   - `shadowdiag normal` (no receiver normal offset): if shape movement drops sharply, normal
     reconstruction/offset jitter is a primary cause.
   - `shadowlod 0`: if movement changes noticeably, the footprint-driven LOD/filter path is
     contributing.
   - `shadowstability 0`: confirms the receiver rewrite/crop/filter group; do not ship this state.
   - Build one temporary fixed-world-space-kernel variant (no `dFdx/dFdy`-driven width/orientation/
     LOD/blur) to test the filter independently of mask resolution.
2. **Make the filter camera-independent**
   - Replace the screen-footprint-driven kernel selection with a fixed world-space/world-texel PCF
     radius (or a fixed world-space prefiltered shadow map). No footprint-dependent strength,
     orientation, LOD threshold, or blur. Same world-space receiver -> same filtered value from any
     camera angle.
   - Keep the existing world-fixed map state (crop/depth/texel snap, fixed caster bias).
3. **Stabilize the receiver**
   - Stop rebuilding the normal from depth finite differences at grazing angles (or use the game's
     smooth interpolated normal; only use the reconstructed normal where it is stable).
   - Clamp or remove the large view-dependent normal offset if the diagnostic shows it shifts the
     lookup; measure contact/acne tradeoff.
4. **Make the visibility signal band-limited before the mask grid samples it**
   - Preferred: prefilter the shadow map in world space (mip/moment/min-max hierarchy). P3 failed
     with a 512-capped, point-sampled 2-moment RGBA32F map (wobble/bleeding/cost); that is not proof
     world-space prefiltering cannot work, but it must be full-resolution and carefully costed.
   - Or evaluate the mask at near-final resolution (1.5x = 960x540 or full 1280x720). Full 2x
     primary mask failed at ~-30% fps because the mask pass is heavy (8 depth fetches + normal
     rebuild + many taps); simplify receiver/filter first so a higher-res mask can fit the budget.
   - A fixed world-space kernel + smooth visibility should make 640x360 -> P1 640x360 resampling
     behave like normal texture sampling instead of moving chainsaw teeth.
5. **Temporal accumulation/TAA only if residual remains**, not first (ghosting/disocclusion risk).
6. **Validate** with logs/counters and player walking/turning on flat and sloped terrain; stock
   clocks; no screenshots.

### 9.4 Do not repeat

- More blur strength, earlier blur thresholds, anisotropy LOD/quarter mip/line kernels, or
  view-dependent kernel tuning: they change the shadow shape with the view by construction and
  cannot satisfy §9.2.
- Raising shadow-map resolution/crop tightening without matching world-space filtering (P1 group
  failure: amplified moire).
- Full 2x primary mask without a cost budget.
