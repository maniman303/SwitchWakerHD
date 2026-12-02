# Shadow distance: the Picture tab setting and how the HD cascades work

Status: **implemented** (2026-12-02). The Picture tab has one shadow setting, **Shadow distance**
(Default / High / Very high), saved as `switchShadowDistance`. A separate **Shadow passes** option was
added the same day, tried on hardware and **removed again** (section 9): the cascade layout cannot give
the near pass's detail without the near pass, and the two goals conflicted. The console/emulator visual
check of the final build is still pending. Section 7 (2026-12-02) has the fix for the edges that
shimmer while the player moves: the shadow mask's Gaussian taps and gather rays assume the console's
texel grid, and deko3d now applies the same upscaled-target rewrites as the Metal and Vulkan renderers.

## 1. The setting

| Setting | Choices | What the player gets |
|---|---|---|
| **Shadow distance** | **Default** / **High** / **Very high** | Default is the game's own cascade distances (pixel-identical to today). High makes the **close and middle** passes 1.5x larger and keeps the actor pass's length. Very high makes the **close pass 3.5x** the default near span and lets the middle pass run from there to where High's middle pass ends, keeping the actor pass's length; the world's sun shadows reach 5122.5 units against Default's 3425. High renders the maps 1.5x larger; Very high asks for 3x with a matching 4x cap, so it is the heaviest shadow setting. |

It is independent of **Shadow maps** (0.5x / 1x / 2x, `switchShadowScale`), which multiplies the same
array, and it is capped separately per mode (High 2x, Very high 3x).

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

## 3. The Very high layout and what its density is

High and Very high share the world's far edge (`near + 1.5 x the whole range`, High's middle pass end);
Very high moves the split to 3.5x the default near span, so its middle pass is
`1.5 x (near + middle) - 3.5 x near` long:

| Mode | near | middle | far | depth | (map) |
|---|---:|---:|---:|---:|---:|
| Default | 30 | 1000 | 3425 | 14000 | 1024 |
| High | 30 | 1485 | 5122.5 | 15697.5 | 1536 (1.5x) |
| Very high | 30 | 3425 | 5122.5 | 15697.5 | 3584 (3.5x; 3x..4x) |

Density with the mode's own map (world units per texel):

| Mode | cascade 0 | cascade 1 | cascade 2 (actors) |
|---|---:|---:|---:|
| Default | 0.95 | 2.4 | 10.3 |
| High | 0.95 | 2.4 | 6.9 |
| Very high | 0.95 | 0.47 | 2.95 |

Pass lengths in world units (the default 30 / 1000 / 3425 / 14000 camera):

| Mode | near pass | middle pass | actor pass | total world range |
|---|---:|---:|---:|---:|
| Default | 970 | 2425 | 10575 | 3425 |
| High | 1455 | 3637.5 | 10575 | 5122.5 |
| Very high | 3395 | 1697.5 | 10575 | 5122.5 |

So Very high's near pass covers 3.5x Default's near distance at about Default's own texel density
(3395/3584 = 0.95 units/texel at Shadow maps Original, 0.83 at High, 1.10 at Fast: the map has a 3x
floor, so no Shadow maps level is left soft), its middle pass is the rest of High's range at 0.47, and
the actor pass keeps its 10575-unit length at 2.95. The fade bands **keep the game's own widths** (200 and 970 units at a normal camera) and only
move to the new positions: scaling them with the pass made the near transition ~1050 units wide, which
the first Eden run showed as a blurred shadow that no shadow-map size fixed.

The cost is the maps: three 3072x3072 D16 layers are ~57 MB at Shadow maps Original (4096x4096 x3,
~100 MB, at Shadow maps High, which Very high now allows: the 3x factor with a 4x cap, so raising the
Shadow maps setting actually sharpens it). The near and actor passes each draw 9x Default's shadow
pixels at 3x; the now-empty middle pass still clears its layer, but culling leaves its draw lists empty.
The near cascade also culls a 5092-unit radius, i.e. many more world casters than Default's 970, and its
density is 1.66 units/texel at 3x maps -- the price of putting High's whole range into one pass. The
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
  High scales the near and middle spans by 1.5 from `near` and keeps the actor span; Very high moves
  the split to 3.5x the near span and ends the middle at High's far edge (`near + 1.5 * (far - near)`),
  keeping the actor span. The fades follow the same factors. Both validate the game's values and
  return whether they wrote anything.
