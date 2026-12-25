# Near-shadow gradient blur: research and design review

Status: **research and design record (2026-12-23)**. No runtime code implements this page.
Update (2026-12-23): the dynamic near-only 2x trigger and the near gradient blur were
prototyped and console-tested, then removed at the player's request: static near-only 2x
worked better, and the blur was not visibly effective (including after strengthening it to
a 4x4 grid with a 1024-reference footprint and near/middle edge fade). This page remains
the design review for any future attempt. The player proposed a "gradient blur on the near shadow": when the camera
is high, do not blur and do not use 2x near resolution; the closer the camera gets to the
ground (the player suspects camera angle may be the better trigger than height alone), the
blurrier the near-camera part of the shadow becomes, together with the planned dynamic
near-resolution trigger with hysteresis/dwell. The aim is to hide the vanilla close-ground
near-shadow staircasing progressively where it is visible, not uniformly.

Point 1 of the plan in
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) 4a — **static near-only 2x
resolution** (near renders at up to 2048, middle/far at the player's **Shadow maps** scale
inside a 2048-allocated array) — is being implemented in the renderer at the time of
writing. It is an uncommitted working-tree experiment with host tests passing, a local NRO
built, and structural console verification done (logs, traces, variant checks, 0 failed
shaders); the player's visual confirmation is still pending. This page treats it as the
baseline the blur would layer on.

Related pages:
[shadow-system.md](shadow-system.md) (current reference),
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) (vanilla magnification issue,
sections 2 and 4a),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md) (cascade density, crossfade),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md) (footprint filter history and rejected
boxes),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (original mask/pipeline review),
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md) (crossfade
implementation record).

> **Test-scene rule:** use the Outset village/beach save with the camera at its lowest
> reachable height over ground between Link and the camera, and also at a high/raised camera
> for the "do not blur / do not switch to 2x" control. Do not use a sea/title save. Agents
> must not take screenshots or run capture commands; use logs, traces, counters and numeric
> checks, and ask the player to confirm appearance.

---

## 1. What is confirmed, and what this document confines itself to

The player's A/B on Outset established:

- the blockiness is present with the Dev tab's **Shadow stability improvements** off and with
  **Consistent shadow detail** off, so it is a vanilla near-shadow magnification issue;
- **Shadow maps: High** (2x all three maps) helps, so halving the shadow-map texel size halves
  the block size on screen: the leading cause is near-cascade shadow-map texel magnification;
- at the low-camera Outset trace (`hd_height=60`, `middle~420`), the near cascade is
  anisotropic at ~0.91 x 0.45 world units per 1024 texel, and the ground 30-100 units in front
  of the camera is magnified ~2-6x (one shadow texel covers ~2.5-7.6 mask pixels; table in
  [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) 2.2).

This page answers one question: **can a per-pixel, progressive ("gradient") blur on the near
shadow hide the remaining magnification staircasing, how should it be triggered, and how does
it combine with the near-only 2x resolution work?** Everything marked **verified** is read from
the current tree/docs; anything marked **model** or **speculative** needs a console trace,
measurement or player confirmation before it becomes a claim.

Explicitly **not** revisited (already reviewed and rejected in
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) and
[shadow-far-edge-waves.md](shadow-far-edge-waves.md)):

- mipmaps / anisotropic filtering for the compare sampler (magnification reads mip 0; the
  compare sampler has no anisotropy and one mip; a depth mip averages depth, not coverage);
- global wider fixed PCF boxes (`Shadow filtering 3-5` made close shadows too blurry and was
  still beaten by grazing footprints) and the old adaptive square tap loops (max-12 killed the
  frame rate);
- dither normalization (`mNoiseWidth`/`uf_remappedPS[19].x` was measured **0** on the console,
  trace `N` row, 2026-12-23, so the dither offsets are zero);
- temporal jitter/accumulation (ghosting, reprojection, 30/60 fps interaction);
- layout/crop-hold changes (different mechanism; already measured).

---

## 2. Pipeline facts a gradient blur has to fit into (verified from code/docs)

### 2.1 Mask shader and lookup

- The mask is the 960x540 `ShadowPrePass` pixel shader (2112 bytes; decompiled source
  `build/mask_gl/239a8daca05e5fd9_ps.glsl`, read-only reference). It gathers a 2x2 scene-depth
  quad, rebuilds the receiver position and normal, offsets along the normal by
  `20 * (1 - |N.L|)^9` world units, selects the cascade layer from the three split thresholds
  (`uf_remappedPS[1..3].x`; layer = count of crossed thresholds, 0 near / 1 middle / 2 far),
  and computes the base shadow UV in `R127i.z/w` and receiver view depth `-R2i.z`.
- The game's lookup is two dithered hardware compares weighted 0.8/0.2. With `mNoiseWidth = 0`
  the dither offsets are zero and the two compares sample the **same** UV (verified on the
  console 2026-12-23; the shader still issues both calls).
- `runtime/src/gfx/area_sample.h` (`rewrite_shadow_area`, applied by
  `runtime/src/gfx/deko/shaders_dk.cpp` for `Fix::GatherRays && size == 2112`) replaces both
  `texture(textureUnitPS1, ...)` calls with `wwhdShadowWide` / `wwhdShadowWideD`. The generated
  helpers are:
  - `wwhdShadowKernel` dispatches on `p.z` (layer): `p.z <= 0.5` is the near kernel
    (`wwhdShadowKernelNear`, no coarse box), `p.z > 0.5` is the coarse kernel
    (`wwhdShadowKernelCoarse`, with the optional 3x3 box);
  - `wwhdShadowLayerUv` scales UV for the coarse layers when middle/far render into a sub-rect
    of a larger allocation (the static near-only 2x path);
  - each kernel computes `dx = dFdx(baseUv) * texels`, `dy = dFdy(baseUv) * texels` (host
    texels per mask pixel, derivatives of the **undithered** base UV), clamps each derivative
    column to `taps + 1` host texels, then takes the 2x2 SVD-like Jacobian (`smax`, `smin`,
    major eigenvector `axis` in shadow-UV space);
  - **near layer**: `smax <= 2` returns the game's single `texture(t, p)` (one hardware 2x2
    bilinear compare per dithered compare); `smax > 2` returns the overlapping-tap footprint
    kernel with `W1 = 2 + strength * (smax - 2)`, fixed `taps` centres spaced
    `d1 = clamp((W1 - 2)/(taps - 1), 0, 1)` along `axis`, plus `minorTaps` perpendicular rows
    when `smin > 2`;
  - **coarse layers**: when **Shadow stability improvements** is on, `smax <= boxLimit - 0.5`
    (`boxLimit = 2 + 1/strength`) returns a 3x3-host-texel box built from four bilinear compares
    at ±0.5 texel; between `boxLimit - 0.5` and `+0.5` it smoothstep-blends the box into the
    footprint kernel.
