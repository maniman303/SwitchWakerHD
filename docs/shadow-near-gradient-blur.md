# Near-shadow gradient blur: research and design review

Status: **research/design record (2026-12-23; updated 2026-12-28)**. No runtime code implements
this page. Update: dynamic near-only 2x trigger and near gradient blur were prototyped and
console-tested, then removed at player request: static near-only 2x worked better; blur not
visibly effective (even strengthened to 4x4 grid with 1024-reference footprint and near/middle
edge fade). Player proposed "gradient blur on near shadow": camera high -> no blur/no 2x near
resolution; closer to ground (camera angle maybe better trigger than height alone) -> near
shadow blurrier, combined with planned dynamic near resolution trigger with hysteresis/dwell.
Baseline: [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) static near-only 2x
(implemented in renderer; uncommitted at writing then shipped). Related:
[shadow-system.md](shadow-system.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[shadow-near-middle-detail.md](shadow-near-middle-detail.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md),
[shadow-near-middle-implementation.md](shadow-near-middle-implementation.md) (crossfade).
Test scene: Outset village/beach lowest camera over ground between Link/camera + high/raised
control; no sea/title, no screenshots.

## 1. Confirmed and out of scope

Player A/B Outset: blockiness present with stability off/consistent detail off (vanilla near
magnification); Shadow maps High (2x all) helps -> halving shadow texel halves screen block size;
low-camera trace `hd_height=60`, middle~420: near texel anisotropic ~0.91 x 0.45 world units at
1024, ground 30-100 units ahead magnified ~2-6x (one shadow texel covers ~2.5-7.6 mask px; table
close-ground §2.2).

Question: can per-pixel progressive gradient blur on near shadow hide residual magnification
staircasing, how triggered, how combine with near-only 2x? Verified = current tree/docs; model/
speculative need trace/measurement/player confirmation.

Not revisited (rejected in close-ground/far-edge docs): mips/anisotropic filtering for compare
sampler (magnification reads mip0, no anisotropy, compare sampler one mip; depth mip averages
depth not coverage); global wider fixed PCF boxes and old adaptive square loops; dither
normalization (`mNoiseWidth` measured **0** console 2026-12-23, trace `N`); temporal jitter/
accumulation; layout/crop-hold changes.

## 2. Pipeline facts gradient blur fits into (verified)

### 2.1 Mask shader and lookup

- 960x540 `ShadowPrePass` pixel shader (2112 bytes; decompiled
  `build/mask_gl/239a8daca05e5fd9_ps.glsl` read-only reference). Gathers 2x2 scene depth, rebuilds
  receiver position/normal, offsets normal `20*(1-|N.L|)^9` world units, selects layer from
  three split thresholds `uf[1..3].x` (layer = count crossed: 0 near/1 middle/2 far), computes
  base UV `R127i.z/w` and receiver view depth `-R2i.z`.
- Game lookup two dithered hardware compares 0.8/0.2. `mNoiseWidth=0` => zero dither offsets, two
  compares same UV (verified console 2026-12-23; shader still issues both calls).
- `area_sample.h::rewrite_shadow_area` replaces both `texture(textureUnitPS1,...)` calls with
  `wwhdShadowWide`/`WideD`. Helpers:
  - `wwhdShadowKernel` dispatches layer `p.z <=0.5` near kernel, `>0.5` coarse kernel;
  - `wwhdShadowLayerUv` scales coarse-layer UV when middle/far render sub-rect of larger
    allocation (near-only 2x path);
  - each kernel computes `dx=dFdx(baseUv)*texels`, `dy=dFdy(baseUv)*texels` (host texels per mask
    pixel, derivatives of undithered base UV), clamps each derivative column `taps+1` host
    texels, SVD `smax/smin` + major axis in UV;
  - near layer: `smax<=2` single game `texture(t,p)`; `smax>2` overlapping-tap footprint kernel
    `W1=2+strength*(smax-2)`, fixed taps spaced `d1=clamp((W1-2)/(taps-1),0,1)` along major axis,
    `minorTaps` rows perpendicular when `smin>2`;
  - coarse layers with stability: fixed 3x3-host-texel box (`wwhdShadowBox`, four bilinear
    compares ±0.5 texel) when `smax <= boxLimit-0.5` (`boxLimit=2+1/strength`), blend to
    footprint over boxLimit±0.5. (Later commit added `wwhdShadowBox5` fixed 5-texel tent near/
    middle `smax<=4`; see system doc.)
- Config `shadow_filter_config(map_pixels)`: `{8 taps,2 rows,1.00x}` <=1024; `{12,2,1.25x}`
  >=2048. Original (player 1x) near2048 -> 12x2/1.25; middle/far1024 -> 8x2/1.00; High2048 all.
- Crossfade (Consistent detail default on): around first split `min(uf[1..3].x) ±10%`
  `rewrite_shadow_area` projects both near/middle unconditionally, derivatives unconditional,
  samples alternate cascade with same dither offsets via `WideD`, range guards alt UV/depth,
  writes mixed result both `R3i.x`/`R0i.x` preserving `0.8/0.2+farFade` tail. Far crossfade
  added later disabled (see system/handoff docs).
- Mask chain (guest, not port rewrite beyond console-grid taps): G channel blurred in place 3-tap
  ~1.36 mask texel Gaussian, copied/shrunk 240x135, blurred/enlarged 480x270; lit materials sample
  that level; uniform depth-unaware screen blur. Vulkan-only `render::shadow_edges/rims`
  depth-aware twin blur not deko/Switch path.

### 2.2 Per-layer resolution state (static near-only 2x baseline; later shipped)

Verified from working-tree diff then:
- `renderer.cpp` atomics `shadow_map_pixels()` allocation, `shadow_base_map_pixels()` middle/far
  effective, `shadow_near_map_pixels()` near effective; `shadow_layer_scale(layer)` near width/
  1024 slice0, base width/1024 slices1/2.
- `surfaces.cpp::wanted_scale_uncached`: `base=min(g_shadowFrame,2)`, `nearScale=min(2,base*2)`,
  `alloc=max(base,nearScale)`. Original: alloc2048 near2048 base1024 (image 2048²x3 D16=24 MiB,
  +18 over default); High all2048; Fast alloc1024 near1024 base512. Calls
  `invalidate_shader_variants()` when widths change; logs `[shadow-map]...`; mask key includes
  all widths.
- `draw.cpp` uses `shadow_layer_scale(depthSlice)` so slice0 renders full 1024 viewport at near
  scale, slices1/2 at base scale into lower-left sub-rect; `hook_027C8270` uses basePixels mode2
  origin snap/nearPixels mode1 translation snap; `update_shadow_bias_scales` computes middle bias
  using nearPixels/basePixels (later slope compensation nearPixels/1024); trace `B` rows mapPx/
  nearPx/basePx.
- `wwhdShadowLayerUv` scales only coarse UV (`p.xy*=wwhdCoarseUvRatio`, ratio base/alloc); near
  assumed fills allocation, derivatives coarse use `coarsePixels=texels*ratio`; `ts=1/allocPixels`
  correct in scaled UV space.
- `clear_depth_stencil` clears whole allocated image `bind_whole(pw,ph)` each slice; Original
  clears 3x2048² every frame though middle/far use 1024 quadrant (cost to measure/fix before
  claims near-only2x cheaper than High).

### 2.3 What mask has per pixel

| Quantity | Source | Cost | Notes |
|---|---|---|---|
| Receiver view depth d | `-intBitsToFloat(R2i.z)` | live | also splits/far fade; positive |
| Layer p.z | kernel param | live | 0 near/1 middle/2 far (alt layers own layer) |
| Undithered base UV | `R127i.z/w` | live | derivatives already taken for filter |
| Footprint J, smax/smin/axis | computed inside kernels | live | host shadow texels per mask px using layer effective map width |
| Normal softness `(1-|N.L|)^exp` | `R2i.w` -> B `uf[5].y*R2i.w` | live | incidence/grazing indicator not camera angle |
| Dither amplitude | `uf_remappedPS[19].x` | live | measured 0 console |
| Camera pose/height/pitch | not in mask uniforms | CPU read | pass via CPU gate/uniform if needed |

## 3. What gradient blur on near shadow can mean

### 3.1 Option A — per-pixel PCF support in mask shader (recommended shape)

Increase near-layer lookup support progressively with per-pixel weight `w` computed inside mask
(primarily already-computed magnification), keeping game compare/dither/weight tail and existing
`smax>2` footprint kernel. For layer0 magnified (`smax<=2`), instead of single 2x2 compare return
bounded fixed-tap blur support growing from game's 2 host texels to `W=2+k*w` host texels (or
`mix(center, blur, w)` fixed small kernel), `w=0` collapses exactly to game compare.