- `runtime/src/gfx/renderer.{h,cpp}` — `render::shadow_distance()` / `set_shadow_distance()`, default
  Default, test default `WWHD_SHADOW_DISTANCE=default|high|veryhigh`.
- `runtime/src/interp_fx.cpp` — the distance is latched at the start of `hook_02736C10`
  (`drawShadowPass`); `hook_027987BC` applies the split transform before the game's cascade update
  (`updateShadowSurface`) and keeps the transformed splits for the cull job; `hook_027FB678` applies the
  fade transform before `uploadShadowEnvironment` and **keeps** the transformed fades in the environment
  object, because the main scene and the materials upload the same object again after the shadow pass.
  (Restoring them there made High last one frame and then look like Default.)
- `runtime/src/gfx/deko/surfaces.cpp` — High renders the shadow map array at 1.5x the player's Shadow
  maps scale, Very high asks for 3x with its own 3x cap (High keeps the 2x cap); the mode is latched with the shadow scale and
  bumps the surface epoch when it changes. The log line is `[dk] shadow map ...: 1.00 -> 1.50
  (1536x1536 image)`.
- `runtime/src/gfx/deko/backend.cpp`, `runtime/src/gfx/switch_renderer.h` — the Switch forwarding.
- `runtime/src/platform/{settings_switch.h,settings_switch.cpp}` — `switchShadowDistance`, applied at
  start; absent/invalid (including an old `"low"`) is Default.
- `runtime/src/platform/overlay_switch.cpp` — the Picture tab's row under **Shadow maps**.
- `runtime/src/platform/{ui_text_switch.h,ui_text_switch.cpp}` — the label, three choices and tips in all
  six language blocks.
- `runtime/src/platform/debug_switch.cpp` — `raw shadowdistance [default|high|veryhigh]` (live, not
  saved).
- `runtime/tools/shadow_distance_test.cpp` + `CMakeLists.txt` — unit tests for the split and fade
  transforms, the degenerate/no-fade cases and the setting names (`ctest -R shadow_distance`).
- `runtime/src/gfx/deko/shaders_dk.cpp`, `runtime/src/gfx/area_sample.h`, `tools/switch/dksh_cache/translate.cpp`
  — the shadow mask's console-grid fixes on deko3d (section 7).
- `tools/recomp/hooks.txt` — `02736C10`, `027987BC`, `027FB678`; `tools/recomp/switch_skip_hooks.txt`
  keeps them on the Switch for this setting (they also serve the 60 fps interpolation blend).
- `tools/switch/perf_test.py` — records `switchShadowDistance` with the boot conditions.

## 5. How to exercise it

- Menu: Picture > **Shadow distance** > Default / High / Very high (saved as `switchShadowDistance`).
- Debug server: `raw shadowdistance default|high|veryhigh` (live, not saved).
- `settings.ini`: `switchShadowDistance=default|high|veryhigh` (absent/invalid = Default).
- Expected at a normal camera: Default `middle 1000`, `far 3425`, `depth 14000`; High `1485 / 5122.5 /
  15697.5`; Very high `3425 / 5122.5 / 15697.5`. The log prints one `[shadow-distance] <mode> split: ...` and
  one `... fade: ...` line per mode change, and `[dk] shadow map` shows the array's size.
- The far cascades use the game's **texel-quantized cropped projection** (mode 2) instead of the retail
  fit: at the first shadow pass the port finds the retail tuning block by its 18-float signature and sets
  `mOtherMode` (base + 0x4A) to 0 (`[shadow] far cascades: texel-quantized projection (tuning ........)`).
  `WWHD_SHADOW_STABLE=0` keeps the retail fit for an A/B. This is the first thing to revert if the far
  shadows lose casters or change shape.
- Watch for: casters at the new far edges (the cull job must see the same splits — Very high's cascade 1
  now culls ~3x the world area), no band at the old middle, and shadow acne on slopes. The larger maps
  keep the density, but D16 depth precision over a wider range and the 3x map's memory/GPU cost are the
  things to look at.