- Configuration: `shadow_filter_config(map_pixels)` is `{8 taps, 2 minor rows, 1.00x}` for
  `<= 1024` and `{12, 2, 1.25x}` for `>= 2048`. In the static near-only 2x working tree,
  Original (player 1x) gives near 2048 -> near kernel 12x2/1.25, middle/far 1024 -> coarse
  kernel 8x2/1.00; High (player 2x) is 2048 for all three.
- Crossfade (**Consistent shadow detail**, default on): around the first split
  `min(uf[1..3].x) ± 10%`, `rewrite_shadow_area` projects both near and middle unconditionally,
  computes both derivative pairs unconditionally, samples the alternate cascade
  (`wwhdShadowWideD`) with the same dither offsets, range-guards the alternate UV/depth, and
  writes the mixed result to both `R3i.x` and `R0i.x` so the game's `0.8/0.2 + farFade` tail
  stays intact. This paragraph describes the original near/middle band; the middle/far band
  (`kShadowFarCrossfadeBand = 0.25f`, layers 1/2) was added later, see
  `docs/shadow-middle-far-handoff.md`.
- **Mask chain** (guest code, not a port rewrite beyond console-grid taps): the mask G channel
  is Gaussian-blurred in place (3 taps at 0, ±1.36 mask texels), then copied/shrunk to 240x135,
  blurred and enlarged to 480x270; lit materials sample that level. It is a uniform,
  depth-unaware screen-space blur of the whole mask. The Vulkan-only `render::shadow_edges` /
  `shadow_rims` depth-aware twin blur is not a deko/Switch path.

### 2.2 Per-layer resolution state already in the working tree (static near-only 2x)

Verified from the uncommitted diff (`surfaces.cpp`, `renderer.{h,cpp}`, `draw.cpp`,
`shaders_dk.cpp`, `interp_fx.cpp`, `shadow_trace.cpp`, `area_sample.h`):

- `renderer.cpp` holds three atomics: `shadow_map_pixels()` (allocation width),
  `shadow_base_map_pixels()` (middle/far effective width), `shadow_near_map_pixels()` (near
  effective width); `shadow_layer_scale(layer)` returns near width/1024 for slice 0 and base
  width/1024 for slices 1/2.
- `surfaces.cpp::wanted_scale_uncached` for a shadow map computes
  `base = min(g_shadowFrame, 2)`, `nearScale = min(2, base * 2)`,
  `alloc = max(base, nearScale)`. At Original: alloc 2048, near 2048, base 1024 (image 2048
  square x3 D16 = 24 MiB, +18 MiB over Default). At High: all 2048. At Fast: alloc 1024, near
  1024, base 512. It calls `invalidate_shader_variants()` when any of the three widths changes
  and logs `[shadow-map] shadow maps: near N, middle/far M, image A (player P)`. The array is
  still allocated at maximum size; the mask variant key in `shaders_dk.cpp::keyFor` includes
  all three widths.
- `draw.cpp` uses `g_drawScale = render::shadow_layer_scale(depthSlice)` for shadow-target
  draws, so slice 0 renders its full 1024-guest viewport at near scale and slices 1/2 render
  at base scale into the lower-left sub-rect of the allocation. `hook_027C8270` uses
  `basePixels` for the mode-2 host crop-origin snap and `nearPixels` for the mode-1 near
  translation snap; `update_shadow_bias_scales` computes the middle bias scale using
  `nearPixels` and `basePixels`; `shadow_trace` `B` rows log `mapPx`, `nearPx`, `basePx`.
- `area_sample.h::wwhdShadowLayerUv` currently scales only coarse-layer UV
  (`p.xy *= wwhdCoarseUvRatio`, ratio `basePixels/allocPixels`); the near layer is assumed to
  fill the allocation and keeps full UV. Coarse derivatives use `coarsePixels = texels * ratio`
  and the box/host texel `ts = 1/allocPixels` is still correct in the scaled UV space.
- `clear_depth_stencil` still clears the **whole** allocated image with `bind_whole(pw, ph)` on
  each cleared slice; at Original, when the clear covers all three slices, this clears
  3 x 2048x2048 every frame while middle/far only use a 1024 quadrant. This is a cost to
  measure (and a candidate to fix) before drawing conclusions about near-only 2x being cheaper
  than High.

### 2.3 What is available per pixel in the mask shader right now

| Quantity | Where | Cost to obtain | Notes |
|---|---|---|---|
| Receiver view depth `d` | `-intBitsToFloat(R2i.z)` | already live | Also used for splits and far fade; positive view distance |
| Layer `p.z` | `wwhdShadowKernel` parameter | already live | 0 near, 1 middle, 2 far (alternate layers pass their own layer) |
| Undithered base UV | `R127i.z/w` | already live | Derivatives are already taken for the footprint filter |
| Footprint Jacobian `J`, `smax`, `smin`, `axis` | computed inside both `wwhdShadowKernelNear/Coarse` | already computed | In **host shadow texels per mask pixel**, using the layer's effective map width |
| Normal softness `(1-|N.L|)^exp` | `R2i.w`, written to B as `uf[5].y * R2i.w` | already live | Incidence/grazing indicator, not camera angle |
| Dither amplitude | `uf_remappedPS[19].x` | already read | Measured 0 on the console in this build |
| Camera pose/height/pitch | not in the mask uniforms | CPU-side read, not available in mask unless passed | See sections 4 and 7 |

---

## 3. What "gradient blur on the near shadow" can mean in this pipeline

### 3.1 Option A — per-pixel PCF support in the mask shader (recommended shape)

Increase the near-layer lookup support progressively with a per-pixel weight `w` computed
inside the mask (primarily from the already-computed magnification), keeping the game's
compare/dither/weight tail and the existing `smax > 2` footprint kernel. Concretely, for
layer 0 when the map is magnified (`smax <= 2`), instead of returning the single 2x2 compare,
return a **bounded fixed-tap blur** whose support width grows from the game's 2 host texels
to `W = 2 + k * w` host texels (or blend `mix(center, blur, w)` where `blur` has a fixed small
kernel), with `w = 0` collapsing exactly to the game compare.

- This is the only place in the pipeline that can see the receiver's own shadow-map
  magnification and blend the extra samples with the game's shadow result before the mask
  chain. It respects object depth because each receiver looks up its own UV. It can be
  continuous in both space and time: `w` varies smoothly per pixel, `W -> 2` collapses every
  tap onto the centre, so there is no on/off pop at the region edge.
- It only affects the **near layer** (`p.z <= 0.5`) — the layer confirmed as the close-ground
  culprit — leaving middle/far and the 3x3 coarse box untouched.