Only pipeline place seeing receiver's own shadow-map magnification and blending extra samples
before mask chain. Respects object depth (each receiver own UV). Continuous in space/time: `w`
varies smoothly per pixel, `W->2` collapses taps onto center no on/off pop. Affects only near
layer (`p.z<=0.5`) leaving middle/far/3x3 coarse box untouched. Real texture-compare cost on near
pixels (`N` taps/compare, twice for two compares) must be bounded/measured.

### 3.2 Option B — mask-chain post-blur gradient (not preferred)

Chain already blurs whole 960x540 G uniformly (3-tap Gaussian then quarter blur/enlarge). Stronger
near-camera gradient blur needs changing guest `mBlurWidth/mBlurType` (global not gradient, guest
tuned) or rewriting chain shaders `44B3AB00`/`44B39A00`/`44B43800` to weight taps by per-pixel
near weight. Mask outputs channels used (G shadow,B normal softness,R/A chain/key); carrying
weight needs spare channel/new target + pass computing weight; deko has no twin/depth-key infra
(`render::shadow_edges` Vulkan-only). Less selective: uniform screen blur can't tell magnified
ground shadow from sharp foreground object; bleeds shadow across depth discontinuities (why
Vulkan added depth-key twins); blurs near/far together unless gated. Only advantage cheap
high-radius blur, exactly what makes near shadows mushy/lose contact detail. Fallback only if
mask-shader tap cost unaffordable; do not start here.

