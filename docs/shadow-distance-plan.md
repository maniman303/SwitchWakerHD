# Shadow details (formerly Shadow distance): the Picture tab setting and how the HD cascades work

> **Historical document (2026-12-22).** All Shadow details modes (Continuous / Continuous+ /
> Detailed), Shadow filtering, Shadow fit and Shadow passes described here were removed; the
> current system is Default-only plus the Picture tab's Shadow maps option. See
> [shadow-system.md](shadow-system.md) for the current reference. Headers/tests such as
> `shadow_distance.h` and `shadow_fit.h` referenced below no longer exist.


Status: **implemented** (2026-12-02); renamed to **Shadow details** and revised 2026-12-03: the choices are
now **Default / Continuous / Continuous+ / Detailed**, the old **High** option is **removed** (a saved "high"
reads as Default), and **Low** became **Continuous** (the near pass removed, cascade 1 covers the game's near
and middle lengths; the maps were rendered at 4x, now 3.5x because the merged cascade is cropped to its tight
footprint, docs/shadow-low-single-pass-gpu-research.md 2 C). **Continuous+** (2026-12-04) is that layout with
the merged band one game near length longer, a cheaper alternative to Detailed: its map factor is 4.5x, the
value that keeps Continuous's texel density over the wider band (section 3). The near pass is 3.5x the game's
on **Detailed** (the other passes keep the game's lengths and are shifted out by what the near pass gained).
The Picture tab has one shadow setting, **Shadow details**, saved as `switchShadowDistance`. A separate
**Shadow passes** option was added the same day, tried and **removed again** (section 6); its layout was then
re-added as the current **Continuous**, originally with 4x maps (the tight crop now makes 3.5x the equivalent),
which is the fix for records. Section 7 records the
animated-caster shimmer: **unresolved**, documented with measurements. The measured split is the useful
part: cascade 0's projection is provably static while walking, while cascades 1/2 are resized every
frame. A **split hold** (a normal stage's layout pinned to 30 / 1000 / 3425 / 14000) was tried and is
**removed**: it stopped the resizing but spread the fixed map over a larger slice than the game's own
camera-following layout, and on the console the shadows got visibly worse with it. What fixes the boil is
the mask's filtered lookup, the Picture tab's **Shadow filtering** setting (0 off, the default; 1-5 the
footprint-aware anisotropic filter's taps 8/12/16/20/24 with strength 1.00/1.25/1.50/1.75/2.00; implemented
2026-12-22, see `docs/shadow-sampling-breakdown.md` 5 B0 and section 8). The
findings, everything tried and the remaining possibilities are in
[docs/shadow-sampling-breakdown.md](shadow-sampling-breakdown.md).

> Sections written before the rename keep their old names (**Low**, **High**, **Very high**) as the
> history of the research; in today's menu they are **Continuous**, removed, and **Detailed**.

## 1. The setting

| Setting | Choices | What the player gets |
|---|---|---|
| **Shadow details** | **Default** / **Continuous** / **Continuous+** / **Detailed** | Default is the game's own cascade distances (pixel-identical to today). **Continuous removes the near pass**: cascade 1 starts at the near plane and covers the near and middle lengths together (near + middle = `far`), so it is one world pass (its pass is skipped for cascade 0 - about a third fewer shadow draws); its map is rendered at **3.5x** (the 4x that the slice's tight footprint holds; the merged cascade is cropped to it and held, docs/shadow-low-single-pass-gpu-research.md 2 C), since it covers the near and middle bands at once and has no near pass to spend the budget on. **Continuous+** is Continuous with the merged band one game near length longer (it ends that far beyond the game's `far`; the actor band keeps its length and moves out), so it reaches farther in the same uniform pass; its maps are **4.5x**, the factor that keeps Continuous's texel density over the longer band. **Detailed makes the near pass 3.5x** the game's near pass and keeps the middle and actor lengths (shifted out by the extra two and a half spans; the middle/far seam at 5850); it renders the maps 4x. The player's **Shadow maps** factor multiplies that in every mode (0.5x / 1x / 2x mean the same thing); the limit is memory: 4x, 4096 square x 3 layers (~100 MB), or 4.5x for Continuous+ (4608 square, ~127 MB). |

It is independent of **Shadow maps** (0.5x / 1x / 2x, `switchShadowScale`), which **multiplies** the
mode's own factor (Continuous 3.5x, Continuous+ 4.5x, Default 1x, Detailed 4x); the limit is memory:
4x for every mode but Continuous+, whose 4.5x needs 4608 square.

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
  cascades 0 / 1 / 2 in the *band-length* convention (the real middle/actor crops are mode-2 squares
  several times the band length; see the warning in section 3). The 960x540 screen-space shadow mask
  (and its blurs) softens the result.
- **The caster depth bias** is the shadow-map polygon offset from `drawShadowPass` (line ~720):
  `resetShadowDepthBias`, `setShadowDepthBias(layer->mFadeDistance)` (3), `setShadowDepthSlope(layer->mDistance)`
  (80), `applyShadowDepthBias`, then one `drawShadowSurface` for **all cascades**, then reset. It is
  **one value for the whole surface**, applied before the cascade loop, and it is in *normalized* depth:
  its world-space reach grows with the cascade's texel (the slope part, the dominant one) and its
  light-space depth range (the constant part). The coarse cascade therefore gets several times the near
  pass's world bias from the same 3/80 - see the Low note in section 3.
- **`mCascadeScales` = (0.5, 2.0, 4.0, 2.0), `mBiasParameters`, `mDepthBias`**: per-index environment
  values whose consumer is **not verified**. `mCascadeScales` is *not* in the shadow pre-pass's uniform
  block and the captured mask reads none of it; the port's docs used to call it "the lookup's normal
  offset in texels", which was a guess. The received normal offset is the mask's own
  `20 * (1 - |N.L|)^9` world offset. Do not build on these values.

## 3. The High and Very high layouts and what their density is

High makes the near pass 1.5x the game's near pass (near fixed, so the near/middle seam is at 1485) and
keeps the game's **middle and actor pass lengths** (2425 and 10575 units at the normal layout); they are
shifted out by the extra half span, so the middle/far seam moves in to 3910. Very high makes the near
pass 3.5x the game's near pass - 3x plus a further 0.5x of it - (the near/middle seam at 3425) and keeps
the same middle/actor lengths, shifted out by the extra two and a half spans (the middle/far seam at 5850):

| Mode | near | middle | far | depth | (map) |
|---|---:|---:|---:|---:|---:|
| Low | 30 | 30 | 3425 | 14000 | 3584 (3.5x) |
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
In the code the Low transform is minimal: `shadow_distance_apply_splits` sets `s[1] = s[0]` (at the
normal camera the split array becomes `30 / 30 / 3425 / 14000`; the game's far and depth are untouched), and
`shadow_distance_apply_fade` sets the near fade's start to the near plane (`f[0] = 30`, width the
game's 200) and the far fade's start to `original far - farWidth` (width 970). Cascade 0's draws are
skipped in `hook_02737D54`; its map layer is bound but **no longer cleared every frame**: the port
drops it from the clear (one fresh clear after a mode/scale change, then skipped), which is A of
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) 2. The draw count
drops by about a third (one world pass fewer), while the merged pass's cull radius is the whole
`[near, far]` band - that is Low's cost beside the 3.5x map. The actor/far cascade (2) keeps the full
layer: B (an actor quarter map) was tried and reverted (the quarter's draw viewport and the mask's uv
corner disagree on this renderer; a big moving horizon shadow), and its saving was the smallest of A/C.
**Why Low's near field is clean** (2026-12-03 finding): in Low the near objects are drawn into
**cascade 1**, not cascade 0. That means three things at once, and only one of them is the map size:
the 4x map (density), the **near fade** moving to the near plane (`apply_fade`: `f[0] = near`, so
shadows within ~30-230 units are dimmed), and - the part nobody had named - **cascade 1's world-space
caster depth bias**. The game applies one polygon offset (3/80) for all cascades, in normalized depth;
its world reach grows with the cascade's texel and light-space depth range, so the coarse merged cascade
pushes a caster several world units along the light while the fine near pass pushes it a fraction of
one. The near pass therefore compares leaves against each other and self-shadows; the merged cascade
does not (and the fade hides what is left). Low has no near/middle seam at all (cascade 0's band is
empty), which is why it also looks uniform, with no boundary pop-in.
The fade bands **keep the
game's own widths** (200 and 970 units at a normal camera) and only move to the new positions: scaling
them with the pass made the near transition ~1050 units wide, which the first Eden run showed as a
blurred shadow that no shadow-map size fixed.

**Read the density table as relative, not absolute** (`docs/shadow-middle-pass-plan.md` section 2): it divides
the *band length* by the map width, but cascades 1/2 do not crop to their band - mode 2 crops to a square
whose side is the camera frustum slice's far-plane diagonal, i.e. 2-4x the band length at the layouts here,
and cascade 2's is sized by its 14,000-unit far plane rather than its 10,575-unit band. The middle and actor
texels are therefore several times these figures in world units, and the square loses about a third of the
texels against the tight side the port's hold can use (`shadow_fit_tight_side`, see
[shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) 4).

The cost is the maps, and the factor is per mode: Low 3.5x, Default 1x, High 1.5x, Very high 4x, times
the player's **Shadow maps** 0.5x / 1x / 2x (clamped to the 4x cap of 4096 square x 3 D16 layers,
~100 MB). At 4x the world pass draws ~16x Default's shadow pixels; Low's one world pass also culls the
whole `[near, far]` band (a ~3400-unit radius) instead of the near pass's 970, which is its other cost.
At High/Very high the near cascade culls 1455 / 3395 units and draws at 0.95 / 0.83 units/texel. The
`[dk] shadow map` line shows the size actually allocated; if the image pool refuses it, the maps stay at
the smaller size and only the distance changes.