- It has a real texture-compare cost on near pixels (`N` taps per compare, twice for the game's
  two compares), which must be bounded and measured (section 5.5).

### 3.2 Option B — mask-chain post-blur gradient (not preferred)

The mask chain already blurs the whole 960x540 G channel uniformly (3-tap in-place Gaussian,
then quarter-size blur/enlarge). Making that blur stronger near the camera would need either:

- changing the guest `mBlurWidth`/`mBlurType` (global, not gradient, and guest-tuned), or
- rewriting the chain's blur/copy shaders (PS `44B3AB00` / `44B39A00` / `44B43800`) to weight
  taps by a per-pixel near weight. The mask's output channels are already used (G shadow,
  B normal softness, R/A used by the chain/key), so carrying a weight would need a spare
  channel or a new target, plus a pass that computes the weight; the deko path has no shadow
  twin/depth-key infrastructure (`render::shadow_edges` is Vulkan-only).

It is also less selective: a uniform screen-space blur cannot tell a magnified ground shadow
from a sharp object shadow in front of it, bleeds shadow across depth discontinuities (the
reason Vulkan added depth-key twins), and would blur near and far together unless carefully
gated. Its only advantage is cheap high-radius blur, which is exactly what would make near
shadows mushy and lose contact detail. **Keep as fallback only if mask-shader tap cost proves
unaffordable on Switch; do not start here.**

### 3.3 Option C — combine with near-only resolution and a camera trigger

Resolution raises detail in the near map when the camera is low; blur hides the residual
staircasing where a texel still covers several screen pixels. They are complementary, not
alternatives:

- resolution reduces the texel block size (the only way to recover real detail);
- blur trades resolution/sharpness for a smoother gradient over the remaining blocks;
- dynamic resolution needs a CPU camera trigger (height/angle) plus hysteresis/dwell, while
  the blur weight can be per-pixel magnification and can therefore be smooth and pop-free;
- the two can interact at the resolution switch (section 6).

---

## 4. Which trigger is available and best?

### 4.1 Candidate triggers compared