### 3.3 Option C — combine with near-only resolution and camera trigger

Complementary: resolution reduces texel block size (only way recover real detail); blur trades
resolution/sharpness for smoother gradient over remaining blocks; dynamic resolution needs CPU
camera trigger (height/angle) + hysteresis/dwell while blur weight per-pixel magnification smooth/
pop-free; two interact at resolution switch (§6).

## 4. Available/best triggers

### 4.1 Candidate triggers compared

| Trigger | Where | Measures | Verdict |
|---|---|---|---|
| Camera height above ground | CPU camera eye `last_camera()+0xDC`/shadow camera `scam+0x258`, target/center `+0xE8`/`+0x264`, shadow camera height `+0x280/+0x7CC`, Link pos `play+GI(0x5B34)->+0x314`. Ground height under camera not stored directly | global camera clearance; needs ground proxy (Link height/scene query); shadow camera height field semantics need trace confirmation 4a.4 | Good global resolution gate; too coarse alone for blur |
| Camera pitch/angle | CPU eye->center `+0xDC/+0xE8`, also `hd_eye/hd_target +0x258/+0x264`; pitch atan2(...) | viewing attitude only; high camera can look steeply, low camera level; doesn't know receiver | secondary/combined with height; matches player suspicion but proxy |
| Receiver screen/view depth `-R2i.z` | mask shader | distance camera-receiver; falls off with distance | good fade/limit but near wall high camera still "near" needs gate |
| Shadow-map magnification `smax/smin` | live in mask helper | host shadow texels per mask pixel i.e. screen/mask px per shadow texel (`1/smin` worst axis) | **best primary blur trigger** per-pixel continuous zero CPU/uniforms falls off distance/grazing/incidence independent camera height convention |
| CPU estimate near magnification from projection | hook `027C8270`/`update_shadow_bias_scales` read context `mCroppedProjection` (`cp0`,`cp5`,`cp10`) + nearPixels/basePixels | near world texel size; with camera/ground distance proxy gives global "near ground magnified" score | reasonable CPU trigger dynamic near resolution; can't vary per pixel |

### 4.2 Why magnification/per-pixel weight beats global height switch

At low-camera Outset h=60, near texel ~0.91x0.45 at 1024: table from close-ground: d30 footprint
0.16 => near texels/px 0.18/0.36 => screen px per near texel worst/best 5.6/2.8; d50 4.2/2.1; d75
2.8/1.4; d100 1.9/0.93; d150 ~1/0.49; d300 0.27/0.14. Static near-only 2x doubles texels/px
halving px/texel.

