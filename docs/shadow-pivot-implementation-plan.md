# Sun-shadow edge waves: root cause and receiver fix

Status: **root cause identified and fixed (2026-12-25)**. The diagnostic ablation build was
removed after the fix; the remaining change is the mask receiver center-depth/normal fix under
the existing Dev option **Shadow stability improvements** (default on). No new option or raw
diagnostic command is kept.

Related: [shadow-stabilization-plan.md](shadow-stabilization-plan.md),
[shadow-system.md](shadow-system.md),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md),
[shadow-far-edge-waves.md](shadow-far-edge-waves.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md).

## 1. Root cause: mask pixel center vs 1280x720 depth texel grid

The sun shadow mask (`PS 44D3BF00`, 2112 bytes) draws at **960x540**, but gathers the scene
depth buffer at **1280x720**. The ratio is exactly 4/3, so a mask pixel center lands at depth
texel coordinates with fractional positions **1/6, 1/2, 5/6**, repeating every three mask
pixels in x and y. The game's mask does not reconstruct the depth at the pixel center: it uses
one corner of the `textureGather` 2x2 quad (`R4i.x`) paired with the center view ray `R0`, and
pairs the other corners (`R4i.y`, `R4i.w`) with offset rays that do not match their texel
positions either (the corner is up to ~0.83 depth texel away from the pixel center).

- The normal (`N = cross(P2 - P0, P1 - P0)`) is built from the mismatched corner/ray pairs.
- The receiver/cascade depth `R2i.z` originally used the farthest of the four gathered depths
  (`max(R4i.x, R4i.y, R4i.z, R4i.w)`) multiplied by `R0`, adding a second receiver displacement.
- On a grazing surface one scene-pixel depth step is large: from the current Outset trace at
  middle crop side `8933.4` over 2048 texels, a middle texel is 4.36 world units; a single
  1280x720 scene-pixel depth step at screen y=250 is tens of world units (the older
  `10623.7/1024` Middle gave 10.37 world units/texel and ~57.7 units at y=250). Using a
  corner depth with the center ray moves the reconstructed receiver tens of world units along
  the view ray, i.e. several shadow texels, in a screen-fixed pattern whose amplitude follows
  the 3-row/column 4/3 phase.
- The shadow map itself was verified static during a walking trace: uploaded matrix linear
  coefficients constant, x/y translations stepping only in whole host texels, crop sides and
  depths held, and splits/fades constant. The waves are the moving world shadow edge sweeping
  across this **screen-fixed receiver error field**, worst at steep/grazing angles where the
  depth step is largest. Filter-kernel and map-resolution experiments could not remove it
  because the receiver lookup point itself was wrong before filtering.

The first attempted fix (base `R4i.x` instead of the farthest max) only removed the second
displacement; the corner-vs-center ray mismatch remained and the player still saw the same
waves. That variant was replaced by the center-bilinear fix below.

## 2. Implemented fix

`runtime/src/gfx/area_sample.h` (`rewrite_shadow_receiver`):

- Fetch the exact 3x3 depth neighborhood around the mask pixel with `texelFetch`
  (`base = ivec2(floor(uv * textureSize - 0.5))`), bilinear-interpolate the depth at the mask
  pixel's own UV (`mix(mix(d00, d10, f.x), mix(d01, d11, f.x), f.y)`), and replace
  `PV1iz = max(...)` with that center depth. This fixes the receiver position `P0 = R0 * z`,
  cascade depth selection and the shadow lookup point.
- Rebuild the surface normal from the reconstructed center and the +u/+v one-texel samples:
  the ray steps per texel come from `dFdx/dFdy` of `R0` divided by the screen-space UV
  derivatives, then the normal is normalized and its sign matched to the game's original
  normal. The game's normal-offset (`20 * (1 - |N.L|)^9`), softness and cascade/fade math are
  kept.
- Fail closed: if the expected gather/declaration/max-depth/light-dot anchors are absent,
  leave the mask source unchanged.

`runtime/src/gfx/deko/shaders_dk.cpp`:

- Apply the rewrite in the 2112-byte sun mask translation only while the Dev option
  **Shadow stability improvements** (`render::shadow_stability()`) is on. The existing
  `shadow_stability()` bit in the mask variant key invalidates/re-translates the mask when
  the option changes.
- `kTransVersion` is **40** (39 was the earlier base-corner-only variant, removed); `[shadow-filter]`
  keeps its normal log with the resulting mask byte size.