| Trigger | Where available | What it actually measures | Verdict |
|---|---|---|---|
| Camera height above ground | CPU: camera eye at `last_camera()+0xDC` / shadow camera `scam+0x258`, target/center at `+0xE8`/`+0x264`, shadow camera height fields `+0x280` (`mHeight`) and `+0x7CC` (`mHeightOffset`); Link pos `play+GI(0x5B34)` -> `+0x314`. Ground height under the camera is **not** stored directly | Global camera clearance; needs a ground proxy (Link height or scene query); shadow camera height field semantics still need trace confirmation (4a.4) | Good for a global **resolution** gate; too coarse alone for blur |
| Camera pitch / angle | CPU: `eye` -> `center` vector (`+0xDC`/`+0xE8`, also `hd_eye`/`hd_target` at `+0x258`/`+0x264`); pitch `atan2(center.y - eye.y, horizontal)` | Viewing attitude only: a high camera can look down steeply and a low camera can look nearly level; does not know where the measured receiver is | Useful as a secondary gate / combined with height; not sufficient alone (matches player's suspicion that it correlates, but it is a proxy) |
| Receiver screen/view depth `-R2i.z` | Already in mask shader | Distance from camera to each receiver; naturally falls off with distance | Good fade/limit term, but a near-camera wall when the camera is high would still be "near"; needs camera/magnification gate |
| Shadow-map magnification (`smax`/`smin` from `dFdx/dFdy` of base UV) | Already computed in the mask helper | **Host shadow texels per mask pixel**, i.e. exactly how many screen/mask pixels one shadow texel covers (`1/smin` is the worst-axis px/texel) | **Best primary trigger for blur**: per-pixel, continuous, zero extra CPU/uniforms, naturally falls off with distance/grazing/incidence, independent of camera height convention |
| A CPU estimate of near magnification from the cascade projection | CPU: `hook_027C8270` / `update_shadow_bias_scales` already read each `ShadowContext`'s `mCroppedProjection` (`cp[0]`, `cp[5]`, `cp[10]`) and know `nearPixels`/`basePixels` | Near world texel size; combined with a camera/ground-distance proxy gives a global "is the near ground magnified" score | Reasonable **CPU trigger for dynamic near resolution**; cannot vary per pixel |

### 4.2 Why magnification / per-pixel weight beats a global camera-height switch

**Verified/model from the numbers already in
[shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) 2.2:**

At the low-camera Outset case (`h=60`, near texel ~0.91 x 0.45 world units at 1024):

| Ground distance `d` | footprint (world/mask px) | near texels/px (X/Y) = `smin`/`smax` at 1x | screen px per near texel (worst/best axis) |
|---:|---:|---:|---:|
| 30 | 0.16 | 0.18 / 0.36 | 5.6 / 2.8 |
| 50 | 0.22 | 0.24 / 0.48 | 4.2 / 2.1 |
| 75 | 0.33 | 0.36 / 0.73 | 2.8 / 1.4 |
| 100 | 0.48 | 0.53 / 1.07 | 1.9 / 0.93 |
| 150 | 0.93 | 1.02 / 2.06 | ~1 / 0.49 |
| 300 | 3.34 | 3.66 / 7.39 | 0.27 / 0.14 |

At static near-only 2x (2048) every near texels/px value doubles (the texel world size halves),
so the screen px-per-texel column halves.

Consequences:

1. **The blockiness is already a per-pixel gradient**, not a binary camera state: at the
   failure view it fades from ~3-6 px/texel at `d=30-50` to ~1 px/texel around `d=100-150`,
   and then crosses into the existing minification kernel (`smax > 2`) around `d~150`. A
   global camera-height switch would blur the whole near cascade uniformly, including ground
   already at 1:1 or minified, and would pop when the threshold is crossed.
2. **A weight from `smin` (worst-axis magnification) naturally reproduces the "gradient"
   the player wants**: `w = 1 - smoothstep(0.40, 1.00, smin)` (simple formula; exact
   edges **speculative**) is ~1 where a texel covers >=2.5 mask px, falls to 0 at 1 texel/px,
   and is already 0 where the existing `smax > 2` footprint kernel takes over (for the near
   ground anisotropy ratio ~2, `smin=1` corresponds to `smax~2`; another surface's ratio may
   leave a small `smax > 2 && smin < 1` corner — see 5.4). It also needs **no new CPU state,
   no uniform, no hysteresis**, and cannot pop because it is continuous per pixel. Resolution
   is handled automatically too: `texels` in the helper is the layer's effective map width, so
   switching near 1x -> 2x doubles `smin` and weakens the blur where the map is finer.
3. **Why not `smax` alone?** For magnification `smin < smax < 2`; `smin` is the axis where a
   texel covers the most pixels (the staircase step length), so `smin` is the better
   magnification indicator. Using `smax` would end the blur earlier on anisotropic ground
   (e.g. at `d=100`, `smax = 1.07` but `smin = 0.53` is still visibly magnified along the other
   axis). Using `smin` also hands off to the existing `smax > 2` kernel near `d~150` in the
   measured table.
4. **Camera height/angle still has a role** for the player's explicit "camera high -> no blur,
   no 2x" rule:
   - it is the only practical trigger for the **near-resolution switch** (CPU/renderer
     decision; the mask cannot decide texture resolution);
   - it can multiply `w` as a cheap gate (`w *= w_cam`) so a high camera guarantees no blur even
     in the corner where `smin` is still <1, and to save mask texture cost;
   - it must be **ramped/hysteretic**, not a hard boolean, or the gate itself pops.

### 4.3 What the CPU camera trigger can read now (verified from `shadow_trace.cpp`)

`shadow_trace.cpp::format_camera` already reads both cameras:

- `interp::last_camera()` (declared in `runtime/src/interp.h`): View near/far/fovy/aspect at
  `+0xCC..+0xD8`, `eye` at `+0xDC`, `center` at `+0xE8`, `up` at `+0xF4`, `bank` at `+0x100`.
  Pitch = `atan2(center.y - eye.y, hypot(center.x-eye.x, center.z-eye.z))`; camera height above
  the look target = `eye.y - center.y`.
- The shadow layer's own camera `scam = ld32(play + GI(0x5AF8))`: same View fields plus
  `hd_eye` `+0x258`, `hd_target` `+0x264`, `hd_height` `+0x280`, `hd_eyeoff` `+0x7B4`,
  `hd_targetoff` `+0x7C0`, `hd_heightoff` `+0x7CC`, `hd_mode` `+0x384`.
- `calculateShadowRanges` uses `height = mHeight + mHeightOffset - 70` and
  `middle = clamp(2.5*|eye-target| - 4*clamp(-2*height,-100,900), 300, 1000)`, so `hd_height`
  is camera-height-related, but its sign/offset behaviour at the failure view is still an open
  trace question (4a.4). **Do not guess**: capture the trace `V` row at the low failure view
  and at a high camera and compare `hd_height`, `eye.y - center.y`, `eye.y - Link.pos.y`,
  `|eye-target|`, pitch and `middle`.
- Ground height is not a runtime field. A usable proxy is Link's `current.pos.y`
  (`play + GI(0x5B34) -> +0x314`) when the camera is near Link over ground, or
  `center.y` (the look target); neither is ground under the camera on a cliff/ledge. Note the
  limitation rather than adding a scene raycast.

For the **resolution** trigger, a reasonable CPU score (speculative thresholds, to calibrate
from traces) is: near 2x when `eye.y - center.y` (or `eye.y - link.y`) is below an enter
threshold **and/or** pitch is below a configured downward pitch, with an exit threshold
higher by a gap and a minimum dwell of e.g. 30 logic steps (1 s), latched once per logic step
(`interp::logic_steps()`, 30 Hz) so the 60 fps passes cannot flip the map inside a step.

---

## 5. Making the blur gradual without popping or heavy GPU cost

### 5.1 Kernel shape: do not reuse the footprint line for a magnified blur

This is the main technical trap. The existing `wwhdShadowKernelNear` kernel is built for
**minification** (`smax > 2`): a line of taps along the major eigenvector `axis` of the
footprint ellipse, i.e. the shadow-UV direction in which one screen pixel moves the most
texels. That is correct when the footprint is long: it integrates along the direction the map
is undersampled.

At **magnification** (`smax <= 2`) the same eigenvector is the **wrong** direction for hiding
staircasing: `smin` is the smaller singular value, so `1/smin` (the largest screen pixels per
shadow texel) is along the **minor** eigenvector, perpendicular to `axis`. A line kernel along
`axis` would blur the axis where blocks are already smaller and leave the worst staircase
untouched. In addition, when `smax ≈ smin` (near-isotropic magnification) the eigenvector is
ill-conditioned and arbitrary.

So the blur for magnified near pixels should be a **small 2D kernel** in shadow-UV space
(symmetric or isotropic in texels), independent of the line kernel's orientation. Options
with overlapping bilinear-PCF taps (triangle radius 1 host texel; spacing <= 1 texel avoids
gaps/partition-of-unity breaks as established in `shadow-sampling-breakdown.md` 5 B0/8.4):

| Kernel | Taps per compare | Max support (host texels) | Notes |
|---|---:|---:|---|
| game compare (`texture(t, p)`) | 1 | 2 (bilinear 2x2) | baseline; the "blur" already spans 2 texels |
| 2x2 grid at ±`s`/2, `s in [0,1]` | 4 | 3 | cheapest gradient; enough to double the ramp width over baseline |
| 3x3 grid at `{-1,0,1}*s`, `s in [0,1]` | 9 | 4 | round/square blur up to 2x the baseline support; recommended first prototype |
| 4x4 grid at spacing `s in [0,1]` | 16 | 5 | only if 4 texels is visibly insufficient; 32 calls for two compares |

Spacing grows continuously with the weight: `s = clamp((W(w) - 2) / (n - 1), 0, 1)` with
`W(w) = 2 + k * w` per axis (for a 2x2 grid, `n` per axis is 2 so max W = 3; for 3x3, max
W = 4). At `w = 0`, `s = 0`: all taps collapse onto the same bilinear compare, mathematically
identical to the game's single compare (no discontinuity; the shader can still branch
`if (w > 0)` to skip the loops for cost). Weights are equal over the grid (for a 2x2/3x3 grid
with spacing <= 1 each bilinear tap already has unit total weight, so the average keeps
constant coverage). For a given `W`, the on-screen blur width is `W / smin` mask pixels
(because `smin` is host texels per mask pixel): at `smin = 0.18` (1x, `d=30`), `W=4` is
~22 mask px; at `smin = 0.5`, `W=4` is ~8 mask px; at 2x (`smin` doubled) the same `W` is half
the screen blur. That matches "the blur becomes weaker as resolution rises", but the exact
`k`/strength is a look choice the player must judge (section 8).

Cost guard: `W` should be capped (e.g. W <= 3 for 2x2, <= 4 for 3x3); do not add unbounded
tap loops or sparse taps. Support beyond what the compact grid offers is not needed for
magnification (the block size is large only when `smin` is small, where a few texels already
span many screen pixels); very large screen-space blur is not desirable for near contact
shadows anyway.

### 5.2 Anisotropy and the `smax > 2` boundary