Consequences: blockiness is already per-pixel gradient fading ~3-6 px/texel at d30-50 to ~1 at
d100-150 then crossing minification kernel `smax>2` around d~150; global height switch blurs
whole near cascade uniformly including 1:1/minified and pops at threshold. Weight from `smin`
(worst-axis magnification) reproduces requested gradient: `w = 1 - smoothstep(0.40,1.00,smin)`
(speculative exact edges) is ~1 where texel covers >=2.5 mask px, 0 at 1 texel/px, already 0
where existing `smax>2` kernel takes over (near ground anisotropy ~2 => `smin=1` corresponds
`smax~2`; other surfaces may leave `smax>2 && smin<1` corner). No new CPU state/uniform/hysteresis,
can't pop continuous per pixel; resolution automatic too: `texels` is layer effective map width so
near1x->2x doubles `smin` weakens blur where finer. Why not `smax` alone: magnification
`smin<smax<2`; `smin` is axis where texel covers most pixels (staircase step length) so using
`smax` ends blur early on anisotropic ground (d100 smax1.07 but smin0.53 still visibly magnified
other axis); `smin` also hands off existing `smax>2` kernel near d~150 measured table. Camera
height/angle still role for player's "high camera -> no blur/no2x": only practical trigger for
near resolution switch (CPU/renderer decision mask can't decide texture resolution); can multiply
`w` cheap gate `w *= w_cam` (smooth ramp not hard boolean/hysteretic) so high camera guarantees no
blur even corner `smin<1` and saves mask cost.

### 4.3 What CPU camera trigger can read now

`shadow_trace.cpp::format_camera` reads both: `interp::last_camera()` View near/far/fovy/aspect
`+0xCC..0xD8`, eye `+0xDC`, center `+0xE8`, up `+0xF4`, bank `+0x100`; pitch `atan2(center.y-
eye.y, hypot(center.x-eye.x,center.z-eye.z))`; camera height above look target `eye.y-center.y`.
Shadow layer camera `scam=ld32(play+GI(0x5AF8))`: same View + `hd_eye +0x258`, `hd_target +0x264`,
`hd_height +0x280`, `hd_eyeoff +0x7B4`, `hd_targetoff +0x7C0`, `hd_heightoff +0x7CC`, `hd_mode
+0x384`. `calculateShadowRanges` uses `height=mHeight+mHeightOffset-70`; hd_height height-related
but sign/offset behaviour at failure view open trace question; do not guess—capture trace `V` at
low failure view and high camera compare `hd_height`, `eye.y-center.y`, `eye.y-Link.pos.y`,
`|eye-target|`, pitch, middle. Ground height not runtime field; proxy Link `current.pos.y`
(`play+GI(0x5B34)->+0x314`) near Link over ground or `center.y`; neither ground under camera on
cliff/ledge; note limitation no scene raycast.

For resolution trigger reasonable CPU score (speculative thresholds calibrate trace): near2x when
`eye.y-center.y` or `eye.y-link.y` below enter threshold and/or pitch below downward pitch; exit
threshold higher by gap + minimum dwell e.g. 30 logic steps, latched per logic step
(`interp::logic_steps()`, 30 Hz) so 60fps passes can't flip map inside step.

## 5. Making blur gradual without popping/heavy cost

### 5.1 Kernel shape: do not reuse footprint line for magnified blur

Main technical trap: existing near kernel built for **minification** (`smax>2`): line taps along
major eigenvector of footprint ellipse (shadow-UV direction where one screen pixel moves most
texels), correct when footprint long. At **magnification** `smax<=2`, same eigenvector is **wrong**
direction hiding staircasing: `smin` smaller singular value, so `1/smin` (largest screen px per
shadow texel) along **minor** eigenvector perpendicular to major axis. Line along major blurs
axis where blocks already smaller leaving worst staircase untouched. Also `smax~smin` near-
isotropic eigenvector ill-conditioned/arbitrary. So magnified near blur should be **small 2D
kernel in shadow-UV** (symmetric/isotropic texels) independent of line orientation. Overlapping
bilinear-PCF taps triangle radius 1 host texel; spacing <=1 avoids gaps/partition-of-unity breaks
(as established sampling breakdown v2):

| Kernel | Taps/compare | Max support host texels | Notes |
|---|---:|---:|---|
| game compare `texture(t,p)` | 1 | 2 (bilinear 2x2) | baseline |
| 2x2 grid ±s/2, s in [0,1] | 4 | 3 | cheapest gradient, doubles ramp width |
| 3x3 grid {-1,0,1}*s, s in [0,1] | 9 | 4 | recommended first prototype |
| 4x4 grid spacing s in [0,1] | 16 | 5 | only if 4 insufficient; 32 calls two compares |

Spacing grows continuously `s=clamp((W-2)/(n-1),0,1)` with `W=2+k*w` per axis (2x2 max W=3, 3x3
max W=4). `w=0` `s=0` all taps collapse to same bilinear compare identical game; shader can
branch `if (w>0)` skip loops cost. Equal weights grid; spacing<=1 each bilinear tap unit total
weight average constant coverage. On-screen blur width `W/smin` mask px: at smin0.18 (1x,d30)
W4 ~22 mask px; smin0.5 W4 ~8; at 2x smin doubled same W half screen blur -> matches "weaker as
resolution rises", exact k/strength look choice player judges (§8). Cost guard cap W e.g. <=3 for
2x2/<=4 for 3x3; no unbounded loops/sparse taps; magnification blocks large only when smin small
few texels already span many screen px; huge screen blur undesired near contact. 2x2/3x3 option
design.

### 5.2 Anisotropy and smax>2 boundary

- Choose blur axis/shape from smin/smax ratio only if measurements show anisotropic near blocks
  need it; square simpler avoids eigenvector instability `smax~smin`. If anisotropic wanted orient
  short ellipse/line along minor eigenvector `(-axis.y,axis.x)` not major, cap ratio avoid smear.
- Blur also when smax>2? Existing near footprint kernel widens support `W1=2+strength*(smax-2)`
  continuous at smax=2 (taps collapse), gradient blur job is magnified `smax<=2`; duplicating
  inside smax>2 double-blurs minified/grazing costs more. Keep gradient branch inside smax<=2 near
  path. One corner falls between: `smax>2 && smin<1` (strongly anisotropic minified along one axis
  still magnified other); measured near-ground table ratio~2 so smax crosses2 where smin crosses1,
  but rocks/walls/steeper camera could hit. Verify trace/probe; if visible clean extension minor-
  axis floor on existing kernel (or blend 2D blur line result), not global boxes.
- Layer scope layer0 only (`p.z<=0.5`). Middle/far already 3x3 coarse box magnified (stability) and
  different bias/detail; blurring further increases seam mismatch. Crossfade band near kernel runs
  for alternate near sample too (`WideD` with `altLayer=0`), near look consistent blend; middle
  side unchanged.

### 5.3 Falloff/double blur/seam

- Distance falloff automatic via `smin`: farther receiver footprint/mask px grows, smin rises, w
  falls 0 before minification kernel starts. Explicit view-depth fade (`-R2i.z` smoothstep near
  shadow range) available cheaply if corner needed; start magnification only.
- Crossfade seam: near/middle crossfade looks up both over ±10% first split. Blur weight goes 0 by
  smin~1 and seam footprint in low-camera layout already much larger world footprint than near
  ground, seam doesn't get near-blurred vs middle-sharp jump. Global camera-gated blur instead
  main seam sharpness mismatch; another reason keep per-pixel magnification weight.
- Existing `mNoiseWidth=0`: two compares same UV so same kernel each gives 2x texture calls same
  result. Don't add new optimization inside this change (would alter mask source shape/tail); just
  account factor2 cost model note future safe zero-noise detection if needed.
- Near sharpness: Link contact shadow/small props/grass near camera exactly magnification largest;
  gradient blur softens toward requested "blurrier near". Keep ramp indexed visible magnification
  (`smin <=~1`, full strength below ~0.4-0.5) not camera distance; expose Dev/debug strength player
  picks minimum hiding staircase; do not blur where `smin>=1` (blocks already <=1-2 mask px).

### 5.4 Why not chain blur/dither/mips

Covered §3.2/§1; chain blur uniform depth-unaware; dither measured0; mips/aniso don't apply
magnification; global boxes/adaptive loops/temporal rejected.

## 6. Interaction with dynamic near-only 2x resolution and hysteresis

### 6.1 Resolution switch mechanics (baseline + dynamic)

Static near-only2x uses `nearScale=min(2,base*2)` always. Dynamic changes `nearScale =
nearActive ? min(2,base*2) : base` (policy §4a.4 close-ground: High always2x, Fast0.5/1x, Original
1x/2x); allocation stays max (`alloc=max(base,min(2,base*2))`) so switching changes per-slice
effective scale not memory allocation. Currently mask assumes near fills allocation (`LayerUv`
only scales `p.z>0.5`); dynamic near1x in2x allocation extend per-layer UV ratios: near
`ratio=nearPixels/allocPixels` (1.0 at2x,0.5 at1x), coarse base/alloc; derivative footprint uses
layer effective pixels; filter config per layer effective width (1x near gets8-tap/1.0,2x near
12/1.25 or bake one config slight look change §6.3). `update_shadow_bias_scales` near slice slope
compensated nearPixels/1024 and middle matches near world bias; dynamic switch bias calibration
across switch (compensation keeps world bias constant across switch if included). Clear cost whole
allocated image 4x clear even middle/far1024; clear only active sub-rect or separate near target
before measuring true cost.

### 6.2 Blur weight across resolution switch

If `w` computed from host `smin` using nearPixels, switching near1x->2x doubles smin -> w drops,
kernel screen blur W/smin drops too: physically sensible but adds second simultaneous change
(sharper detail + less blur) same frame as resolution switch making switch more noticeable.
Alternative compute weight from resolution-independent reference footprint (`smin_ref =
smin_host * 1024/nearPixels`), target screen-space blur radius `R_px(w)` converted to host texels
`W=R_px*smin_host`; blur amount screen pixels continuous across switch only underlying shadow
detail/bias changes. Further low-pass blur factor few logic steps around switch (6-10) ease rather
than snap; speculative need player eye. Can blur make switch less noticeable? Partly 1x side blur
hides blockiness so difference soft vs sharp not blocky vs sharp; if thresholds chosen where1x
acceptable switch modest sharpness/detail change; cannot hide bias/slope change/first-switch shader
variant compile (need bias compensation, variant pre-warm or padding uniform, place unlikely
looking at crisp edge exact transition). Blur also can lower resolution threshold/reduce dwell
pressure if1x+blur acceptable (start other way 2x when low measure both).

### 6.3 Shader variant key and uniform padding

`shaders_dk.cpp::keyFor` currently keys mask allocPixels/basePixels/nearPixels/shadow_uniform/
shadow_stability (`kTransVersion` 28 then); any generated source change bump `kTransVersion` so
old cache records not answer old source (offline DKSH misses once/compiles console). Tunables two
ways: (1) **bake generated source constants** and include variant key if runtime-changeable,
toggling Dev option retranslates/recompiles (hitch unless pre-warmed) simple matches crossfade/
coarse box gating; (2) **pass runtime values in already-declared unused padding uniform**
`uf_fragCoordScaleCompatPadding` (Vulkan branch 16 bytes immediately before `uf_tex0Scale`;
`area_sample::rims_offset` locates at `offset_texScale[0]-16`). Decompiler emits padding because
mask doesn't read `uf_fragCoordScale`; deko `offset_fragCoordScale=-1` so currently leaves zero/
doesn't write (verified `shaders_dk.cpp::pack_uniforms` + decompiler header). Writing x=blur
strength/camera gate (y=near UV ratio if dynamic) in deko uniform pack tracking incremental memo
(`looseSame`/dirty granules) lets one compiled mask variant serve all values no variant churn;
used by Vulkan for shadow_rims; **not implemented in deko**, needs host-side/uniform-cache test
before relying. First experiment baking less risky; padding right long-term form for per-frame
camera-gated sliders/uniforms.

### 6.4 Trigger thresholds/hysteresis/dwell (CPU)

Recommended concrete shape (thresholds speculative until Outset trace read): compute once per
logic step camera state (`hook_02736C10` or small per-step helper) `cameraHeight=eye.y-center.y`
(and/or eye.y-link.y), `pitch=atan2(center.y-eye.y, hypot(...))`; read hd_height/hd_heightoff
only trace candidates until correlation failure view confirmed. Near-resolution state per context/
global: enter2x when low-camera score below enter threshold; exit only above exit threshold
separated gap (hysteresis e.g. 20-40 world units or few degrees pitch) + minimum dwell e.g. 30
logic steps; latch once per logic step; log every transition with step,height,pitch,middle,both
thresholds console log check numerically. Apply render thread same atomics `set_shadow_layer_pixels`;
keep allocation constant 2048; avoid `invalidate_shader_variants()` every toggle (drops draw
memos/translation records); ideally both near-scale mask variants compiled/kept or padding uniform
path. Gate blur `w` smooth camera factor if player sees unwanted blur high camera
(`w_cam=1-smoothstep(exitHeight,exitHeight+band,cameraHeight)`), keep resolution hysteresis
separate; no hard cut blur inside frame.

## 7. Concrete implementation sketch

### 7.1 Files/functions

| File/function | Role | Notes |
|---|---|---|
| `area_sample.h` `rewrite_shadow_area`, `wwhdShadowKernelNear` | add near-layer magnified blur: inside `p.z<=0.5` kernel compute `w` from `smin` (+ optional camera gate/strength); when `smax<=2 && w>0` return compact 2D blur (2x2/3x3 fixed taps, spacing `W=2+k*w`), continuously collapsed to game compare; keep `smax>2` footprint kernel/coarse layers untouched; update `shadow_footprint_plan`/comments/tests if plan mirrors branch | Pure generated GLSL; bump `kTransVersion`; bounded constants no dynamic loops |
| `shaders_dk.cpp` `translate`, `keyFor` | emit/bake new config, log `[shadow-filter]` e.g. near gradient ramp/Wmax/taps/strength; if runtime-tunable add variant key or padding uniform | key already 3 widths; bump version |
| `shaders_dk.cpp` `pack_uniforms`/`cached` | optional write `uf_fragCoordScaleCompatPadding.x/.y` from runtime value mirroring Vulkan rims, include incremental input tracking | only needed live camera gate/slider without variant churn |
| `renderer.{h,cpp}` | add blur enable/strength or baked constants; optional camera gate state/near resolution state/accessors dynamic 2x | atomics between game logic/render; near pixel getters exist |
| `interp_fx.cpp` `hook_02736C10`, `update_shadow_bias_scales`, `hook_027C8270` | CPU camera trigger dynamic near resolution; hysteresis/dwell latch; transition log; optional slice0 bias slope compensation; keep near/base pixel/snap widths consistent | hook runs every shadow pass; bias reads near/base pixels |
| `surfaces.cpp` `wanted_scale_uncached`, `clear_depth_stencil` | dynamic nearScale from trigger keeping allocation max; extend `LayerUv` ratios near<alloc; consider active region clear avoid 4x | near scale changes update renderer atomics/variant key; avoid per-toggle variant invalidation if possible |
| `draw.cpp` | already selects `shadow_layer_scale(depthSlice)` + bias scale; verify near1x-in-2x viewport/scissor matches lower-left sub-rect mask samples | no new work if UV ratio matches |
| `shadow_trace.{h,cpp}`, debug/Dev | record near-scale transitions/camera fields; optional A/B debug/env for blur on/off strength no picture change off | follow shadowscale/stability/trace pattern; test options off default |
| `area_sample_test.cpp` | tests generated source shape, `w=0` equals single compare, continuity smin edges, tap/cost config, coarse/box unaffected, fallback fail-closed | pinned zig C++20 |

### 7.2 Per-pixel weight sketch (all ALU already available)

```
// inside wwhdShadowKernelNear after smax/smin computed (host texels per mask pixel)
float wMag = 1.0 - smoothstep(0.40, 1.00, smin);   // 1 at <=0.4 (>=2.5 px/texel), 0 at >=1
float w = wMag * wwhdNearGradient;                  // baked/enable or padding uniform (0..1)
if (!(smax > 2.0)) {
    vec4 c = texture(t, p);
    if (w <= 0.0) return c;                         // unchanged game path
    float W = 2.0 + 2.0 * w;                        // 3x3 grid; support <=4 host texels
    float s = clamp((W - 2.0) / 2.0, 0.0, 1.0);     // spacing <=1
    float sum = 0.0;
    for (int j = -1; j <= 1; ++j)
      for (int i = -1; i <= 1; ++i) {
        vec2 q = p.xy + vec2(float(i), float(j)) * s * ts;
        sum += texture(t, vec4(q, p.zw));
      }
    return sum / 9.0;                               // at s=0 9 identical == c
}
// existing smax > 2 footprint kernel unchanged...
```
`ts=1/allocPixels` in layer scaled UV space (for near layer fills allocation; with dynamic near
sub-rect per-layer ratio preserves). `s` per axis; using `W` directly (not `mix(c,blur,w)`) keeps
kernel normalized continuous at s=0. Branch only `w>0.0`; boundary exact smin=1 weight 0, smin=0.4
reaches1 smoothly. `ts`/`texels` near follow layer effective map width so footprint/blur spacing
same host-texel units (static near-only2x already passes nearPixels; dynamic needs per-layer ratio
§6.1).

### 7.3 Expected cost/risks

| Item | Cost/risk | Confidence |
|---|---|---|
| Mask blur near magnified pixels | 4 or 9 compare calls/dithered compare vs1, times game's2 compares (same UV mNoise0): ~8 or18 calls/blurred near pixel only where w>0 and near layer; near ground large screen share at failure view | tap count verified; GPU ms not measured—must run `perf_test.py` stock clocks |
| Static near-only2x baseline | near fill4x low/always(static) or active; array24MiB(+18); whole-array clear ~4x clear; mask variants on scale change; High known ~17-20% busiest | shadow pass/clear ~0.8-1.5/0.4-0.6ms Default; near-only below High but clear fix/measure required |
| Near sharpness | softens Link/grass/contact shadows where smin smallest; ramp/strength/Dev A/B mitigable trade intended | visual player required |
| Shader variant/compile | new source -> new kTransVersion/GLSL hash -> one console uam compile first use (offline cache miss); dynamic toggle second variant unless padding uniform | mechanism verified; hitch timing not measured |
| Bias side effect near2x | compensated slice0 slope nearPixels/1024 middle matches near1024 world bias; first uncompensated build halved middle slope -> acne fixed | source/log checked; visual pending at time |
| Camera trigger | extra CPU reads negligible; wrong field/threshold flaps/wrong views; ground proxy approximate | thresholds speculative trace+player |
| Seam/crossfade | intended minimal per-pixel magnification weight; global camera-gated blur could mismatch middle seam needs falloff | reasoned geometry; verify numeric/visual |
| First-switch pop | resolution1x<->2x changes detail/near bias one frame; blur continuous or eased cannot hide bias/compile | player test transition |

### 7.4 Verdict and recommended experiment order

Verdict feasible/low-risk generated mask-shader change: per-pixel magnification weight from
already-computed smin/smax (not global height switch), bounded compact 2D kernel (start2x2/3x3 W<=3-4
host texels) layer0 only, smoothly collapsed to game single compare w=0, leave existing smax>2
footprint kernel/coarse 3x3 box. Hides residual near magnification staircasing no detail recovery;
main costs mask compares where blurred + reduced near sharpness measurable. Dynamic near-only2x
needs CPU camera height/pitch trigger with hysteresis/dwell; blur weight stay per-pixel (or
resolution-independent reference footprint) so features don't fight at switch; keep smooth optional
camera gate for player "high camera -> neither blur nor2x"; don't use rejected approaches (mips/
aniso/global wide boxes/dither/temporal). Order: 1 finish/verify static near-only2x (done: logs/
traces/variants; costs measured; visual pending) decide if gradient blur still wanted; 2 add
magnification-driven near gradient blur mask change with Dev/debug A/B off/default strength/ramp
tunable baked first; host test+NRO; A/B Outset low failure+high control; `perf_test.py` stock clocks;
3 if hard high-camera suppression wanted add smooth CPU camera gate trace tuned; padding uniform
writer only if per-frame runtime values needed; 4 dynamic near1x<->2x with camera height/pitch
trigger hysteresis/dwell; extend UV ratios near subrect/dynamic scale, filter config/variant
warm-up/padding, bias slope calibration, player transition; clear active region/separate near
target if cost material; 5 only if resolution+blur insufficient N2/N3/N4; not mip/aniso/global
boxes/dither/temporal.

