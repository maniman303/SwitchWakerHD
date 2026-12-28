# Sun-shadow edge waves: root cause and receiver fix

Status: **root cause identified and fixed (2026-12-25)**; diagnostic ablation removed. Remaining
change is the mask receiver center-depth/normal fix under Dev **Shadow stability improvements**
(default on). No new option/raw diagnostic kept.

Related: [shadow-stabilization-plan.md](shadow-stabilization-plan.md),
[shadow-system.md](shadow-system.md),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md).

## 1. Root cause: mask pixel center vs 1280x720 depth texel grid

The sun shadow mask (`PS 44D3BF00`, 2112 bytes) draws at **960x540** but gathers scene depth at
**1280x720** (ratio exactly 4/3). Mask pixel centers land at depth-texel fractional positions
**1/6, 1/2, 5/6** repeating every three mask pixels in x and y. The game did not reconstruct
depth at the pixel center: it used one corner of the `textureGather` 2x2 quad (`R4i.x`) paired
with the center view ray `R0`, and paired other corners (`R4i.y`, `R4i.w`) with offset rays not
matching their texel positions (corner up to ~0.83 depth texel from pixel center).

- Normal `N = cross(P2-P0, P1-P0)` was built from mismatched corner/ray pairs.
- Receiver/cascade depth `R2i.z` originally used farthest of four gathered depths
  (`max(R4i.x..w)`) multiplied by `R0`, adding a second displacement.
- At grazing angles one scene-pixel depth step is large: Outset trace at middle crop side
  8933.4 over 2048 texels -> middle texel 4.36 world units; single 1280x720 scene-pixel depth
  step at screen y=250 is tens of world units (older 10623.7/1024 gave 10.37 units/texel,
  ~57.7 units at y=250). Using corner depth with center ray moved reconstructed receiver tens
  of world units along view ray (~several shadow texels) in a screen-fixed pattern following
  3-row/column 4/3 phase.
- Shadow map itself verified static during walk trace (uploaded matrix linear coeffs constant,
  x/y translations only whole host texels, crop sides/depths held, splits/fades constant).
  Waves are moving world shadow edge sweeping across this screen-fixed receiver error field,
  worst at steep/grazing angles where depth step largest. Filter-kernel and map-resolution
  experiments couldn't remove it because receiver lookup point was wrong before filtering.

First attempt (base `R4i.x` instead of farthest max) removed second displacement only; corner-vs-
center ray mismatch remained; replaced by center-bilinear fix.

## 2. Implemented fix

`runtime/src/gfx/area_sample.h` (`rewrite_shadow_receiver`):

- Fetch exact 3x3 depth neighborhood with `texelFetch` (`base = ivec2(floor(uv*textureSize -
  0.5))`), bilinear-interpolate depth at mask pixel UV for `PV1iz` (receiver position, cascade
  depth selection, shadow lookup point).
- Rebuild surface normal from reconstructed center and +u/+v one-texel samples; ray steps per
  texel from `dFdx/dFdy` of `R0` divided by screen-space UV derivatives; normalize, sign-match
  game original normal. Keep game normal-offset (`20*(1-|N.L|)^9`), softness, cascade/fade math.
- Fail closed: if expected gather/decl/base UV/max-depth/light-dot anchors absent, leave mask
  source unchanged (log `[shadow-filter] receiver center-depth rewrite not applied`).

`runtime/src/gfx/deko/shaders_dk.cpp`: applies rewrite in 2112-byte sun mask translation only
while `render::shadow_stability()` on; existing stability bit in mask variant key retranslates/
invalidates on option change. `kTransVersion` 40 (39 was removed base-corner-only variant);
`[shadow-filter]` normal log reports mask byte size.

Earlier diagnostic approach (`wwhdOwnDepth`/`wwhdOwnNormal` with `gl_FragCoord` and a varying
shift) broke picture because it mapped mask fragment into scene-depth pixels separately from
mask's own varying coordinates; current version uses mask's own UV (`passParameterSem3`) and
exact `texelFetch` coordinates.

## 3. Removed diagnostic code

Removed from runtime/tools: `runtime/src/gfx/shadow_ablate.h` (bits, parser, layer-scale
helper); `shadow_ablate` state/accessors/wrapper, `WWHD_SHADOW_ABLATE`, debug `shadowablate`,
per-layer `middle-2x` width/bias plumbing; generated lookup ablation flags
(`lookup-single`/`lookup-3x3`/`lookup-footprint`), normal-offset off/clamp masks; `midPx` trace
field; Dev/UI text. Also removed two Continuous-era pass-through stubs `hook_027C9AFC`,
`hook_027F1088` (current `build/gen` defines `f_027C9AFC`/`f_027F1088` directly);
`hook_02737D54`, `hook_02736390`, `hook_027984FC` remain because current `build/gen` still
calls them; delete after retranslation.

## 4. Verification

- Host tests: `area_sample: ok` (fail-closed receiver rewrite + filter/crossfade tests),
  `shadow_crop: ok`.
- Offline deko compile rewritten 2048 mask (`mask_receiver_test.glsl`, 35108 bytes):
  `compiled 1/1; failed: 0 in glsl_to_deko, 0 in uam`, 219 ms.
- Native build `built build\switch-dk\wwhd.nro`, deployed (`crc32 ok`); console translation
  with stability on: `[shadow-map] shadow maps: near 2048, middle/far 2048, image 2048 (player
  2.00x)`, `[shadow-filter] ... middle/far 2048 px ..., 2 calls rewritten, crossfade 10%, far
  crossfade off, coarse box on, receiver bias on, 35108 bytes`, no rewrite warning, 1 mask
  compile 2194 ms, 0 failed shaders; left in Outset village.

## 5. Follow-up for moving thin casters (2026-12-25)

Player confirmed static/cliff shadows good enough after receiver-grid fix, but palm/grass
shadows still changed with animation and waved while walking. Remaining view-dependent lever
was shadow-map lookup kernel: near cascade screen footprint during walk spans ~0.5 to 13 host
texels (middle ~0.05-2); adaptive anisotropic footprint kernel rotated/widened/changed per 2x2
derivative block as camera moved, visibly changing high-frequency thin foliage shadows while
broad cliff edges hid it.

`rewrite_shadow_area` now, under **Shadow stability improvements**, uses fixed 3x3-tap 5-texel
tent (`wwhdShadowBox5`) for near/middle layers up to `smax <= 4` (blend to footprint kernel
over 4..5; far keeps fixed 3x3 box up to smax 2.5). Kernel view-independent, so thin foliage
keeps fixed world-map shape while camera walks; footprint kernel still covers extreme grazing/
far footprints. Duplicate compare (equal dithered UVs, `mNoiseWidth=0`) reuses first filtered
result, offsetting wider box cost. `kTransVersion` 41.

- Host tests pass (`area_sample: ok`, `shadow_crop: ok`); offline deko compile rewritten 2048
  mask (36326 bytes): 0 failures.
- Console build deployed (`crc32 ok`), both mask variants verified: stability on/consistent off
  (player's 1x setting) 32594 bytes compiled 1098 ms 0 failed; consistent on 36327 bytes compiled
  3579 ms 0 failed; option restored off; console left in Outset village (player 1.00x,
  stability on, consistency off).

Remaining follow-up if moving palm/grass shadows still change with caster animation: that is
caster-rasterization/alpha-coverage component (sub-texel thin casters), separate from lookup
kernel. Collected ideas: [shadow-flat-surface-shimmer-ideas.md](shadow-flat-surface-shimmer-ideas.md).