- Choose the blur axis/shape from `smin`/`smax` ratio only if measurements show anisotropic
  near blocks need it; a square kernel is simpler and avoids the eigenvector instability at
  `smax ≈ smin`. If anisotropic blur is wanted, orient a short ellipse/line along the
  **minor** eigenvector (`(-axis.y, axis.x)`), not `axis`, and cap the ratio to avoid
  smearing.
- **Should blur also apply when `smax > 2`?** The existing near footprint kernel already
  widens support when `smax > 2` (`W1 = 2 + strength*(smax-2)`, continuous at `smax = 2`
  because at `smax = 2`, `W1 = 2` and all taps collapse). The gradient blur's job is the
  magnified regime `smax <= 2`; duplicating it inside `smax > 2` would double-blur the
  minified/grazing regime and cost more. Keep the gradient branch inside the
  `smax <= 2` near-layer branch. The one corner that falls between the two is
  `smax > 2 && smin < 1` (strongly anisotropic footprint: minified along one axis, still
  magnified along the other). At the measured near-ground table this does not occur (the ratio
  is ~2 so `smax` crosses 2 where `smin` crosses 1), but rocks/walls or a steeper camera could
  hit it. First verify with a trace/probe; if it is visible, the clean extension is a minor-axis
  floor on the existing kernel (or blending the 2D blur with the line result), not returning to
  global wider boxes.
- **Layer scope:** only layer 0 (`p.z <= 0.5`). The middle/far layers already have the 3x3
  coarse box when magnified (stability option on) and a different bias/detail; blurring them
  further would increase the near/middle mismatch at the crossfade seam. In the crossfade band
  the near layer's kernel runs for the alternate near sample too (`wwhdShadowWideD` with
  `wwhdAltLayer = 0`), so near look stays consistent across the blend; the middle side stays
  as it is.

### 5.3 Falloff and avoiding double blur / seam issues

- **Distance falloff is automatic via `smin`**: as the receiver moves farther, the footprint
  per mask pixel grows, `smin` rises, and `w` falls to 0 before the minification kernel starts.
  An explicit view-depth fade (e.g. multiply `w` by a smoothstep on `-R2i.z` near the shadow
  range) is available cheaply if a corner case needs it, but start with magnification only.
- **Crossfade seam:** near/middle crossfade uses near and middle lookups over ±10% of the
  first split. Because the blur weight goes to zero by `smin ~ 1` (and the near/middle seam
  footprint in the low-camera layout is already at much larger world footprint than near
  ground), the seam does not get a near-blurred vs middle-sharp jump. If a global camera-gated
  blur were used instead, this seam is the main place it would create a visible sharpness
  mismatch; this is another reason to keep the blur weight per-pixel magnification.
- **Existing `mNoiseWidth = 0`:** the two compares are at the same UV, so applying the same
  kernel to each gives `2x` the texture calls for the same result. Do not add a new optimization
  inside this change (it would alter the mask source shape and tail); just account for the
  factor of two in the cost model, and note a future safe cost reduction could detect the
  zero-noise case if needed.
- **Near sharpness tradeoff:** Link's contact shadow, small props and grass near the camera
  are exactly where magnification is largest, so gradient blur will soften them toward the
  player's requested "blurrier near-camera shadow". Keep the ramp indexed to visible
  magnification (`smin <= ~1`, full strength only below ~0.4-0.5) rather than camera distance,
  expose a Dev/debug strength so the player can choose the minimum that hides the staircase,
  and do not blur where `smin >= 1` (where blocks are already <= 1-2 mask px).

### 5.4 Why not the mask-chain chain's own blur / dither / mip tricks

Already covered in section 3.2 and section 1; summarised: the chain blur is uniform and
depth-unaware, the dither is measured zero, mips/aniso do not apply at magnification, and the
global boxes/adaptive loops/temporal jitter are already rejected.

---

## 6. Interaction with dynamic near-only 2x resolution and hysteresis

### 6.1 Resolution switch mechanics (working-tree baseline + what dynamic adds)

- Static near-only 2x uses `nearScale = min(2, base * 2)` always. Dynamic changes it to
  `nearScale = nearActive ? min(2, base * 2) : base` (policy from 4a.4; High stays 2x always,
  Fast gives 0.5x/1x, Original gives 1x/2x). The allocation stays at the maximum
  (`alloc = max(base, min(2, base*2))`), so switching changes per-slice effective scale, not
  memory allocation.
- Currently the mask assumes the near layer fills the allocation (`wwhdShadowLayerUv` only
  scales `p.z > 0.5`). For dynamic near 1x inside a 2x allocation, extend it to per-layer UV
  ratios: near `ratio = nearPixels / allocPixels` (1.0 at 2x, 0.5 at 1x), coarse
  `ratio = basePixels / allocPixels`; derivative footprint uses the layer's effective pixels;
  filter config per layer is selected from that layer's effective width (so 1x near gets the
  8-tap/1.0 config and 2x near the 12-tap/1.25 config, or bake one config and accept a slight
  look change — see 6.3).
- `update_shadow_bias_scales` now compensates the near slice for its effective map width
  (slice 0 slope scale `nearPixels / 1024`) and scales the middle slice to match that near
  world bias using the 1024 reference side ratio and `basePixels / 1024`. This keeps the
  game's 1024-map world-space slope bias at Original, High and Fast; the first near-only 2x
  build lacked the compensation and halved middle slope bias at Original (middle self-shadow
  acne on lit surfaces with **Consistent shadow detail** on), now fixed. Dynamic near
  1x<->2x resolution changes still need bias calibration/testing across the switch (with the
  compensation, world bias stays constant across the switch).
- Clear cost: `clear_depth_stencil` clears the entire allocated image, so the 2048 array pays
  a 4x clear every frame even when middle/far only render 1024. Either clear only the active
  sub-rect per slice (viewport/scissor or per-slice clear rect) or use a separate near target
  (4a.3) before measuring the true cost of near-only 2x.

### 6.2 Blur weight across the resolution switch

- If `w` is computed from host `smin` (using `nearPixels`), switching near 1x -> 2x doubles
  `smin` -> `w` drops (because the staircase is smaller), and the compact kernel's screen
  blur `W/smin` also drops. That is physically sensible but adds a second simultaneous change
  (sharper detail and less blur) at the same frame as the resolution switch, making the switch
  more noticeable.
- Alternative: compute the weight from a **resolution-independent** reference footprint
  (`smin_ref = smin_host * 1024 / nearPixels`), and target a screen-space blur radius
  `R_px(w)` converted to host texels `W = R_px * smin_host`. Then the blur amount in screen
  pixels is continuous across the resolution switch; only the underlying shadow detail/bias
  changes. A further option is to low-pass the blur factor for a few logic steps around a
  resolution switch (e.g. 6-10 steps) so it eases rather than snaps; whether this hides or
  draws attention to the switch is **speculative** and needs the player's eye.