## 8. Measurement and validation plan on Outset

Agents no screenshots/capture commands; numeric checks log/`shadowtrace`/counters/profiles/host
tests; player confirms visual.

1. Baseline static near-only2x: expect `[shadow-map] shadow maps: near 2048, middle/far 1024,
   image 2048 (player 1.00x)`, `[shadow-filter] ... near2048 12x2/1.25 middle/far1024 8x2/1.00`,
   `[shadow-layer] shadow map clear: first N,3 slices`; compare failure view vs `shadowscale 1`
   baseline/High `shadowscale 2` player visual; record block period halves?; stock-clock
   `perf_test.py` (check `[dk] clocks` 1020/384 no sys-clk override) Default/static near-only2x/
   High; note whole2048 clear cost so saving real.
2. Trace failure view/camera controls: `raw shadowtrace on`, short low failure+high control with
   `mark`. Parse `V` `hd_height`,`hd_heightoff`,`eye`,`center`,`hd_eye`,`hd_target`,link pos,
   `hd_mode`; compute pitch/eye.y-center.y/eye.y-link.y; `B` `nearPx`/`basePx`, crop side, near
   `cp0/cp5`; `M` matrices. Offline compute near-layer Jacobian smax/smin at ground points between
   camera/Link confirming smin ramp (~1.0..0.4) covers blocky region and 0 at seam/high camera;
   set thresholds from this not guessing.
