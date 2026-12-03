# Shadow distance: the Picture tab setting and how the HD cascades work

Status: **implemented** (2026-12-02); **Low** added 2026-12-03 (the near pass removed, cascade 1 covers the
game's near and middle lengths; the maps are rendered at 4x), and the pass lengths were revised the same day as
the near-pass-only layouts (High 1.5x, Very high 3.5x near pass; the other passes keep the game's lengths and are shifted\nout by what the near pass gained). The Picture tab
has one shadow setting, **Shadow distance**, saved as `switchShadowDistance`. A separate **Shadow
passes** option was added the same day, tried and **removed again** (section 6). Section 7 records the
animated-caster shimmer: **unresolved**, documented with measurements. The measured split is the useful
part: cascade 0's projection is provably static while walking, while cascades 1/2 are resized every
frame. A **split hold** (a normal stage's layout pinned to 30 / 1000 / 3425 / 14000) was tried and is
**removed**: it stopped the resizing but spread the fixed map over a larger slice than the game's own
camera-following layout, and on the console the shadows got visibly worse with it. What fixes the boil is
the mask's filtered lookup, the Picture tab's **Shadow filtering** setting (0 off, the default; 1-4 a
4-to-16-texel box, higher = smoother and slower), see section 7 / `shadow-sampling-breakdown.md` 5 B0. The
findings, everything tried and the remaining possibilities are in
[docs/shadow-sampling-breakdown.md](shadow-sampling-breakdown.md).

## 1. The setting

| Setting | Choices | What the player gets |
|---|---|---|
| **Shadow distance** | **Low** / **Default** / **High** / **Very high** | Default is the game's own cascade distances (pixel-identical to today). **Low removes the near pass**: cascade 1 starts at the near plane and covers the near and middle lengths together (near + middle = `far`), so it is one world pass (its pass is skipped for cascade 0 - about a third fewer shadow draws); its map is rendered at **4x** (the cap), since it covers the near and middle bands at once and has no near pass to spend the budget on. High makes the **near pass 1.5x** the game's near pass and keeps the **middle and actor pass lengths** (they are simply shifted out by the extra half span, so the middle/far seam moves in to 3910). Very high makes the **near pass 3.5x** the game's near pass and keeps the middle and actor lengths (shifted out by the extra two and a half spans; the middle/far seam at 5850). High renders the maps 1.5x larger, Very high 4x, and the player's **Shadow maps** factor multiplies that in every mode (0.5x / 1x / 2x mean the same thing); the only limit is memory: 4x, 4096 square x 3 layers. |

It is independent of **Shadow maps** (0.5x / 1x / 2x, `switchShadowScale`), which **multiplies** the
mode's own factor (Default 1x, High 1.5x, Very high 4x) in every mode; the only limit is memory, 4x.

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
pass 3.5x the game's near pass - 3x plus a further 0.5x of it - (the near/middle seam at 3425) and keeps
the same middle/actor lengths, shifted out by the extra two and a half spans (the middle/far seam at 5850):

| Mode | near | middle | far | depth | (map) |
|---|---:|---:|---:|---:|---:|
| Low | 30 | 30 | 3425 | 14000 | 4096 (4x) |
| Default | 30 | 1000 | 3425 | 14000 | 1024 |
| High | 30 | 1485 | 3910 | 14485 | 1536 (1.5x) |
| Very high | 30 | 3425 | 5850 | 16425 | 4096 (4x) |

Density with the mode's own map (world units per texel):

| Mode | cascade 0 | cascade 1 | cascade 2 (actors) |
|---|---:|---:|---:|
| Low | - | ~0.6 | 10.3 |
| Default | 0.95 | 2.4 | 10.3 |
| High | 0.95 | 1.58 | 6.9 |
| Very high | 0.83 | 0.59 | 2.58 |

Pass lengths in world units (the default 30 / 1000 / 3425 / 14000 camera):

| Mode | near pass | middle pass | actor pass | total world range |
|---|---:|---:|---:|---:|
| Low | 0 | 3395 | 10575 | 3425 |
| Default | 970 | 2425 | 10575 | 3425 |
| High | 1455 | 2425 | 10575 | 3910 |
| Very high | 3395 | 2425 | 10575 | 5850 |

So High's near pass stays Default's 0.95 units/texel (1455/1536), its middle pass keeps the game's
2425-unit length at 1.58 (Default's middle is 2.4), and its actor pass 10575 at 6.9; the middle/far
seam is at 3910. Very high's near pass is 3.5x Default's near pass at 3395/4096 = 0.83 units/texel,
i.e. 14% denser than Default's (the 4x map factor over a 3.5x pass: 3.5x maps would only have kept
Default's density, the user's ask was the near pass denser), its middle pass keeps 2425 at 0.59, and its
actor pass 10575 at 2.58; the middle/far seam is at 5850. Low's middle pass is 970 + 2425 = 3395 long
(the game's near and middle lengths together, so it ends at the game's `far`); its crop is sized by the
same `far` split as Default's middle pass, so at 4x maps its texel is about a quarter of that pass's (0.6).
The fade bands **keep the
game's own widths** (200 and 970 units at a normal camera) and only move to the new positions: scaling
them with the pass made the near transition ~1050 units wide, which the first Eden run showed as a
blurred shadow that no shadow-map size fixed.

**Read the density table as relative, not absolute** (`docs/shadow-middle-pass-plan.md` section 2): it divides
the *band length* by the map width, but cascades 1/2 do not crop to their band - mode 2 crops to a square
whose side is the camera frustum slice's far-plane diagonal, i.e. 2-4x the band length at the layouts here,
and cascade 2's is sized by its 14,000-unit far plane rather than its 10,575-unit band. The middle and actor
texels are therefore several times these figures in world units, and the square loses about a third of the
texels against a tight crop (the note on `render::shadow_near_quant()`).

The cost is the maps: three 3072x3072 D16 layers are ~57 MB at Shadow maps Original (4096x4096 x3,
~100 MB, the most the 4x cap allows; Very high asks 4x, so at Shadow maps Original-1x it is the full
4096). The near and actor passes draw ~16x Default's shadow pixels at 4x; the middle pass covers its
2425-unit band. The near cascade culls a ~2900-unit
radius, i.e. many more world casters than Default's 970, at 0.83 units/texel at 4x maps. The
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
- **Raising the map scale** gains density without losing range: 4x maps (4096x4096 x 3 layers) are where
  Very high sits (its near pass 0.83 units/texel), at ~100 MB of depth memory; beyond that is 8x
  (8192 square, ~400 MB) and more GPU time than the Switch's shadow passes can pay.
- **A fourth cascade** would let near, middle and far each keep a band *and* gain density. The engine's
  data is fixed at three: `hdShadowEnvironmentParameters_l::mMatrices[3]`, `mDistances[4]`, and the
  three-slice array (`is_shadow_map()` accepts `slices <= 3`), so that is not a setting.

## 4. Implementation

- `runtime/src/gfx/shadow_distance.h` — `render::ShadowDistance` (Low/Default/High/Very high), name and
  setting parsing, and the pure transforms `shadow_distance_apply_splits` / `shadow_distance_apply_fade`.
  Only the **near pass** grows: 1.5x the game's on High, 3.5x on Very high. The middle and actor passes
  keep the game's own lengths and are shifted out by the extra near span; the fades move to the same
  positions. **Low** removes the near pass instead: `middle = near`, so cascade 0's band is empty and
  cascade 1 covers `[near, far]` (the game's near + middle lengths); the far cascade, the world range and
  the fades' widths are unchanged. Both validate the game's values and return whether they wrote anything.
  The `applied` test checks the exact bands: Low 30 / 30 / 3425 / 14000.
- `runtime/src/gfx/renderer.{h,cpp}`, `gfx/switch_renderer.h`, `gfx/deko/backend.cpp` —
  `render::shadow_distance()` / `set_shadow_distance()` (default Default, test default
  `WWHD_SHADOW_DISTANCE=low|default|high|veryhigh`); the near-cascade projection test lever
  `shadow_near_quant()` (off by default); the mask's footprint filter `shadow_lod()` (see section 7).
- `runtime/src/interp_fx.cpp` — the distance is latched at the start of `hook_02736C10`
  (`drawShadowPass`); `hook_027987BC` applies the split transform before the game's cascade update
  (`updateShadowSurface`), keeping the transformed splits for the cull job; `hook_027FB678` applies the
  fade transform before `uploadShadowEnvironment` and **keeps** the transformed fades in the environment
  object, because the main scene and the materials upload the same object again after the shadow pass.
  `hook_02737D54` (`drawShadowCascade`) skips cascade 0 in **Low**: its band is empty and its map is never
  sampled, while its cull's front/back planes degenerate (they are skipped), so the cascade would otherwise
  draw the whole view into a map nobody reads. The layer's three targets are bound once for all cascades
  (`bindShadowRenderer`) and each cascade's target is bound before its draw, so skipping the cascade leaves
  a cleared, unread layer 0 and nothing else missing. **Do not skip `drawShadowList`/`027F1088` instead** (as
  the old passes experiment did): that is the engine's shared list routine, and the shadow layer's scene pass
  (pass 3) calls it too - a hook there skipped the scene's own draws (no shadows at all, and things like
  Link's eyes missing) when it was tried on 2026-12-03.
- `runtime/src/gfx/deko/surfaces.cpp` — High renders the shadow map array at 1.5x the player's Shadow
  maps scale; Very high asks 4x (the cap), so at Shadow maps 1x its near pass is 14% denser than Default's;
  Low asks 4x (the cap: its one world pass covers the near and middle bands, and there is no near pass to spend the map budget on);
  the mode is latched with the shadow scale and bumps the surface epoch when
  it changes. The log line is `[dk] shadow map ...: 1.00 -> 1.50 (1536x1536 image)`.
- `runtime/src/platform/{settings_switch.h,settings_switch.cpp}` — `switchShadowDistance`, applied at
  start; absent/invalid is Default (`low` is a real mode again).
- `runtime/src/platform/overlay_switch.cpp` — the Picture tab's row under **Shadow maps** (Low first).
- `runtime/src/platform/{ui_text_switch.h,ui_text_switch.cpp}` — the label, four choices and tips in all
  six language blocks.
- `runtime/src/platform/debug_switch.cpp` — `raw shadowdistance [low|default|high|veryhigh]`,
  `raw shadowquant [0|1]`, `raw shadowlod [0|1|2]` (live, not saved).
- `runtime/tools/shadow_distance_test.cpp` + `CMakeLists.txt` — unit tests for the split and fade
  transforms (the near-pass factors, the kept middle/actor lengths and Low's collapsed near band), the
  degenerate/no-fade cases and the setting names (`ctest -R shadow_distance`).
- `runtime/src/gfx/deko/shaders_dk.cpp`, `runtime/src/gfx/area_sample.h`, `tools/switch/dksh_cache/translate.cpp`
  — the shadow mask's console-grid fixes on deko3d (the committed "Port shadows fixes at high res";
  section 7).
- `tools/recomp/hooks.txt` — `02736C10`, `027987BC`, `027FB678`, `02737D54` (Low);
  `tools/recomp/switch_skip_hooks.txt` keeps the first three on the Switch for this setting (they also
  serve the 60 fps interpolation blend).
- `tools/switch/perf_test.py` — records `switchShadowDistance` with the boot conditions.

## 5. How to exercise it

- Menu: Picture > **Shadow distance** > Low / Default / High / Very high (saved as `switchShadowDistance`).
- Debug server: `raw shadowdistance low|default|high|veryhigh` (live, not saved).
- `settings.ini`: `switchShadowDistance=low|default|high|veryhigh` (absent/invalid = Default).
- Expected at a normal camera: Low `30 / 3425` (cascade 0's band empty, cascade 1 = the game's near and
  middle lengths, 3395 long; the maps are 2048 at Shadow maps 1x); Default `middle 1000`, `far 3425`, `depth
  14000`; High `1485 / 3910 / 14485`; Very high `3425 / 5850 / 16425`. The split follows the game's own
  `middle` (which moves a little with the camera's boom/height); the transform keeps the near-pass factor
  and the game's middle/actor lengths. The log prints one `[shadow-distance] <mode> split: ...` and one
  `... fade: ...` line per mode change, and `[dk] shadow map` shows the array's size.
- The far cascades use the game's **texel-quantized cropped projection** (mode 2) instead of the retail
  fit: at the first shadow pass the port finds the retail tuning block by its 18-float signature and sets
  `mOtherMode` (base + 0x4A) to 0 (`[shadow] far cascades: texel-quantized projection (tuning ........)`).
  `WWHD_SHADOW_STABLE=0` keeps the retail fit for an A/B. This is the first thing to revert if the far
  shadows lose casters or change shape.
- Watch for: casters at the new far edges (the cull job must see the same splits), no band at the old
  middle, and shadow acne on slopes. The maps keep the density, but D16 depth precision over the wider
  near range and the 4x map's memory/GPU cost are the things to look at.
- **The animated-caster shimmer** was the thin animated shadows in **both** the near and the middle
  cascade (section 7): the cascade grid was only one of two candidates, the other being the mask chain's
  resolution of a one-texel shadow. It is the mask, and the Picture tab's **Shadow filtering** fixes it
  (the split hold that tried the grid side is removed - it made the picture worse). The measurement
  hook and its `[shadow-grid]` lines are removed too; `docs/shadow-sampling-breakdown.md` 6 keeps the
  recipe.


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

## 7. The shimmer while moving: the animated-caster finding

Reported after High/Very high shipped: while Link walks or runs the sun-shadow edges buzz/shimmer;
standing still is stable, and inanimate shadows (rocks, walls, a static ground shadow) are stable at
every view and distance. The player's later test isolated it: the shimmering shadows are the
**animated casters** (trees, grass). Their shadows are stable when Link stands, even while the objects
sway; they start to noise when he moves.

- **Ruled out: the cascades' grid follows the camera.** Cascade 0 (near) uses the game's **mode 1**
  projection, whose origin is not texel quantized; the far cascades use mode 2, whose crop origin
  `geometry::quantizeDown` puts on the map's texel grid. A test build snapped cascade 0's origin and
  held a normal stage's band; it changed nothing visible, and the **middle cascade (already snapped by
  the game) shimmers too**, so the grid is not the cause. Removed.
- **The shape of the problem**: within one animated shadow the **far** edges boil and the
  near ones are stable, walking **toward/away** boils them while walking **across** does not,
  **close** is worse than far, and **freezing the wind sway changes nothing**. So a per-pixel
  **position** jumps as the camera moves - not the caster, the grid or the shadow's motion
  on screen. The breakdown's sections 4-6 have the shader analysis, everything that was
  tried and the leads for a next attempt.
- **The cascade seam is separate.** At the near-to-middle transition the mask cross-fades two renderings
  with different texel sizes and biases (`mCascadeScales` 0.5 vs 2.0 texels): the shadow changes size
  and noise there. The High/Very high pass lengths keep the middle pass's density; the seam is not
  the animated-caster shimmer.
- **The area-sample fixes** (the Gaussian taps and gather rays on upscaled targets; commit "Port
  shadows fixes at high res") remain for the 1.5x mask. The per-pixel dither rewrite was a small
  change and is not in the tree.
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
| `agl::shadow::configureProjection` (cascade projection) | `0x027C8270` |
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