- Can blur make the resolution switch less noticeable? Partly: on the 1x side, blur hides
  the blockiness, so the 1x/2x difference is "soft vs sharp" rather than "blocky vs sharp";
  if the thresholds are chosen where 1x is already acceptable, the switch becomes a modest
  sharpness/detail change. It cannot hide the bias/slope change or the first-switch shader
  variant compile; those need separate handling (bias compensation, variant pre-warm or
  uniform padding, and a place where the player is unlikely to be looking at a crisp edge at
  the exact transition).
- Blur also can be used to **lower the resolution threshold** or reduce dwell pressure: if
  1x + gradient blur looks acceptable, the 2x trigger can wait for a lower camera, saving
  near fill. Start the other way (2x when low) and measure both.

### 6.3 Shader variant key and uniform padding

- `shaders_dk.cpp::keyFor` currently keys the mask on `allocPixels`, `basePixels`,
  `nearPixels`, `shadow_uniform()` and `shadow_stability()`; `kTransVersion` is 28 (the
  near-only 2x per-layer width/UV ratio change). Any change to the generated mask source (new
  blur helper/branch) requires bumping `kTransVersion` (to 29 for the next change) so cached
  translation records cannot answer for old source (the offline DKSH cache will also miss once
  and compile on the console).
- Two ways to handle the strength/weight tunables:
  1. **Bake them into the generated source** (constants in `rewrite_shadow_area`), and add
     them to the variant key if they are runtime-changeable; toggling a Dev option then
     re-translates/recompiles (a hitch unless pre-warmed). Simple, matches how crossfade and
     coarse box are gated today.
  2. **Pass runtime values in the already-declared unused padding uniform**
     `uf_fragCoordScaleCompatPadding` (Vulkan branch, 16 bytes, immediately before
     `uf_tex0Scale`; `area_sample::rims_offset` already locates it at
     `offset_texScale[0] - 16`). The decompiler only emits this padding because the mask does
     not read `uf_fragCoordScale`; deko's `offset_fragCoordScale` is `-1`, so deko currently
     leaves it zero and does not write it (verified in `shaders_dk.cpp::pack_uniforms` and
     the decompiler emit header). Writing x = blur strength / camera gate (and y = near UV
     ratio if dynamic) in deko's uniform pack, tracking it in the incremental memo
     (`looseSame` / dirty granules), would let one compiled mask variant serve all values
     with no variant churn. This mechanism is used by Vulkan for `shadow_rims`; **not yet
     implemented in deko** and needs a host-side/uniform-cache test before relying on it.
  For a first experiment, baking is less risky; for per-frame camera-gated sliders/uniforms,
  the padding path is the right long-term form.

### 6.4 Trigger thresholds, hysteresis and dwell (CPU)

Recommended concrete shape (thresholds **speculative** until the Outset trace is read):

- Compute a per-logic-step camera state once (in `hook_02736C10` or a small per-step helper):
  `cameraHeight = eye.y - center.y` (and/or `eye.y - link.y`), `pitch = atan2(center.y-eye.y,
  hypot(center.x-eye.x, center.z-eye.z))`; read `hd_height`/`hd_heightoff` only as trace
  candidates until their correlation with the failure view is confirmed.
- Near-resolution state per context/global: enter 2x when the low-camera score is below an
  enter threshold; exit only above an exit threshold separated by a gap (hysteresis, e.g.
  20-40 world units or a few degrees of pitch) and after a minimum dwell of e.g. 30 logic
  steps; latch the decision once per logic step; log every transition with step, height,
  pitch, `middle` and both thresholds so the console log can be checked numerically.
- Apply the decision on the render thread via the same atomics as
  `set_shadow_layer_pixels`; keep the allocation constant at 2048. Avoid calling
  `invalidate_shader_variants()` on every toggle (it drops draw memos/translation records);
  ideally both near-scale mask variants are already compiled/kept, or use the padding uniform
  path.
- Gate the blur's `w` with a **smooth** camera factor if the player still sees unwanted blur
  with a high camera (e.g. `w_cam = 1 - smoothstep(exitHeight, exitHeight+band, cameraHeight)`),
  but keep the resolution hysteresis separate; do not hard-cut blur inside a frame.

---

## 7. Concrete implementation sketch

### 7.1 Files and functions (static near-only 2x already touches several; blur adds to the mask path)

| File / function | Role in gradient blur | Notes |
|---|---|---|
| `runtime/src/gfx/area_sample.h` — `rewrite_shadow_area`, generated `wwhdShadowKernelNear` | Add near-layer magnified blur: inside the `p.z <= 0.5` kernel branch, compute `w` from `smin` (and optional camera gate/strength) and, when `smax <= 2 && w > 0`, return a compact 2D blur (`wwhdShadowNearBlur`, 2x2 or 3x3 fixed taps, spacing from `W = 2 + k*w`) mixed/collapsed continuously to the game compare; keep `smax > 2` footprint kernel unchanged and coarse layers untouched. Update `shadow_footprint_plan`/comments/tests if the plan mirrors the new branch. | Purely generated GLSL; bump `kTransVersion`. Keep all constants bounded; no dynamic loops. |
| `runtime/src/gfx/deko/shaders_dk.cpp` — `translate`, `keyFor` | Emit/bake new config and log it in `[shadow-filter]` (e.g. `near gradient: smin ramp 1.00..0.40, Wmax 4, taps 9, strength ...`). If runtime-tunable, add the tunables to the mask variant key (or write padding via uniform pack, 6.3). | Variant key already includes three pixel widths; `kTransVersion` 27 -> 28. |
| `runtime/src/gfx/deko/shaders_dk.cpp` — `pack_uniforms` / `pack_uniforms_cached` | Optional: write `uf_fragCoordScaleCompatPadding.x` (and `.y` if needed) for the mask from a runtime value, mirroring Vulkan's `rims_offset` handling, and include it in the incremental input tracking. | Needed only for a live camera gate/Dev slider without variant churn; not required for baked prototype. |
| `runtime/src/gfx/renderer.{h,cpp}` | Add blur enable/strength (or read baked constants), optional camera-gate state; near-resolution state and accessors for dynamic 2x. | Atomics handoff between game/logic thread and render thread; `shadow_layer_scale`/pixel getters already exist. |
| `runtime/src/interp_fx.cpp` — `hook_02736C10`, `update_shadow_bias_scales`, `hook_027C8270` | CPU camera trigger for dynamic near resolution (`last_camera()`/shadow camera fields/`logic_steps()`), hysteresis/dwell latch, transition log; optional slice-0 bias-slope compensation; keep near/base pixel widths and snap widths consistent. | Hook already runs every shadow pass; `update_shadow_bias_scales` already reads near/base pixels. |
| `runtime/src/gfx/deko/surfaces.cpp` — `wanted_scale_uncached`, `clear_depth_stencil` | Dynamic `nearScale` from the trigger while keeping allocation at max; extend `wwhdShadowLayerUv` ratios for near < alloc; consider active-region clearing to avoid 4x clear. | Near-scale changes must update renderer atomics and variant key; avoid per-toggle `invalidate_shader_variants()` if possible. |
| `runtime/src/gfx/deko/draw.cpp` | Already selects `shadow_layer_scale(depthSlice)` and bias scale; verify near 1x-in-2x-alloc viewport/scissor matches the lower-left sub-rect the mask samples. | No new work if UV ratio matches. |
| `runtime/src/shadow_trace.{h,cpp}`, debug server / Dev tab | Record near-scale transitions and camera fields; optional A/B debug command / env var for blur on/off and strength; no picture change when off. | Follow existing `shadowscale`/`shadowstability`/`shadowtrace` pattern; default off for test options (dev options hidden unless enabled). |
| `runtime/tools/area_sample_test.cpp` | Tests for generated source shape, `w=0` equals single compare, continuity at `smin` edges, tap-count/cost config, coarse/box unaffected, and fallback fail-closed. | Host check: pinned zig C++20 as in `shadow-system.md` 4. |