- **Near-cascade projection**: the port texel-snaps cascades 1/2 (the retail tuning's `mOtherMode` is
  set to 0, i.e. the game's cropped mode 2 with `geometry::quantizeDown`), but cascade 0 kept the game's
  mode 1, which has no texel snap and therefore **swims** as the camera moves. That swimming is the
  likely cause of the bush "pop" that survived the removal of the passes option and a 3x map. `raw
  shadowquant 1` (or `WWHD_SHADOW_NEAR_QUANT=1`) gives cascade 0 the same quantized, cropped projection by
  writing the surface view's `mMode` (`surface + 0x2C0`, stride `0x5B4`, `+0x7C`) to 2 before
  `updateShadowSurface`. It is **off by default**: mode 2 also crops the map to the bounds' diameter (a
  square), and on the now much wider near cascade that loses roughly a third of the texels, which reads
  as blur (seen on Eden, 2026-12-02). If the pop turns out to be this, the fix needs a quantized
  projection *without* the square crop, i.e. a shader/port-side texel snap rather than the game's mode
  (not done; see section 7 for what the shimmer turned out to be).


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

## 7. The shimmer while the player moves: the shadow mask's grid (not the cascade grid)

Reported after High/Very high shipped: while Link walks or runs the shadow edges buzz/shimmer, they look
like **moving staircases**, and they are steady when only the camera turns.

- **Not the cascade grid (looked at first, 2026-12-02; reverted).** The game does re-fit every cascade's
  projection to the casters' bounds and only quantizes the far cascades, to the console's 1024 grid, so
  the map's texel grid does slide with that fit (view modes, `agl::shadow::collectProjectedBounds`, the
  correction matrix in `configureProjection`). Snapping every cascade's correction to the map's own texel
  grid was tried and changed nothing visible: the staircases stayed ("weaker", at best), in the near and
  the far field alike. The change was taken out again; the finding is kept here so it is not re-tried.
- **The cause: the shadow mask is computed on the console's grid while the port draws it larger.** The sun
  shadow the player sees is the 960x540 screen-space mask (G of the light buffer), which the game blurs,
  shrinks to 240x135, blurs again and enlarges to 480x270; the lit materials read it from that level. Two of
  those steps assume the console's texel grid (gfx/area_sample.h):
  - the Gaussian's three bilinear taps stay **1.36 guest texels** apart: at 1.5x they land 2 pixels apart,
    the pixels between them get no weight, and the mask's 1-texel steps survive as staircases (issue #66);
  - the mask's gather rebuilds the surface normal from a 2x2 quad of the scene depth, whose texels come out
    1/1.5 guest texels apart while the view rays stay one guest texel apart: the normal leans towards the
    camera, and with it the lookup's bias, so the edge **moves** as the camera or Link does (issue #135).
- **What the port did about it.** The Metal and Vulkan renderers had both fixes; **deko3d had neither**
  (no `area_sample`, `sharp_text` or `sampler_lod_bias` in `gfx/deko/`). Since 2026-12-02 the deko3d shader
  path applies them to the same programs: `decompile()` sets `LatteDecompilerOptions::areaSampledTextures`
  for the program's units (the decompiler then declares `uf_texNScale`), the source is rewritten with
  `area_sample::rewrite` before it is hashed/queued, and `pack_uniforms` already filled those uniforms per
  draw from the sampled texture's own scale (`g_unitScale`; that path existed for `uf_fragCoordScale`).
  `tools/switch/dksh_cache/translate.cpp` (the offline DKSH cache) mirrors it, so a program's source and
  its cache key stay one. The two Gaussian taps, the sun shadow mask and the bloom extract get it; the
  optional depth-key edge blur (`render::shadow_edges`) is still Vulkan-only. `WWHD_DK_AREA_FIX=0`
  (settings.ini `[dev]`, a start-time switch) keeps deko3d's sources as they were, for an A/B or if a
  rewritten program fails to compile (the log's `pixel shader ... failed`).
- **Not done on deko3d yet:** the sharper-text gain (`gfx/sharp_text.h`, another console-grid fix of the
  same family) and the sampler LOD bias emulation (Vulkan/MoltenVK only).

## Appendix: addresses and offsets (retail RPX, for debugging)

| Item | Address / offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `updateShadowSurface` (split array read) | `0x027987BC` |
| `uploadShadowEnvironment` | `0x027FB678` |
| cull cascade setup (`updateShadowView`) | `0x027C93A8` |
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
