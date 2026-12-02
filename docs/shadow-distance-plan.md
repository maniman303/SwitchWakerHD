# Shadow distance: the Picture tab setting and how the HD cascades work

Status: **implemented** (2026-12-02); the pass lengths were revised the same day to the near-pass-only
layouts (High 1.5x, Very high 3x near pass; the other passes keep the game's lengths). The Picture tab
has one shadow setting, **Shadow distance**, saved as `switchShadowDistance`. A separate **Shadow
passes** option was added the same day, tried and **removed again** (section 6). The console/emulator
visual check of the final build is still pending. Section 7 has the confirmed shimmer finding: the
shadow lookup on grazing ground (an anisotropic footprint the mask's 2x2 PCF + two taps cannot
integrate), plus the cascade seam at the near→middle transition; the tried projection-snap/layout-hold
and dither changes are not in the tree. The technical reference is
[docs/shadow-sampling-breakdown.md](shadow-sampling-breakdown.md).

## 1. The setting

| Setting | Choices | What the player gets |
|---|---|---|
| **Shadow distance** | **Default** / **High** / **Very high** | Default is the game's own cascade distances (pixel-identical to today). High makes the **near pass 1.5x** the game's near pass and keeps the **middle and actor pass lengths** (they are simply shifted out by the extra half span, so the middle/far seam moves in to 3910). Very high makes the **near pass 3x** the game's near pass and keeps the middle and actor lengths (shifted out by the extra two spans; the middle/far seam at 5365). High renders the maps 1.5x larger; Very high asks 3.5x with a 3x floor and a 4x cap, so it is the heaviest shadow setting. |

It is independent of **Shadow maps** (0.5x / 1x / 2x, `switchShadowScale`), which multiplies the same
array, and it is capped separately per mode (High 2x, Very high 4x).

## 2. How the game's sun shadows work

All of this is the HD renderer's `hdLayerShadow_c` (`decomp/wwhd_src/hd/hd_layer_shadow.cpp`), built on
`agl::CascadeShadow`. The port recompiles the same code, so the offsets and values below are the ones
that run.

- **One depth array, three cascades**: `constructLayerShadow` sets `mCascadeCount = 3`, `mResolution =
  1024 x 1024`, `mCascadeDistances = (1400, 1600, 3900, 4100)` (fallback fade ends), `mCascadeScales =
  (0.5, 2.0, 4.0, 2.0)`, `mBiasParameters = (1.25, 1.75, 0.001, 0.0001)`, `mDepthBias = -0.2`. One
  depth texture array holds one layer per cascade.
- **Distances are camera-derived, not player-derived** (`calculateShadowRanges`, `drawShadowPass`):
  `middle = clamp(|eye-target| * 2.5 - 4*heightAdjustment, 300, 1000)`, `far = middle + clamp((middle -
  near) * 2.5, 500, 2500)`, `near = 30`, `depth = 14000`. Typical: `30 / 1000 / 3425 / 14000`. Event and
  demo cameras use hard-coded small ranges.
- **What each cascade draws**: cascades 0 and 1 draw world + actors + effects; cascade 2 draws **only
  actors** (models). There is no per-cascade mesh LOD and no different shader per cascade.
- **Quality is texel density**: all three share the same resolution, so density comes from how much
  world a layer covers (and from the map scale). Default: ~0.95 / 2.4 / 10.3 world units per texel for
  cascades 0 / 1 / 2. The 960x540 screen-space shadow mask (and its blurs) softens the result.
- **Bias**: `mCascadeScales` is the offset the lookup is pushed along the surface normal, in texels of
  that cascade. It must stay near 2 texels for a coarse cascade or every receiver samples its own
  texel's depth (self-shadow). The game's per-cascade values are that minimum.

## 3. The High and Very high layouts and what their density is

High makes the near pass 1.5x the game's near pass (near fixed, so the near/middle seam is at 1485) and
keeps the game's **middle and actor pass lengths** (2425 and 10575 units at the normal layout); they are
shifted out by the extra half span, so the middle/far seam moves in to 3910. Very high makes the near
pass 3x the game's near pass (the near/middle seam at 2940) and keeps the same middle/actor lengths,
shifted out by the extra two spans (the middle/far seam at 5365):

| Mode | near | middle | far | depth | (map) |
|---|---:|---:|---:|---:|---:|
| Default | 30 | 1000 | 3425 | 14000 | 1024 |
| High | 30 | 1485 | 3910 | 14485 | 1536 (1.5x) |
| Very high | 30 | 2940 | 5365 | 15940 | 3584 (3.5x; 3x..4x) |

Density with the mode's own map (world units per texel):

| Mode | cascade 0 | cascade 1 | cascade 2 (actors) |
|---|---:|---:|---:|
| Default | 0.95 | 2.4 | 10.3 |
| High | 0.95 | 1.58 | 6.9 |
| Very high | 0.81 | 0.68 | 2.95 |

Pass lengths in world units (the default 30 / 1000 / 3425 / 14000 camera):

| Mode | near pass | middle pass | actor pass | total world range |
|---|---:|---:|---:|---:|
| Default | 970 | 2425 | 10575 | 3425 |
| High | 1455 | 2425 | 10575 | 3910 |
| Very high | 2910 | 2425 | 10575 | 5365 |

So High's near pass stays Default's 0.95 units/texel (1455/1536), its middle pass keeps the game's
2425-unit length at 1.58 (Default's middle is 2.4), and its actor pass 10575 at 6.9; the middle/far
seam is at 3910. Very high's near pass is 3x Default's near pass at 2910/3584 = 0.81 units/texel
(slightly finer than Default's 0.95: the 3.5x map factor over a 3x pass), its middle pass keeps 2425
at 0.68, and its actor pass 10575 at 2.95; the middle/far seam is at 5365. The fade bands **keep the
game's own widths** (200 and 970 units at a normal camera) and only move to the new positions: scaling
them with the pass made the near transition ~1050 units wide, which the first Eden run showed as a
blurred shadow that no shadow-map size fixed.

The cost is the maps: three 3072x3072 D16 layers are ~57 MB at Shadow maps Original (4096x4096 x3,
~100 MB, at Shadow maps High, which Very high allows: the 3.5x factor with a 4x cap, so raising the
Shadow maps setting actually sharpens it). The near and actor passes draw ~12x Default's shadow
pixels at 3.5x; the middle pass covers its 2425-unit band. The near cascade culls a ~2900-unit
radius, i.e. many more world casters than Default's 970, at 0.81 units/texel at 3.5x maps. The
`[dk] shadow map` line shows the size actually allocated; if the image pool refuses it, the maps stay at
the smaller size and only the distance changes.

### Could the middle pass be as detailed as the near pass?

The middle pass already draws the *same* geometry as the near pass (world + actors + effects) and uses
the same bias; the only thing "detail" means here is texels. A cascade's density is set by two free
variables: **the distance band it covers** and **the map size** (shared by all three layers). The bands
are contiguous (`[near, middle]`, `[middle, far]`, `[far, depth]`), so:

- **Shrinking the middle band** (moving `far` closer) is the only in-layout way to make it denser; Very
  high removed it entirely and put its distance into the near pass, which is the detailed one. A wide
  near pass is exactly a density trade: 5092 units at 3x maps is 1.66 units/texel, against Default's
  near pass at 0.95 over 970 units.
- **Raising the map scale** gains density without losing range: 4x maps (4096x4096 x 3 layers) would give
  the current 3x middle band 1.78 units/texel, but that is ~100 MB of depth memory and 4x the pixels of
  the already-heavy 3x mode.
- **A fourth cascade** would let near, middle and far each keep a band *and* gain density. The engine's
  data is fixed at three: `hdShadowEnvironmentParameters_l::mMatrices[3]`, `mDistances[4]`, and the
  three-slice array (`is_shadow_map()` accepts `slices <= 3`), so that is not a setting.

## 4. Implementation

- `runtime/src/gfx/shadow_distance.h` — `render::ShadowDistance` (Default/High/Very high), name and
  setting parsing, and the pure transforms `shadow_distance_apply_splits` / `shadow_distance_apply_fade`.
  Only the **near pass** grows: 1.5x the game's on High, 3x on Very high. The middle and actor passes
  keep the game's own lengths and are shifted out by the extra near span; the fades move to the same
  positions. Both validate the game's values and return whether they wrote anything.
- `runtime/src/gfx/renderer.{h,cpp}`, `gfx/switch_renderer.h`, `gfx/deko/backend.cpp` —
  `render::shadow_distance()` / `set_shadow_distance()` (default Default, test default
  `WWHD_SHADOW_DISTANCE=default|high|veryhigh`); the near-cascade projection test lever
  `shadow_near_quant()` (off by default).
- `runtime/src/interp_fx.cpp` — the distance is latched at the start of `hook_02736C10`
  (`drawShadowPass`); `hook_027987BC` applies the split transform before the game's cascade update
  (`updateShadowSurface`) and keeps the transformed splits for the cull job; `hook_027FB678` applies the
  fade transform before `uploadShadowEnvironment` and **keeps** the transformed fades in the environment
  object, because the main scene and the materials upload the same object again after the shadow pass.
  (Restoring them there made High last one frame and then look like Default.)
- `runtime/src/gfx/deko/surfaces.cpp` — High renders the shadow map array at 1.5x the player's Shadow
  maps scale; Very high asks 3.5x with a 3x floor and its own 4x cap (High keeps the 2x cap); the mode
  is latched with the shadow scale and bumps the surface epoch when it changes. The log line is
  `[dk] shadow map ...: 1.00 -> 1.50 (1536x1536 image)`.
- `runtime/src/platform/{settings_switch.h,settings_switch.cpp}` — `switchShadowDistance`, applied at
  start; absent/invalid (including an old `"low"`) is Default.
- `runtime/src/platform/overlay_switch.cpp` — the Picture tab's row under **Shadow maps**.
- `runtime/src/platform/{ui_text_switch.h,ui_text_switch.cpp}` — the label, three choices and tips in all
  six language blocks.
- `runtime/src/platform/debug_switch.cpp` — `raw shadowdistance [default|high|veryhigh]` and
  `raw shadowquant [0|1]` (live, not saved).
- `runtime/tools/shadow_distance_test.cpp` + `CMakeLists.txt` — unit tests for the split and fade
  transforms (the near-pass factors and the kept middle/actor lengths), the degenerate/no-fade cases and
  the setting names (`ctest -R shadow_distance`).
- `runtime/src/gfx/deko/shaders_dk.cpp`, `runtime/src/gfx/area_sample.h`, `tools/switch/dksh_cache/translate.cpp`
  — the shadow mask's console-grid fixes on deko3d (the committed "Port shadows fixes at high res";
  section 7).
- `tools/recomp/hooks.txt` — `02736C10`, `027987BC`, `027FB678`; `tools/recomp/switch_skip_hooks.txt`
  keeps them on the Switch for this setting (they also serve the 60 fps interpolation blend).
- `tools/switch/perf_test.py` — records `switchShadowDistance` with the boot conditions.

## 5. How to exercise it

- Menu: Picture > **Shadow distance** > Default / High / Very high (saved as `switchShadowDistance`).
- Debug server: `raw shadowdistance default|high|veryhigh` (live, not saved).
- `settings.ini`: `switchShadowDistance=default|high|veryhigh` (absent/invalid = Default).
- Expected at a normal camera (the game's current layout, no forced reference): Default `middle 1000`,
  `far 3425`, `depth 14000`; High `1485 / 3910 / 14485`; Very high `2940 / 5365 / 15940`. The split
  follows the game's own `middle` (which moves a little with the camera's boom/height); the transform
  keeps the near-pass factor and the game's middle/actor lengths. The log prints one
  `[shadow-distance] <mode> split: ...` and one `... fade: ...` line per mode change, and `[dk] shadow
  map` shows the array's size.
- The far cascades use the game's **texel-quantized cropped projection** (mode 2) instead of the retail
  fit: at the first shadow pass the port finds the retail tuning block by its 18-float signature and sets
  `mOtherMode` (base + 0x4A) to 0 (`[shadow] far cascades: texel-quantized projection (tuning ........)`).
  `WWHD_SHADOW_STABLE=0` keeps the retail fit for an A/B. This is the first thing to revert if the far
  shadows lose casters or change shape.
- Watch for: casters at the new far edges (the cull job must see the same splits), no band at the old
  middle, and shadow acne on slopes. The maps keep the density, but D16 depth precision over the wider
  near range and the 3.5x map's memory/GPU cost are the things to look at.
- **Near-cascade projection**: the game's far cascades use its cropped mode 2, whose origin
  `geometry::quantizeDown` puts on the map's texel grid; cascade 0 keeps mode 1, which has no snap, so
  its origin **swims** by sub-texel amounts as the camera moves. `raw shadowquant 1` (or
  `WWHD_SHADOW_NEAR_QUANT=1`) gives cascade 0 the game's own quantized, cropped mode 2 by writing the
  surface view's `mMode` (`surface + 0x2C0`, stride `0x5B4`, `+0x7C`) to 2 before
  `updateShadowSurface`; it is **off by default** because mode 2 also crops the map to the bounds'
  diameter (a square), which loses roughly a third of the near cascade's texels and reads as blur
  (seen on Eden, 2026-12-02). A port-side snap of mode 0/1's render matrix was tried and is described
  with the grazing finding in section 7; it is not in the tree.
- **The remaining shimmer is the grazing-ground lookup**, not the split math: see section 7 and
  `docs/shadow-sampling-breakdown.md`. The next fix is a footprint-aware (anisotropic) PCF in the
  mask shader.


## 6. History: the removed Passes setting

A second row, **Shadow passes** (Default / Low), was added with the distance setting. Low skipped
cascade 0's draw lists (`027F1088`) and let cascade 1 cover `[near, far]`. It was removed after testing:

- **What it did well**: the near field lost the fine bush self-shadow (the "pop"), and a third of the
  shadow draws went away.
- **Why it could not be fixed**: with cascade 1 covering ~3400 units on a 1024 map, the near field's
  shadows sit ~2 texels (≈6.6 units) from their caster, and no uniform page of it can be bought back.
  Sampling that cascade with the near pass's 0.5 offset was tried: below ~2 texels every receiver
  samples its own texel's depth, so **the whole world darkened** (self-shadow). Rendering the two passes
  at 1.5x maps halved the displacement but cost ~50% more shadow pixels, and the result was still not
  the near pass. Only the near pass (or several times the texels) gives its detail, and that brings the
  bush self-shadow with it.
- **What was left**: nothing in code. The skip hook, the transform branches, the settings key, the menu
  row, the debug commands and the map factor are gone; an old `switchShadowPasses` key is ignored, and
  an old `switchShadowDistance=low` reads as Default.

This is also why the setting has no "Low": the useful cheap option was "less detail", and that is what
the game's own **Shadow maps** setting already does, without changing the cascade layout.

## 7. The shimmer while moving: the confirmed finding

Reported after High/Very high shipped: while Link walks or runs the sun-shadow edges buzz/shimmer,
and they are steady when only the camera turns. Several mechanisms were tried and measured
(2026-12-02); the current tree is back to the base plus the committed area-sample grid fixes, and the
remaining work is a mask-shader change.

- **The confirmed cause: the shadow lookup on a grazing receiver.** The player found the shimmer is
  on the **ground/terrain only** (rocks and walls are clean) and that **looking down is clean while a
  shallow view shimmers**. Same caster, receiver and sun; only the screen-space footprint of the
  shadow-map lookup changes. The ground at a shallow view spans many shadow texels per mask pixel
  along one axis (at Very high roughly 7-8 texels/pixel at 2940 units), and the mask's lookup is a
  2x2 hardware PCF plus two small taps -- isotropic in map-texel space -- so it undersamples the
  stretched footprint. A wall or a steep view has a compact footprint and is clean. This is the
  anisotropic minification of the shadow lookup; it cannot be fixed with the sampler's anisotropic
  setting, because the shadow map is a D16 depth-compare texture with one mip. The fix is a
  footprint-aware PCF in the mask shader (see `docs/shadow-sampling-breakdown.md`, section 5.2).
- **The cascade seam is the transition, not the near field.** At the near→middle transition the mask
  cross-fades two renderings of the same shadow with different texel sizes and normal biases
  (`mCascadeScales` 0.5 vs 2.0 texels), so the shadow changes size and its edge noise changes there.
  Very high's seam is milder because it is farther out and its middle pass is shorter/denser; that is
  why the user preferred it. It cannot explain the shimmer inside one cascade.
- **What was tried and reverted (findings kept).**
  - The mask's two comparison taps are dithered by a hash of the mask's **screen uv**
    (`passParameterSem3`, the same uv as the scene-depth gather), not the shadow map's uv. Keying it
    per pixel (`gl_FragCoord`) gave a small improvement, but it is not the main cause; that change is
    not in the tree.
  - The near cascade is the only one without a texel-snapped projection origin (the game's mode 1; the
    far cascades use its quantized mode 2). Snapping it in `configureProjection` (the engine's own
    `quantizeDown` on the render matrix's translation) and holding a normal stage's layout at
    30/1000/3425/14000 (the game's `middle` follows the camera's boom/height every step) made a build
    that was much better but not clean. Those changes are not in the tree; the finding (the
    camera-following band and the unsnapped origin are real but secondary to the grazing footprint)
    is kept.
  - Shadow maps 0.5x vs 2x changed little at Very high; at Default 0.5x is clearly worse (the far
    cascade's own resolution). The area-sample fixes (the Gaussian taps and gather rays on upscaled
    targets) are in the tree (commit "Port shadows fixes at high res") and help the 1.5x part.
- **The distance layouts now** (2026-12-02): High grows only the near pass to 1.5x the game's and
  keeps the middle/actor pass lengths; Very high grows only the near pass to 3x and keeps the other
  lengths. Section 3 has the numbers.


## Appendix: addresses and offsets (retail RPX, for debugging)

| Item | Address / offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `updateShadowSurface` (split array read) | `0x027987BC` |
| `uploadShadowEnvironment` | `0x027FB678` |
| cull cascade setup (`updateShadowView`) | `0x027C93A8` |
| `agl::shadow::configureProjection` (render cascade matrix; the near origin is unsnapped in mode 1) | `0x027C8270` |
| `ShadowContext::mCroppedProjection` (rows 0/1 col 3 = clip origin) | `+0x284` (x `+0x290`, y `+0x2A0`) |
| `hdShadowSurface_l::mCascadeCount` | `+0x254` |
| `hdShadowSurface_l::mpDistances` | `+0x264` |
| `hdShadowSurface_l::mCapacity` | `+0x2BC` |
| `hdShadowSurface_l::mpViews` (stride `0x5B4`) | `+0x2C0` |
| `hdShadowView_l::mMode` | `+0x7C` |
| `hdLayerShadow_c::mSurface` | `+0x610` |
| `hdLayerShadow_c::mResolution` | `+0x1BDC` |
| `hdShadowEnvironmentParameters_l::mDistances` | `+0x174` |
| `hdShadowEnvironmentParameters_l::mFadeParameters` | `+0x1D4` |
| `hdShadowEnvironmentParameters_l::mCascadeScales` | `+0x1E4` |
| `hdShadowEnvironmentParameters_l::mBiasParameters` | `+0x1F4` |
| `mHighMode` / `mDefaultRange` (RPX tuning block) | `0x101F89F7` / `0x101F89FC` |
| `sLayerShadowDefaultDepth` / `StageDepth` | `0x101F89A4` / `0x101F89A8` |