### 7.2 Per-pixel weight sketch (shader-side, all ALU already available)

```
// inside wwhdShadowKernelNear, after smax/smin are computed (host texels per mask pixel)
float wMag = 1.0 - smoothstep(0.40, 1.00, smin);   // 1 at <=0.4 (>=2.5 px/texel), 0 at >=1
float w = wMag * wwhdNearGradient;                  // baked/enable or padding uniform (0..1)
if (!(smax > 2.0)) {
    vec4 c = texture(t, p);
    if (w <= 0.0) return c;                         // unchanged game path
    // 3x3 grid, support W = 2 + k*w host texels (e.g. k=2 -> W<=4)
    float W = 2.0 + 2.0 * w;
    float s = clamp((W - 2.0) / 2.0, 0.0, 1.0);     // spacing between neighbours, <=1 texel
    float sum = 0.0;
    for (int j = -1; j <= 1; ++j)
      for (int i = -1; i <= 1; ++i) {
        vec2 q = p.xy + vec2(float(i), float(j)) * s * ts;
        sum += texture(t, vec4(q, p.zw));
      }
    return sum / 9.0;                                // at s=0, 9 identical samples == c
}
// existing smax > 2 footprint kernel unchanged...
```

Notes on the sketch: `s` is applied per axis with `ts = 1/allocPixels` in the layer's scaled UV
space (same convention as the existing kernels; for the near layer `ts` is the near host texel
if near fills allocation, and with dynamic near sub-rect the per-layer ratio preserves it).
Using `W` directly (rather than a separate `mix(c, blur, w)`) keeps the kernel normalized and
continuous: at `s=0` all nine bilinear samples coincide with the game's single compare `c`.
If `smax`/`smin` cut off the blur before `w=0`, branch only on
`w > 0.0`; the boundary is exact because at `smin=1` the weight is already 0 and at `smin=0.4`
it reaches 1 smoothly. `ts`/`texels` for near must follow the layer's effective map width so
the footprint and blur spacing stay in the same host-texel units (static near-only 2x already
passes `nearPixels`; dynamic near needs the per-layer near ratio as in 6.1).

### 7.3 Expected cost and risks

| Item | Expected cost / risk | Confidence |
|---|---|---|
| Mask blur on near magnified pixels | 4 or 9 texture-compare calls per dithered compare instead of 1, times the game's two compares (same UV because `mNoiseWidth=0`): ~8 or 18 calls per blurred near pixel, only where `w>0` and near layer (`p.z<=0.5`); near ground can be a large share of the screen at the failure view | Cost is **verified** by tap count; GPU ms **not measured** — must run `perf_test.py` with stock clocks |
| Static near-only 2x baseline | Near shadow fill 4x during low/always (depending on static vs dynamic), array 24 MiB (+18 MiB), current whole-array clear ~4x clear fill, two mask variants on scale change; High's known cost is ~17-20% in busiest views | Shadow pass/clear were ~0.8-1.5 / 0.4-0.6 ms at Default; near-only should be below High but clear fix/measurement is required |
| Near sharpness | Softens Link/grass/contact shadows where `smin` is smallest; mitigable with ramp/strength/Dev A/B, but it is the intended trade | Visual, player confirmation required |
| Shader variant / compile | New mask source -> new `kTransVersion`/GLSL hash -> one console uam compile on first use (offline cache miss); dynamic near toggle can create a second variant unless padding uniform path is used | Mechanism verified; console hitch timing not measured |
| Bias side effect of near 2x | Compensated in the working tree: slice 0 slope scale is `nearPixels/1024` and middle matches the near 1024-reference world bias, so world bias does not change with resolution; the first uncompensated build halved middle slope bias and showed middle acne (fixed) | Source-verified and console-log checked; player visual check pending |
| Camera trigger | Extra CPU reads negligible; wrong field/threshold can flap or trigger at the wrong views; ground height proxy is approximate | Thresholds speculative until trace + player test |
| Seam / crossfade | Intended to be minimal with per-pixel magnification weight; camera-gated global blur could mismatch middle at the seam and needs falloff | Reasoned from geometry; verify numerically/visually |
| First-switch pop | Resolution 1x<->2x changes detail and near bias in one frame; blur amount can stay continuous or be eased; cannot hide bias/compile | Needs player test at the transition |

### 7.4 Review verdict and recommended experiment order

**Verdict.** A near-shadow gradient blur is feasible and low-risk as a generated mask-shader
change: use a **per-pixel magnification weight from the already-computed `smin`/`smax`** (not
a global camera-height switch) with a **bounded compact 2D kernel** (start 2x2/3x3, W <= 3-4
host texels) on **layer 0 only**, smoothly collapsed to the game's single compare at `w=0`,
leaving the existing `smax > 2` footprint kernel and the coarse-layer 3x3 box as they are. It
hides residual near-map magnification staircasing but does not recover detail; its main costs
are mask texture compares where blurred and reduced near sharpness, both measurable. Dynamic
near-only 2x needs a CPU camera (height/pitch) trigger with hysteresis/dwell; the blur weight
should stay per-pixel (or use a resolution-independent reference footprint) so the two
features do not fight at the resolution switch. Keep a smooth optional camera gate for the
player's "high camera -> neither blur nor 2x" rule, and do not use the rejected approaches
(mips/aniso, global wide PCF boxes, dither, temporal accumulation).