The earlier diagnostic approach (`wwhdOwnDepth`/`wwhdOwnNormal` with `gl_FragCoord` and a
varying shift) broke the picture because it mapped the mask fragment into scene-depth pixels
separately from the mask's own varying coordinates. This version uses the mask's own UV
(`passParameterSem3`) and exact `texelFetch` coordinates instead.

## 3. Removed diagnostic code

The temporary ablation build was removed from the runtime and tools:

- deleted `runtime/src/gfx/shadow_ablate.h` (bit definitions, parser, layer-scale helper);
- removed `shadow_ablate` state/accessors/wrapper, `WWHD_SHADOW_ABLATE`, the debug-server
  `shadowablate` command, and the per-layer `middle-2x` width/bias plumbing;
- removed the generated lookup ablation flags (`lookup-single`, `lookup-3x3`,
  `lookup-footprint`) and the normal-offset off/clamp masks from `area_sample.h` and
  `shaders_dk.cpp`;
- removed the `midPx` trace field and the Dev-tab/UI text added for the ablation controls;
- restored the regular two-layer resolution/bias/filter source and log formats.

The only other cleanup kept is the removal of the two Continuous-era pass-through stubs
`hook_027C9AFC` and `hook_027F1088` from `interp_fx.cpp` (the current `build/gen` defines
`f_027C9AFC`/`f_027F1088` directly and no longer calls them). `hook_02737D54`,
`hook_02736390` and `hook_027984FC` remain because the current `build/gen` still calls them;
do not remove them until `build/gen` is retranslated.

## 4. Verification

- Host tests: `area_sample: ok` (fail-closed receiver rewrite test and filter/crossfade
  tests), `shadow_crop: ok`.
- Offline deko compilation of the rewritten 2048 mask (`mask_receiver_test.glsl`, 35108
  bytes): `compiled 1 / 1; failed: 0 in glsl_to_deko, 0 in uam`, 219 ms.
- Pinned native build: `built build\switch-dk\wwhd.nro`, deployed (`crc32 ok`). Console
  translation with Shadow stability improvements on: `[shadow-map] shadow maps: near 2048,
  middle/far 2048, image 2048 (player 2.00x)`, `[shadow-filter] ... middle/far 2048 px
  ..., 2 calls rewritten, crossfade 10%, far crossfade off, coarse box on, receiver bias on,
  35108 bytes`, no "receiver center-depth rewrite not applied" warning, 1 mask compile
  (2194 ms), 0 failed shaders. The console was left in the Outset village state.

## 5. Follow-up for moving thin casters (2026-12-25)

The player confirmed static/cliff shadows are good enough after the receiver-grid fix, but
palm/grass shadows still changed with the animation and still waved while walking. The
remaining view-dependent lever is the shadow-map lookup kernel itself: the near cascade's
screen footprint during a walk spans ~0.5 to 13 host texels (middle is ~0.05-2), so the
adaptive anisotropic footprint kernel rotates, widens and changes per 2x2 derivative block
as the camera moves; high-frequency thin foliage shadows visibly change with it, while broad
cliff edges hide it.

`rewrite_shadow_area` now, under **Shadow stability improvements**, uses a fixed 3x3-tap,
5-texel tent (`wwhdShadowBox5`) for near/middle layers up to `smax <= 4` (blending to the
footprint kernel over 4..5; far keeps its fixed 3x3 box). The kernel is view-independent,
so thin foliage shadows keep a fixed world-map shape while walking; the footprint kernel
still covers extreme grazing/far footprints. The duplicate compare (equal dithered UVs on
the console, `mNoiseWidth = 0`) now reuses the first filtered result, offsetting the wider
fixed box cost. `kTransVersion` is 41.

- Host tests pass (`area_sample: ok`, `shadow_crop: ok`); offline deko compile of the
  rewritten 2048 mask (`mask_receiver_test.glsl`, 36326 bytes): 0 failures.
- Console build deployed (`crc32 ok`), verified both mask variants on the console:
  `Shadow stability on, Consistent shadow detail off` (player's current 1x setting):
  `32594 bytes`, compiled 1098 ms, 0 failed; then `Consistent shadow detail on`:
  `36327 bytes`, compiled 3579 ms, 0 failed; the option was restored to off. The console
  was left in the Outset village state (player 1.00x, stability on, consistency off) for the
  player's check.

Remaining follow-up if moving palm/grass shadows still change with the caster animation:
that is the caster-rasterization/alpha-coverage component (sub-texel thin casters), separate
from the view-dependent lookup kernel above.