3. Gradient blur A/B: off/on same pose (Dev/debug; default player setting off until accepted),
   strengths ramp1.0..0.4 max W3 and4 (2x2 vs3x3) caps; log active params + mask variant
   (`[shadow-filter]` + shader hash/compile) reproducible. Numeric check: blur off/on mask variant
   translation hash/compile count no unexpected recompiles; `shadowtrace` camera/trigger logs
   (enter/exit steps,dwell,no flapping across bobbing/shake); no seam/shadow loss near/middle
   split (crossfade band/slopes), near grass, Link contact, TV/GamePad; stability on/off and
   consistent detail on/off. Player compare staircase hidden? near too soft? high camera control
   stays sharp/unblurred? pop at blur-region edge/seam?
4. Dynamic near resolution+blur combined after static+blur: verify near1x<->2x transitions log
   (step,height/pitch,thresholds,near/base pixels,`[shadow-filter]` variant/config,clear log); no
   per-frame variant/allocation/resize churn; hysteresis/dwell bounded bobbing threshold. Player
   transition at several heights/pitches: resolution pop noticed? continuous/eased blur weight
   help? bias/contact at both scales. `perf_test.py` stock clocks Outset Original/static near-only
   2x/static+blur/dynamic low-high/High report verdict lines as printed not treat inside interval
   gain/loss.
5. Host checks: extend `area_sample_test.cpp` generated source (new helper, fail-closed, w=0
   equivalence, continuity, 2x2/3x3 tap counts, coarse box untouched) pinned zig C++20;
   `shadow_crop_test` if crop/snap touched; build NRO native Windows path judge last line/exit.

## 9. Open questions

- Exact camera variable best separating failure views from clean views (height above ground proxy,
  `eye.y-center.y`, pitch, `hd_height`/`hd_heightoff`)? needs Outset trace `V` low/high camera.
- How strong gradient blur must hide staircase lowest camera (max W3 vs4 host texels at 2048,
  2x2 vs3x3) without making Link/grass contact visibly soft? player visual.
- Does `smax>2 && smin<1` anisotropic corner occur Outset rocks/walls, need minor-axis floor?
- Does static near-only2x change near contact/acne enough to need slice0 slope-bias compensation,
  interaction dynamic1x<->2x switch?
- Is 2048 whole-array clear affordable or must active-region clearing/separate near target be
  implemented before near-only2x cheaper than High in practice?
- Is current static near-only2x WIP console-verified? (yes, see close-ground §4a.6) — until
  built/deployed/checked cost/look claims were expectations from source.