Recommended order:

1. **Finish and verify static near-only 2x** (already being implemented now): build, console
   deploy, check mask rewrite logs, measure near fill/clear and the near bias/slope side
   effect, ask the player whether near sharpness/shadow contact at low camera is acceptable.
   If static 2x alone removes the complaint, gradient blur can be a small optional polish or
   skipped.
2. **Add magnification-driven near gradient blur** as a mask-shader change with a Dev/debug
   A/B (off/default, strength/ramp tunable) and baked constants first; host test + NRO; A/B
   with the player at the Outset low-camera failure spot and high-camera control; run
   perf_test.py at stock clocks on Outset.
3. If the player wants a hard high-camera suppression, add a **smooth CPU camera gate** for
   blur (read camera fields, ramp, no hard boolean) and tune from the trace; only add the
   deko padding-uniform writer if per-frame runtime values are needed without variant churn.
4. Add **dynamic near 1x<->2x** with camera height/pitch trigger, hysteresis and dwell; extend
   mask UV ratios for near sub-rect/dynamic scale, handle the near filter config and variant
   warm-up/padding, compensate or calibrate near bias slope, and test the transition with the
   player. Consider active-region clear or a separate near target if clear cost is material.
5. Only if resolution + gradient blur is still insufficient: N2 rectangular mode-2 crop,
   N3 edge-fit sub-texel reconstruction, N4 screen-space contact shadows; not mip/aniso,
   global PCF boxes, dither normalization or temporal accumulation.

---

## 8. Measurement and validation plan on Outset

Agents must not take screenshots or run capture commands; every numeric check uses the log,
`shadowtrace` rows, counters/profiles, and host tests; the player confirms the visual result.

1. **Baseline static near-only 2x (being implemented now):**
   - Logs to expect: `[dk] shadow map ... 1.00 -> 2.00 (2048x2048 image)` or the new
     `[shadow-map] shadow maps: near 2048, middle/far 1024, image 2048 (player 1.00x)`,
     `[shadow-filter] sun mask ... near 2048 px (12 taps x 2 rows, 1.25x), middle/far 1024 px
     (8 taps x 2 rows, 1.00x), image 2048 ...`, and `[shadow-layer] shadow map clear: first N,
     3 slices`.
   - Compare at the Outset failure view against `shadowscale 1` baseline and `shadowscale 2`
     (High) for the player's visual confirmation; record whether the block period halves as
     predicted.
   - Measure stock-clock `perf_test.py` (check the `[dk] clocks` line: 1020 MHz CPU / 384 MHz
     GPU, sys-clk not overriding) for Default, static near-only 2x, and High; separately note
     clear cost (whole 2048 clear) so the near-only saving is real.
2. **Trace the failure view and camera controls:**
   - `raw shadowtrace on`, capture a short window at the low-camera failure spot and at a
     high/raised camera, with `raw shadowtrace mark` at each. Parse `V` rows for `hd_height`,
     `hd_heightoff`, `eye`, `center`, `hd_eye`, `hd_target`, link `pos`, `hd_mode`; compute
     pitch and `eye.y - center.y` / `eye.y - link.y`; `B` rows for `nearPx`/`basePx`, crop side,
     and the near projection `cp[0]/cp[5]`; `M` rows for the matrices.
   - Offline (as in `shadow-far-edge-waves.md` 3.3) compute the near-layer Jacobian `smax`/
     `smin` at ground points between camera and Link, confirming that the chosen `smin` ramp
     (e.g. 1.0 .. 0.4) covers the blocky region and is 0 at the seam/high camera. Use this to
     set the camera height/pitch thresholds rather than guessing.
3. **Gradient blur A/B:**
   - Off/on at the same pose (Dev option or debug command; default player setting off until
     accepted), strengths e.g. ramp 1.0..0.4 with max W 3 and 4 (2x2 vs 3x3 kernel) and max
     host-texel caps; log the active parameters and the mask variant (`[shadow-filter]` +
     shader hash/compile line) so the run is reproducible.
   - Check numerically: render at the same pose with blur off/on and compare the mask variant
     translation hash/compile count (no unexpected recompiles); check `shadowtrace` camera and
     trigger transition logs (enter/exit steps, dwell, no flapping across bobbing/shake); check
     no seam/shadow loss at the near/middle split (crossfade band and slopes), near grass,
     Link contact and TV/GamePad surfaces; check stability option on/off and Consistent shadow
     detail on/off.
   - Ask the player to compare: staircase hidden? near shadow too soft? high-camera control
     stays sharp and unblurred? any pop at the blur-region edge or seam?
4. **Dynamic near resolution + blur combined (after static + blur):**
   - Verify near 1x<->2x transitions in the log (step, camera height/pitch, thresholds, near/
     base pixels, `[shadow-filter]` variant/config, clear log); confirm no per-frame variant
     churn or allocation/resize churn; confirm the transition is hysteresis/dwell-bounded
     while bobbing the camera at the threshold.
   - Player checks the transition at several heights/pitches: is the resolution pop noticed,
     and does a continuous/eased blur weight help? Check bias/contact at both scales.
   - `perf_test.py` at stock clocks on Outset for each configuration (Original, static near
     only 2x, static + blur, dynamic low/high, High) and report verdict lines as printed
     without treating small differences inside the interval as gains/losses.
5. **Host checks:** extend `runtime/tools/area_sample_test.cpp` for generated-source shape
   (new helper, fail-closed paths, `w=0` equivalence, continuity, 2x2/3x3 tap counts, coarse
   box untouched) and run the pinned zig C++20 test; `shadow_crop_test` if crop/snap code is
   touched; build the NRO via the native Windows path in `AGENTS.md` and judge by its last
   line/exit code.

## 9. Open questions

- What exact camera variable (height above ground proxy, `eye.y - center.y`, pitch, or
  `hd_height`/`hd_heightoff`) best separates the player's failure views from clean views? Needs
  the Outset trace `V` rows at low and high camera.
- How strong does the gradient blur need to be to hide the staircase at the lowest camera
  (max W 3 vs 4 host texels at 2048, 2x2 vs 3x3) without making Link/grass contact shadows
  visibly soft? Player visual confirmation required.
- Does the `smax > 2 && smin < 1` anisotropic corner occur on Outset rocks/walls and is a
  minor-axis floor needed there?
- Does static near-only 2x change near contact/acne enough to need slice-0 slope-bias
  compensation, and how does that interact with the dynamic 1x<->2x switch?
- Is the 2048 whole-array clear affordable, or must active-region clearing / a separate near
  target be implemented before near-only 2x is cheaper than High in practice?
- Is the current static near-only 2x WIP console-verified? Until built/deployed and checked,
  all near-only 2x cost/look claims here are expectations from source.