### Continuous+ (2026-12-04): Continuous with a longer reach

At the normal 30 / 1000 / 3425 / 14000 camera, Continuous's merged world pass is 3395 units long
(the game's near and middle lengths) over the **3584** texels of its 3.5x map. Continuous+ keeps that
layout and adds one game near length (970) to the merged band: 30 / 30 / 4395 / 14970, a 4365-unit pass
(the actor band keeps its 10575 units and moves out, the world range gains the same 970). To keep
Continuous's texel density the map must grow by the band's ratio:

    3.5x * 4365 / 3395 = 4.5x  ->  4608 texels at Shadow maps 1x

That is exactly `3.5 * 9/7` (4365/3395 = 9/7). The tight crop is also sized from the slice's far plane,
which grows by 4395/3425 = 1.2832, so 4.5x over the wider slice lands within 0.2 % of Continuous's
density (4.5x is a hair finer). The cost is the memory: 4608 square x 3 D16 layers is ~127 MB against
4x's ~100 MB, so Continuous+ is its own cap (the other modes keep 4x). The near fade is Continuous's
(starts at the near plane); the far fade keeps the game's 970-unit width and moves out with the band.

### Could the middle pass be as detailed as the near pass?

The middle pass already draws the *same* geometry as the near pass (world + actors + effects) and uses
the same polygon-offset *registers* - but the offset is in normalized depth, so its **world-space reach**
is proportional to the cascade's texel and is several times the near pass's (section 2). "Detail" here
means texels *and* that world-space caster bias. A cascade's density is set by two free
variables: **the distance band it covers** and **the map size** (shared by all three layers). The bands
are contiguous (`[near, middle]`, `[middle, far]`, `[far, depth]`), so:

- **Shrinking the middle band** (moving `far` closer) is the only in-layout way to make it denser; the
  current Low removes the near/middle split entirely and gives cascade 1 the whole `[near, far]` band at
  4x maps, which is exactly that trade: coarse grain everywhere in exchange for one uniform pass.
- **Raising the map scale** gains density without losing range: 4x maps (4096x4096 x 3 layers) are where
  Very high sits (its near pass 0.83 units/texel), at ~100 MB of depth memory; beyond that is 8x
  (8192 square, ~400 MB) and more GPU time than the Switch's shadow passes can pay.
- **A fourth cascade** would let near, middle and far each keep a band *and* gain density. The engine's
  data is fixed at three: `hdShadowEnvironmentParameters_l::mMatrices[3]`, `mDistances[4]`, and the
  three-slice array (`is_shadow_map()` accepts `slices <= 3`), so that is not a setting.

## 4. Implementation

- `runtime/src/gfx/shadow_distance.h` — `render::ShadowDistance` (Default/Continuous/Continuous+/
  Detailed), name and setting parsing, and the pure transforms `shadow_distance_apply_splits` /
  `shadow_distance_apply_fade`. Only the **near pass** grows: 3.5x the game's on Detailed. The middle and
  actor passes keep the game's own lengths and are shifted out by the extra near span; the fades move to
  the same positions. **Continuous** removes the near pass instead: `middle = near`, so cascade 0's band is
  empty and cascade 1 covers `[near, far]` (the game's near + middle lengths); the far cascade, the world
  range and the fades' widths are unchanged. **Continuous+** does the same and makes the merged band one
  game near length longer (`far += near length`), shifting the actor band (and the world range) out by it.
  All validate the game's values and return whether they wrote anything. The `applied` test checks the
  exact bands: Continuous 30 / 30 / 3425 / 14000, Continuous+ 30 / 30 / 4395 / 14970.
- `runtime/src/gfx/renderer.{h,cpp}`, `gfx/switch_renderer.h`, `gfx/deko/backend.cpp` —
  `render::shadow_distance()` / `set_shadow_distance()` (default Default, test default
  `WWHD_SHADOW_DISTANCE=continuous|continuousplus|default|detailed`, old `low`/`veryhigh` accepted); `shadow_scale()` / `set_shadow_scale()` (the maps
  factor); the middle/actor crop hold `shadow_fit()` / `shadow_fit_active()` (`gfx/shadow_fit.h`, the Dev
  tab's Off / Quantize / Tight); Shadow filtering's level.
- `runtime/src/interp_fx.cpp` — the distance is latched at the start of `hook_02736C10`
  (`drawShadowPass`); `hook_027987BC` applies the split transform before the game's cascade update
  (`updateShadowSurface`), keeping the transformed splits for the cull job; `hook_027FB678` applies the
  fade transform before `uploadShadowEnvironment` and **keeps** the transformed fades in the environment
  object, because the main scene and the materials upload the same object again after the shadow pass.
  `hook_02737D54` (`drawShadowCascade`) skips cascade 0 in the **Continuous modes**: its band is empty, so
  its map is not sampled by any pixel beyond the near split (closer than that the near fade zeroes the
  shadow anyway), while its cull's front/back planes degenerate (they are skipped), so the cascade would
  otherwise draw the whole view into a map nobody reads. **The actor cascade (2)** keeps the full layer: B (a
  draw-viewport quarter + the mask's cascade-2 matrix 0.25, the layer's clear scissored to the quarter)
  was tried and reverted - on this renderer the viewport quarter and the mask's uv quarter land on
  opposite corners, so the far band showed one big moving horizon shadow; the code and its Dev/raw
  levers are gone.
  The layer's three targets are bound once for all cascades
  (`bindShadowRenderer`) and each cascade's target is bound before its draw, so skipping the cascade leaves
  a cleared, unread layer 0 and nothing else missing. `hook_027C8270` is the middle/actor crop's hold
  (`shadow_fit`, only with Shadow filtering on); the Continuous modes additionally give the merged cascade
  its tight crop unconditionally, and it does not touch cascade 0.
  **Do not skip `drawShadowList`/`027F1088` instead** (as
  the old passes experiment did): that is the engine's shared list routine, and the shadow layer's scene pass
  (pass 3) calls it too - a hook there skipped the scene's own draws (no shadows at all, and things like
  Link's eyes missing) when it was tried on 2026-12-03.
- `runtime/src/gfx/deko/surfaces.cpp` — Detailed asks 4x (the cap), so at Shadow maps 1x its near pass is 14%
  denser than Default's; Continuous asks 3.5x (the merged cascade is cropped to its tight footprint; 3.5x is
  the 4x that footprint holds); Continuous+ asks 4.5x (4608 square, ~127 MB), the factor that keeps
  Continuous's texel density over its longer band (section 3); Default 1x. The mode is latched with the
  shadow scale and bumps the surface epoch when it changes. The log line is
  `[dk] shadow map ...: 1.00 -> 1.50 (1536x1536 image)`.
- `runtime/src/platform/{settings_switch.h,settings_switch.cpp}` — `switchShadowDistance`, applied at
  start; absent/invalid is Default (old `low`/`veryhigh` read as Continuous/Detailed, old `high` as Default).
- `runtime/src/platform/overlay_switch.cpp` — the Picture tab's row under **Shadow maps** (Default,
  Continuous, Continuous+, Detailed).
- `runtime/src/platform/{ui_text_switch.h,ui_text_switch.cpp}` — the label, four choices and tips in all
  six language blocks (the tips say what each looks like and costs, with no numbers and no pass names).
- `runtime/src/platform/debug_switch.cpp` — `raw shadowdistance [default|continuous|continuousplus|detailed]`,
  `raw shadowscale [0.5|1|2]`, `raw shadowfilter [0-5]`,
  `raw shadowfit [off|quantize|tight]` (live, not saved).
- `runtime/tools/shadow_distance_test.cpp` + `CMakeLists.txt` — unit tests for the split and fade
  transforms (the near-pass factor, the kept middle/actor lengths, Continuous's collapsed near band and
  Continuous+'s longer merged band), the degenerate/no-fade cases and the setting names
  (`ctest -R shadow_distance`).
- `runtime/src/gfx/deko/shaders_dk.cpp`, `runtime/src/gfx/area_sample.h`, `tools/switch/dksh_cache/translate.cpp`
  — the shadow mask's console-grid fixes on deko3d (the committed "Port shadows fixes at high res";
  section 7).
- `tools/recomp/hooks.txt` — `02736C10`, `027987BC`, `027FB678`, `02737D54` (Continuous);
  `tools/recomp/switch_skip_hooks.txt` keeps the first three on the Switch for this setting (they also
  serve the 60 fps interpolation blend).
- `tools/switch/perf_test.py` — records `switchShadowDistance` with the boot conditions.

## 5. How to exercise it

- Menu: Picture > **Shadow details** > Default / Continuous / Continuous+ / Detailed (saved as
  `switchShadowDistance`).
- Debug server: `raw shadowdistance default|continuous|continuousplus|detailed` (live, not saved).
- `settings.ini`: `switchShadowDistance=default|continuous|continuousplus|detailed` (absent/invalid =
  Default; the old `low`/`veryhigh` read as Continuous/Detailed, the removed `high` as Default).
- Expected at a normal camera: Continuous `30 / 30 / 3425 / 14000` (cascade 0's band empty, cascade 1 = the
  game's near and middle lengths, 3395 long; the maps are 3584 at Shadow maps 1x, i.e. 3.5x); Continuous+
  `30 / 30 / 4395 / 14970` (the same band plus one game near length, 4365 long; the maps are 4608, i.e.
  4.5x); Default `middle 1000`, `far 3425`, `depth
  14000`; Detailed `3425 / 5850 / 16425`. The split follows the game's own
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
- **What was left**: nothing in code at the time. The layout was then **re-added as the current Low**
  (commit "Add low shadow distance + higher filtering") with the maps at **4x**, which is the fix for
  the 1024-map displacement that killed the first attempt: the 4x map brings the near field's grain back
  to Default's, while the merged cascade keeps the clean, seam-free near field and the cheaper single
  world pass. The `switchShadowPasses` key is still ignored (the layout is a distance choice now).

The current **Low** is therefore that layout, and it is a *look* option with a real cost: its maps are
4x and its one world pass culls the whole `[near, far]` band. The next question is whether that cost can
be brought down without losing the near field's sharpness; that is the research page
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md).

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
  with different texel sizes and different **world-space caster biases** (the same polygon-offset
  registers; the reach scales with the texel): the shadow changes size and noise there. Low has no
  near/middle seam at all (cascade 0's band is empty), which is part of why it looks uniform. The
  High/Very high pass lengths keep the middle pass's density; the seam is not the animated-caster
  shimmer.
- **The area-sample fixes** (the Gaussian taps and gather rays on upscaled targets; commit "Port
  shadows fixes at high res") remain for the 1.5x mask. The per-pixel dither rewrite was a small
  change and is not in the tree.
- **The distance layouts now** (2026-12-02): High grows only the near pass to 1.5x the game's and
  keeps the middle/actor pass lengths; Very high grows only the near pass to 3.5x and keeps the other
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
| `hdShadowEnvironmentParameters_l::mCascadeScales` | `+0x1E4` (not the mask's normal offset; consumer unverified) |
| `hdShadowEnvironmentParameters_l::mBiasParameters` | `+0x1F4` (not in the captured mask's uniform block) |
| `hdShadowEnvironmentParameters_l::mDepthBias` | `+0x204` (not in the captured mask's uniform block) |
| caster polygon offset (`mFadeDistance` / `mDistance`) | `layer+0x1B9C` / `+0x1B98` (3 / 80) |
| `hdLayerShadow_c::drawShadowCascade` | `0x02737D54` |
| `mHighMode` / `mDefaultRange` (RPX tuning block) | `0x101F89F7` / `0x101F89FC` |
| `sLayerShadowDefaultDepth` / `StageDepth` | `0x101F89A4` / `0x101F89A8` |
