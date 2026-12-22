# Stabilising the middle-pass sun shadows (research)

> **Historical document (2026-12-22).** All Shadow details modes (Continuous / Continuous+ /
> Detailed), Shadow filtering, Shadow fit and Shadow passes described here were removed; the
> current system is Default-only plus the Picture tab's Shadow maps option. See
> [shadow-system.md](shadow-system.md) for the current reference. Headers/tests such as
> `shadow_distance.h` and `shadow_fit.h` referenced below no longer exist.


> Follow-up 2026-12-22: the residual walking-speed waves were the mode-2 crop origin's quantizeDown
> lattice mismatching the port's host shadow-map scale; root cause, fixes (host-texel origin snap and the
> 12-step crop-side deadband) and verification are in section 8 below. The far-edge trace in
> [shadow-far-edge-waves.md](shadow-far-edge-waves.md) measured lower receivers at grazing angles need
> 4.21 host texels/px vs a 2.19 good-angle footprint. The first footprint filter was replaced by the v2
> overlapping-tap filter in [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) 5 B0 (and the
> original-code review there in section 8).

Status: **4 A and B implemented** (2026-12-03); the crop side's Dev row is **Off / Quantize / Tight** (the
`hold` diagnostic was removed with the other test levers, 2026-12-03) and the startup value is
**`quantize`** (`g_shadowFit` in `renderer.cpp`; `tight`, the slice's footprint held, is the denser
choice). It runs only while the Picture tab's Shadow filtering is on (any level but 0, which is its
default). The near pass is stable
after the Picture tab's
**Shadow filtering** (`docs/shadow-sampling-breakdown.md` 5 B0): the map's grid does not move while walking
(the measurement in that page's section 3: 0.0 ppm drift on cascade 0), so the widened lookup turns the
binary coverage flip into a ramp and the thin shadows stop buzzing. The **middle pass still boils in motion**
- "all the time when we move around, further from them or closer to them" - and the user's tests put it
inside cascade 1, not at a seam. This page works out why the middle (and actor) cascade is the one left,
what exactly to change, and the order to try it in. The two earlier pages are the background:
[docs/shadow-distance-plan.md](shadow-distance-plan.md) (the layouts and the setting) and
[docs/shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (the pipeline, the measurement, the
removed experiments).

## 1. What is already stable, and what is not

| Cascade | Projection mode | Per-frame **origin** | Per-frame **size** | The player sees |
|---|---|---|---|---|
| 0 (near) | mode 1 | the game's fit (measured static while walking) | the game's fit (measured static while walking) | stable after Shadow filtering |
| 1 (middle) | mode 2 | whole texels (snapped) | **held** (the tight side, section 4 A/B) | boils in motion without the hold |
| 2 (actors) | mode 2 | whole texels (snapped) | **held** (the tight side, section 4 A/B) | same, coarser; models only |

The port made cascades 1/2 use mode 2 on purpose: retail's mode 0 has no texel quantization and its
origin swims on the far maps (`stabilize_far_cascades`, `interp_fx.cpp`; retail's
`hdLayerShadow` tuning block, `mOtherMode`). Mode 2 is the game's **cropped** projection: its translation
is put on the map's texel grid by `geometry::quantizeDown`, which is why the origin does not crawl. The
port already knows the other side of that bargain: the same crop is a **square** sized by the bounds'
diameter, which "throws away ~a third of the texels" against a tight crop (the port's note added when the
near cascade was given mode 2 for an A/B and rejected as blur; that A/B lever has since been removed).

So the near pass has one bug and got it fixed (the lookup's binary flip). The middle pass has *two*: the
same lookup flip, which Shadow filtering already reduces, and a map that is **re-rasterised on a new grid
every frame**, which no filter in map texels can fix. Section 2 is that second one.

## 2. The middle pass's own piece: the crop's *size* is a per-frame camera value

### The chain (all of it in the decomp; the port recompiles the same code)

| Step | Where | What it does |
|---|---|---|
| shadow pass | `hdLayerShadow_c::drawShadowPass` `0x02736C10` | band = `calculateShadowRanges` (camera), per-cascade `mMode` = 1 for 0, 2 for 1/2 after the port's `mOtherMode` write |
| split hook | `updateShadowSurface` `0x027987BC` (`hook_027987BC`) | the port's Shadow details and 60 fps split blend write the band array |
| cascade setup | `agl::CascadeShadow::updateCascadeRanges` → `updateShadowView` `0x027C93A8` | copies the camera's view/projection into each `ShadowContext` and asks it to fill the workspace for the cascade's band |
| workspace | `aglShadowPopulateWorkspace` `0x027D85E8` | the 8 corners of the camera frustum over `[near, far]` (inverse projection, inverse view), and **`mWorkspace.mDiameter` = the largest distance between any two of them** |
| crop | `agl::shadow::configureProjection` `0x027C8270`, mode 2 & `mCropEnabled` | `radius = mDiameter / 2`; the map is cropped to a **square of side `mDiameter`** centred on the slice's projected centre; the translation is `quantizeDown`ed to the map's texels |
| lookup | `mCroppedProjection` `ctx+0x284` → `mSecondProjection` `ctx+0x2C4` → environment `mMatrices` → the mask | the mask samples the map with that matrix |

Nothing in that list looks at the *scene*. The square's side comes from the camera's frustum slice alone.

### The band it is sized from

`hdLayerShadow_c::calculateShadowRanges` (decomp `hd/hd_layer_shadow.cpp`), with the retail tuning
(`sLayerShadowTuning`, `0x101F8994`):

```
middle = clamp(2.5 * |eye - target| - 4 * heightAdjustment, 300, 1000)
far    = middle + clamp(2.5 * (middle - 30), 500, 2500)
```

with `heightAdjustment = clamp(-2 * height, -100, 900)`, `height = camera->mHeight + camera->mHeightOffset - 70`
(`hdShadowCamera_l` `+0x280` / `+0x7CC`). Cascade 0 covers `[30, middle]`, cascade 1 `[middle, far]`,
cascade 2 `[far, 14000]`. In play the port's own log shows `middle` 420 with `far` 975 on a normal camera;
the clamps give `middle` 300..1000 and `far` 975..3425 (`middle` 300 gives 975, `middle` 1000 gives 3425).
The log in section 3 prints the real values per second, which is the only way to know which branch the
camera is in.

Two sensitivities matter:

- **the boom**: `middle` moves 2.5 units per unit of `|eye - target|` (the camera's distance to its target,
  which the chase camera's smoothing and pacing change continuously while Link walks);
- **the height**: while `heightAdjustment` is in its linear range, `middle` moves **8** units per unit of
  camera height (`-4 * -2 * height`). The camera's vertical position is smoothed and follows the ground, so
  this is the more sensitive of the two. (`mHeight` may be a world height above the tuning's offset, in
  which case the adjustment saturates at -100 and only the boom matters - the log in section 3 says which.)

`far` then follows `middle` 2.5:1 up to the 2500 clamp, so the two move together.

### What the crop's size is, geometrically

The corners are the camera frustum at the cascade's near and far depth, so the farthest pair is the **far
plane's diagonal**:

```
side = 2 * far * tan(fovy / 2) * sqrt(1 + aspect^2)
```

(strictly: the largest pair in a frustum is on its far plane - the far side corners are
`2 * far * tan(fovy/2) * aspect` apart and the far diagonal is longer than that, while every cross-plane
pair is shorter because `4 f^2 >= (f + m)^2` for `f >= m`). So the side is **proportional to the far split**
and to the camera's FOV and aspect - i.e. to a value recomputed every shadow pass from a moving camera. At
16:9 the factor is ~1.9-2.9 x `far` (a 50..70 degree vertical field); the exact number is in the log line
below.

Consequences, in the order the eye sees them:

- **World per texel follows the camera.** The map covers `side x side` over `shadow_map_pixels()`
  (1024 x Shadow maps x distance factor), so a texel's world size is `side / mapWidth`. A moving camera moves
  the texel size, i.e. every texel covers a different piece of the world next frame. For a thin caster (a
  leaf, a blade of grass: one or two texels wide in a coarse cascade) its coverage is re-quantised every
  frame, which is a binary on/off change, not a fraction - the same mechanism the breakdown's B0 describes on
  the *lookup* side, but here it is the *map* that moves.
- **The origin is not the problem, but it is only whole texels while the size is constant.** Mode 2's
  `quantizeDown` puts the crop's translation on a fixed normalized grid, and the port's measurement
  (breakdown section 3) shows the origin stepping by whole texels while walking. The world step of that
  grid is `side / mapWidth`, so when the side changes the grid's phase against the world changes with it:
  the snap keeps the *number* on a grid, not the *world position*. What is left is the size, and the same
  measurement shows the cropped projection's scale drifting ~0.9-4.3e6 ppm (up to ~1.9x in a 30-pass
  window) on cascades 1/2 and 0.0 ppm on cascade 0.
- **Standing still is stable** because the band is constant, so the crop's size is constant, so the map's
  grid is constant. That is exactly the reported behaviour and it is the strongest clue: the boil is not
  the foliage's animation (freezing the sway changed nothing, breakdown section 4), it is the grid.
- **A size change is not a geometric jump.** The map is a resampling of the world, so a new size moves a
  shadow's *reconstructed* edge by at most about one texel; a *thin* feature can still flip on and off
  entirely. Therefore a resize is a one-frame re-quantisation, and the boil is the *rate* of resizes, not
  their magnitude. That is why holding the size for a stretch (section 4 A) can work even if the held size
  is a few percent coarser.
- **Why the filtering cannot finish it.** `rewrite_shadow_area` widens the lookup to a box of a fixed number
  of *map* texels. On a grid that does not move that converts the flip into a ramp (it did, on cascade 0).
  On a grid that is rescaled every frame the box's own footprint moves with the grid, so it averages the
  same moving quantisation error - it can reduce the amplitude (a flip of one texel becomes 1/9 of the box)
  but not the motion. The game's **caster depth bias** (the shadow-map polygon offset, 3/80) is in
  *normalized* depth, so its world offset follows the texel size too - a real per-cascade effect, but not
  the per-pixel bias this section is about (see [shadow-distance-plan.md](shadow-distance-plan.md) 3).

### The one thing the port already does that makes it worse

At 60 fps the port blends the split distances between two logic steps (`hook_027987BC`, `split_blend`), so
the band - and therefore the crop's size - changes on **every displayed frame**, even though the game itself
only changes it once per logic step. At 30 fps it changes once per frame while moving. Either way it is
continuous in motion; the blend is not the cause, but it is why the 60 fps mode has twice as many resizes per
second as the 30 fps one.

### The density footnote (corrects the two other docs)

`shadow-distance-plan.md` section 3 and the breakdown's pipeline page give world units per texel as
*band length / map width* (0.95 / 2.4 / 10.3 at Default). The mode-2 crop is not the band: it is the far
plane's diagonal of the slice, i.e. **2-4x the band length** at the game's layouts, and cascade 2's is sized
by its 14,000-unit far plane rather than its 10,575-unit band. The real middle-pass texel is therefore
several times the documented figure, on top of the square-vs-tight loss the port's note on the mode-2 square
describes. Read those tables as *relative* (near vs middle vs actor), and take the absolute numbers from the
new log line. This also explains why the *actor* pass looks like a blur at distance and why the middle pass
is the one that boils first.

## 3. Measure before changing anything

Two measurements, in order. Neither needs the recompiler.

**a. The band, once a second, from the existing hook.** In `hook_027987BC` (already on the Switch build) log
the game's own `cur[0..n]` before the transform and the drawn ones after, at most once a second per surface:
`[shadow-fit] band near 30.0 -> 30.0, middle 420.3 -> 433.1, far 1005.6 -> 1037.9 (+3.1%/s)`. Walk a known
stretch (Outset's beach, Windfall's square) and read how much `middle` really moves per frame in play, with
the 60 fps blend on and off (`WWHD_INTERP_SHADOW_SPLIT=0`). This answers the height-vs-boom question (8:1 or
2.5:1) with data.

**b. The crop's size and the map's texel, from a temporary hook on `0x027C8270`.** The breakdown's section 6
has the recipe and the traps (read the arguments *before* calling the original; `r3` = the `ShadowContext`,
`r5` = the mode; the decompiled body clobbers the registers). Log, per context and cascade, at most once a
second:

- `mMin/MaxDepth` (`ctx+0x120` / `ctx+0x130`, the cascade's band - the same values the camera gave),
- `mWorkspace.mDiameter` (`ctx+0x10C`), the square's side,
- `mCroppedProjection` row 0 col 0 (`ctx+0x284`) and rows 0/1 col 3 (`+0x290` / `+0x2A0`, the origin in
  texels), `mCropEnabled` (`ctx+0x5A0`), the mode (`ctx+0x7C`),
- `world/texel = side / render::shadow_map_pixels()` and the change since the previous line.

Expected: on cascade 0 (mode 1) the scale is constant while walking; on 1 and 2 (mode 2) both the side and
the scale move in proportion to the band, and the numbers reproduce the breakdown's drift. Two branches
matter if they do not:

- **The side can be constant on a normal stage**, because `middle` has clamps (300 / 1000) and the band sits
  on one of them in some views (see section 2's height term: on land the adjustment may saturate, which
  leaves `middle = 2.5 * |eye - target| + 400`, and the 1000 clamp is easy to reach). A truly constant side
  means the size cannot be the cause *there*; go to 4 D and treat 4 A as a fix for the views where it is not
  clamped.
- **A clamp edge is still a resize every frame**: a `middle` that wobbles around 1000 flaps between `1000`
  and `999.x`, and `far` follows it, so the side moves by a fraction every frame without ever leaving the
  clamp. The log's "side" and "change per second" columns show it; that is the case 4 A targets directly
  (the ladder absorbs the flap).

**c. The decisive A/B, once the hook exists.** A `hold` diagnostic that latches the side at its first value
per context and never grows it (shadows at the map's edges will clip when the band grows - that is the
signal, not a ship candidate). Walk the same stretch as (a). If the middle pass's boil goes away and the
near pass is unchanged, the size is the cause and section 4 A/B is the fix. If a residue stays, it is
lookup-side at the coarse texel size and section 4 D is next.

## 4. The fixes, in the order to try them

### A. Hold and quantise the mode-2 crop's side (recommended first)

The whole change is one value: for `mode == 2 && mCropEnabled`, replace `mWorkspace.mDiameter` with a held
value derived from the frame's own side, call the original, and restore it (the workspace's diameter is also
used for the *bounds* the cull job clips with; restoring keeps every other reader on the game's number).
It is a companion of **Shadow filtering** and only runs while that is on (any level but 0, its default):
with the game's own lookup the game's own crop stays, so a fresh install is exactly the game's picture. When
the setting goes off the state is reset, so turning it back on starts from the frame's own side.

```
need  = tight ? min(game's mDiameter, the slice's footprint side) : the game's mDiameter
peak  = max(need over the last N frames)             // N = 45 logic steps (1.5 s)
held  = ladder(peak)                                 // ceil to 1/16 octave: at most +4.4 %
if need > held: held = ladder(need)                  // never smaller than what the slice needs
```

Properties, each of which matters:

- **Never smaller than what the slice needs for the frame**, so no caster and no receiver can be clipped or
  fall outside the map. With `quantize` that is the game's own side (density unchanged); with `tight` it is
  the slice's footprint (denser, section B). The only cost is at most one ladder step (a few percent)
  coarser, and only while a peak is being held. Never widen on purpose - the removed split hold's lesson
  (breakdown 5 A 1).
- **The peak, not the instantaneous value**, because the band wobbles (section 2). A plain ladder would
  resize on every step crossing, and a plain hold of the instantaneous value would grow every frame while
  the band climbs; the peak absorbs the wobble and decays after the window.
- **The ladder, not the peak directly**, because the peak itself creeps; quantising it makes the resizes
  rare instead of one tiny resize per frame.
- **A fast jump for big changes**: if `need > held * 1.5` (a stage change, a camera cut, an event's ranges)
  jump straight to `ladder(need)`.
- **Untouched**: the splits, the fades, the seams, the cull bands, the bias, the cascade selection in the
  mask. Only the map's texel size changes. That is the difference from the removed split hold, which moved
  everything and widened the layout.

Implementation (**in the tree**, 2026-12-03):

- `tools/recomp/hooks.txt`: `027C8270` added (the mode-2 shadow crop's size), not in
  `switch_skip_hooks.txt` - this is a fix on the Switch build too. It was already in `hot_functions.txt`.
  A hooked call a handful of times per frame (two surfaces x three cascades, plus the cull job's own pass) is
  noise.
- `runtime/src/gfx/shadow_fit.h` (new): the pure part - `ShadowFitState` / `ShadowFitParams` /
  `shadow_fit_apply(state, need, logicStep, mode, params)`, `shadow_fit_ladder` and
  `shadow_fit_tight_side(corners, transform, projection, margin)`, the three values
  (`off` / `quantize` / `tight`) and their names. The shipped parameters: **45 logic steps** (1.5 s)
  window, **16 steps a doubling** (at most +4.4 %), shrink only once the peak's ladder is **12 steps**
  (41 %) below the held side (originally 2 steps / 8.3 %, raised 2026-12-21: the tight footprint varies
  ~25-30 % as the camera turns around the sun, so 2 steps churned the map every walk; see
  [section 8](#8-follow-up-2026-12-22-host-texel-origin-lattice-and-crop-side-deadband)). Tests in `runtime/tools/shadow_fit_test.cpp` + CMakeLists
  (`ctest -R shadow_fit`): never below the need (over a random walk of the band), ladder membership and
  monotonicity, the wobble inside a step, growth past the held side at once, the shrink only past the
  deadband, a big jump, a step going backwards, `windowSteps 0`, the tight side's geometry (a frustum slab,
  a rotated/scaled projection, the diagonal above the footprint, degenerate inputs), the gate, and the names.
- `runtime/src/interp_fx.cpp`: `hook_027C8270` next to the other shadow hooks. It acts only when
  `mode == 2 && mCropEnabled` (cascade 0 is mode 1, so the near pass is never touched there), writes the held side
  into `ShadowContext+0x10C` for the call and **puts the game's own value back after it**, and keeps one
  state per `ShadowContext` (TV and GamePad, three cascades each) under a lock - the paint and the cull job
  (`027C93A8`) both drive `configureProjection` and must cull to the same crop. For `tight` it first computes
  the slice's footprint side from the workspace's eight corners, the light's transform and projection
  (`shadow_fit_tight_side`, margin 1.06 for the mask's dither and normal offset) and holds that. The game's
  crop is centred on the *clipped* slice's bounds (the casters' part), so the side is taken from the
  *unclipped* footprint: a square of 0.53 x that extent around any centre inside the footprint still covers
  it (the margin argument in the header). `f_027C8270_orig` is declared **weak**: a `build/gen` translated
  before the hook links (the runtime is inert), and `hook_02736C10` says so once in the log when the fit is on.
- `runtime/src/gfx/renderer.{h,cpp}`, `gfx/deko/backend.cpp`, `gfx/switch_renderer.h`: the lever,
  **default `quantize`**, plus `shadow_fit_active()` - it only runs while the Picture tab's **Shadow
  filtering** is on (any level but 0, its default), so the shipped coupling is "filtering on, hold on";
  `off` is kept for an A/B and for a bug report; `WWHD_SHADOW_FIT=off|quantize|tight` at start.
- `runtime/src/platform/debug_switch.cpp`: `raw shadowfit [off|quantize|tight]` (live, not saved, and
  it says `inactive: Shadow filtering is off` when the gate closes), and the log
  `[shadow-fit] <context> crop side A -> B (game ..., band far ..., +x.x%)` once per change.
- `runtime/src/platform/overlay_switch.cpp`: the Dev tab's **Shadows (A/B test)** row - *Middle and actor
  shadow crop side* (Off / Quantize / Tight) - so the A/B can be flipped in the game menu on the console and
  in Eden, where the debug server's `raw` commands are not available. English, behind "Show developer
  options", not saved.
- `runtime/src/gfx/deko/surfaces.cpp`: **Detailed's map factor 3.5 -> 4.0** (the cap), so its near pass is
  0.83 units/texel against Default's 0.95 (14 % denser; 3.5x maps only kept Default's density). The formula
  stays `map = 1024 x Shadow maps x distance factor`, capped at 4x (4096 square x 3 layers, ~100 MB);
  Continuous+ is the one exception, at 4.5x (4608 square, ~127 MB) to keep Continuous's density.
- `gfx/deko/{shaders_dk.cpp,dk_shaders.h,backend.cpp,surfaces.cpp}`: `invalidate_shader_variants()`. The
  mask's translated source bakes the filtering level **and the shadow map's width** into its key
  (`rewrite_shadow_area(1 / shadow_map_pixels)`, `kTransVersion` 10), but the draw path holds `Shader*` by
  programs and register state (the memo, the recent combinations, the combos) - so a new **Shadow maps** size
  or Shadow details factor kept drawing the variant built for the old width until something else re-keyed the
  draws. Found on the console: a bigger map changed the middle pass only after toggling Shadow filtering
  off/on (which happened to re-key it). Both setters now advance `R.shaderEpoch` when the value really
  changes (the next draws re-key; the program hashes stay, so it is one frame of lookups). Deko only: the
  Vulkan build has the same pattern and no such invalidation yet.
- Docs: this page, the `debug-server.md` row, and the density footnote (section 2) in
  `shadow-distance-plan.md` section 3. No player-facing row: it ships on, like `WWHD_SHADOW_STABLE`.

What the first console pass must check: the middle pass's boil in motion (the point), that the near pass is
unchanged (mode 1, so it should be pixel-identical with `off`), the `[shadow-fit]` lines are rare (not one per
frame), the map's edges (no clipped casters), standing still (the held side cannot change while the band is
still, so the picture must be identical to `off` up to the first ladder rounding), that **Shadow filtering
off means the game's own crop** (no `[shadow-fit]` line, the Dev tab says `Inactive`), and that **changing
Shadow maps (0.5x / 1x / 2x) and Shadow details now changes the picture at once**, without touching Shadow
filtering (the variant invalidation above).

Not in yet: section 3 a's once-a-second band log (the side's own `[shadow-fit]` line is the first
measurement).

Risk that remains: a held size that is *bigger* than needed is always safe for coverage but costs density;
keep the ladder fine (1/16 octave is ~4%) so the picture does not step visibly. The tight side relies on the
mask never reading more than ~3 % of the crop outside its edge (its dither and normal offset); watch the
screen's edges for a lit or dark line.

### B. Tighten the square to the slice's light-space footprint (**in the tree**, the default)

Mode 2's square is sized from the slice's *diagonal* (the farthest corner pair), while the crop only has to
contain the slice's footprint on the light's two axes. The same hook takes the eight corners at `ctx+0xAC`
(the workspace's `mCorners`, world space), maps each through the light's transform (`ctx+0x134`) and
projection (`ctx+0x164`) - the composition `aglShadowProjectWorkspace` (`0x027D9FD4`,
`growProjectedGeometryBounds`) uses - and takes `max(extentX, extentY) * 1.06`, then holds it exactly as A
does (`WWHD_SHADOW_FIT=tight`, the default; `quantize` keeps the game's diagonal side for an A/B).

- **Why the margin:** the mask's two compares are dithered by about 1 % of the map (≈10 texels of a 1024
  map, more of a smaller one) and the lookup is moved up to 20 units along the surface normal, so receivers at
  the slice's edge read slightly outside the footprint. 3 % a side covers both.
- **Why it is safe:** the game centres its square on the bounds of the *clipped* workspace (the part of the
  slice that has casters), while this side comes from the *unclipped* footprint; a square of this side
  centred anywhere inside the footprint covers the whole footprint (side/2 = 0.53 × the extent), so the
  centre the game picks is always inside. Casters that can cast into the view keep their light-space x/y
  under the light's orthographic projection, so a tighter square cannot cut their shadows off.
- **The gain:** about a third more texels a unit of area for the middle and actor maps at no GPU cost, and
  finer texels also mean less shimmer to start with (the port's own note on the mode-2 square: it
  "throws away ~a third of the texels").
- Not done: a *rectangle* crop (the square still loses the footprint's aspect, up to 2x area for a wide
  slice). That needs the port to rewrite `mCroppedProjection`'s rows 0/1 *and* the `mSecondProjection`
  composed after it (inside `collectProjectedBounds`), so the draw and the lookup stay consistent; doable,
  but the fragile version of B.

### C. Give cascades 1/2 the mode-1 crop plus our own snap (not recommended)

Mode 1 is the tight, unsnapped crop (the near pass); retail's mode 0 (the fitted projection) is what the port
replaced with mode 2 because its origin swam. If the origin were the only reason, mode 1 plus a
`quantizeDown` of the translation would give both tightness and a still origin - but that is a correction
matrix the port writes itself, i.e. the row surgery of B's rectangle variant with less of the game's code left. A and B reach
the same place with the game's own arithmetic.

### D. Lookup side, if A and B leave a residue

The middle pass's texels are several times the near pass's in world units, so even on a still grid the
receiver crosses many texels a second, and the game's own penumbra is a *wide* sample: two compares dithered
by about 1 % of the map (≈10 texels of a 1024 map) with a screen-fixed hash. Options, cheapest first:

1. **Per-cascade filter box.** The widened lookup is a fixed texel box for all three layers; the layer index
   is already in the compare's `p.z`, so the helper can scale the box by the layer (e.g. the middle/far
   layers at 1.5-2x the taps) and give the coarse cascades a box as wide in *world* units as the near pass's.
   Cost: a dynamic loop bound would make every pixel pay the widest box; branch on the layer to keep the near
   pass at its tested size. Look change: softer middle shadows.
2. **Dither for layers 1/2.** With the box on, the game's dither (a wide, always-moving sample pair) can be
   reduced or dropped for the coarse layers. It changes the penumbra's look; A/B it, do not ship it blind.
3. **The caster bias.** The shadow-map polygon offset (3/80) is one value in normalized depth; its
   world-space reach follows the texel size, so the coarse cascade already gets a larger world bias than
   the near pass. Once the crop's size is stable it needs no change for the *shimmer*; it is the
   self-shadow difference between cascades (see [shadow-distance-plan.md](shadow-distance-plan.md) 3).
   Do not add a slope term on the base of this page - BlueWake needed one because its depth normals are
   rough, which is a different problem (breakdown 7).

### E. Fixed per-cascade extents (BlueWake's route) - why not, yet

BlueWake's port keeps three **fixed-size** regions (1,250 / 5,000 / 20,000 units, each four times the one
before), moved by whole texels, 2048x2048 maps, and culls the casters on the host so nothing off screen is
lost. Its stability comes from a size that never changes; its cost is that the density is fixed by the
region, so its far shadows are coarse by design.

Here the layout's *coverage* is the game's split chain, and cascade 2 draws **models only** (the decomp's
`drawShadowCascade`), so pinning the middle band either loses world shadows past the pinned `far` (pinned
small) or spreads the map over a larger slice (pinned large - the removed split hold, which made the picture
worse). To pin the extents and keep coverage, the port would also have to make cascade 2 draw the world
(`sLayerShadowDrawExtraCascades`, `0x101F89DC`, which the game sets for its "extra cascades" events), and
pay its draw cost for the coarsest map. That is the fallback if A+B do not get there, not the first move.

## 5. What not to repeat

- **The split hold** (30 / 1000 / 3425 / 14000): it widened the middle band and made the picture worse; a
  bigger cascade is the opposite of what thin shadows need (breakdown 5 A 1). Its failure is also the
  evidence that the densities the other pages quote are optimistic (section 2's footnote).
- **Footprint-scaled lookup kernels** (a 5-tap cross at half a footprint, a 3x3 over a whole one): on the
  near cascade the footprint is smaller than a texel, on the far ones it is many texels - neither can smooth
  both. The fixed texel box is the shape (breakdown 5 B0).
- **Freezing the foliage sway**: answered that the animation is not the cause.
- **Snapping cascade 0's origin**: it is already static (breakdown section 3); the near pass needed the
  lookup fix, which it has.
- **Reading the conclusion "the mode does not matter" from the near pass.** The near pass is mode 1 and does
  not have the per-frame size at all; it is the control, not the counter-example.

## 6. Checks and how to ship

- **Eden first** (`docs/eden-automation.md`): Outset's beach and Windfall, a thin tree or grass shadow at the
  middle distance, walking toward it and past it, with the Dev tab's rows: Picture > Shadow filtering on,
  then *Middle and actor shadow crop side* `Off` / `Quantize` / `Tight` (with Shadow filtering off the hold is
  inert by design, so the A/B needs the setting on); the `[shadow-fit]` log lines and a capture per leg. A
  second axis: Shadow maps 2x and
  `Shadow details Detailed` (its near pass should now be 14 % denser than Default's, 0.83 against 0.95
  units/texel).
- **Console**: the same walk from the Dev tab (the debug server's `raw shadowfilter` / `raw shadowfit` /
  `raw shadowdistance` set the same things there) with the GamePad's surface (it has its own contexts), the
  near/middle seam, the screen's edges (the tight side's margin), and the middle pass's detail against
  `Quantize` (the tight side's gain). Standing still must be pixel-identical between `Off` and `Tight` up to
  the ladder - if it is not, the state is leaking across surfaces or frames. With Shadow filtering off there
  must be no `[shadow-fit]` line at all and the Dev tab must say `Inactive`.
- **Continuous** (`docs/shadow-distance-plan.md` 5): Picture > Shadow details > **Continuous** (or
  **Continuous+**, the same layout over a longer band at 4.5x) - one world pass, its
  merged cascade cropped to the slice's **tight footprint** (held; docs/shadow-low-single-pass-gpu-research.md
  2 C), its map at **3.5x** Default's (3584 at Shadow maps 1x, `[dk] shadow map ... 3584x3584`), since
  it has no near pass to spend the map budget on; the near shadows get about four times Default's
  middle-pass detail, and the shadow
  *draws* drop (about a third: the `[hitch]` draws and
  the profiler's draw count, cascade 0's whole pass skipped). The near field's self-shadow is gone for a
  second reason besides density: its objects are in cascade 1, whose world-space **caster depth bias** is
  several times the near pass's (the same 3/80 in normalized depth; the reach scales with the texel), and
  the near fade moves to the near plane. Both are part of the look; the trade is the middle's coarser grain
  on near cast shadows. Everything else must be exactly as before: the
  scene's own draws, the eyes, the character materials (the Low skip is on `drawShadowCascade`, never on the
  shared draw-list routine).
- **Perf**: A is a few floats per cascade per frame (no GPU change); B reduces the map's area, so no cost;
  D is the only GPU item. No `perf_test.py` run is needed for A/B alone; a full `compare-to main` is for a
  checkpoint that includes D.
- **Player defaults**: A/B are fixes, so they ship on (behind the player's own Shadow filtering setting) with
  `WWHD_SHADOW_FIT=off` as the escape hatch (the `WWHD_SHADOW_STABLE` precedent); no new menu row unless the
  ladder's look turns out visible, in which case it becomes a Dev-tab test lever first. The fresh-install
  defaults stay as they are (this page adds no player-facing setting; Shadow filtering defaults to off, so a
  fresh install runs the game's own crop).

## 7. Open questions

- **How much of the middle boil is the size and how much the lookup?** Section 3 c answers it. A prediction
  to check while walking: if the grid phase is the cause, the boil should be strongest toward the *screen's
  edges* (a given size change shifts the grid by `ε * r` texels, `r` from the crop's centre) and calmer in
  the middle of the screen. If it is uniform, it is lookup-side at the coarse texel size.
- **`mHeight`'s meaning** (world height or height above the target): the log settles whether the 8:1
  sensitivity is live or the adjustment is saturated. If it is live, a smoothed/latched `middle` in
  `hook_027987BC` is an alternative to the fit hold - but it moves the seams, so it should be a diagnostic
  (`hold`), not the fix.
- **The actor pass's 14,000-unit square.** It is sized by its far plane, not its band, so its texels are much
  larger than its band suggests. A tighter crop (B) may sharpen actor shadows a lot; it also risks losing
  off-screen casters that reach into the band, so measure before widening the lever to cascade 2.

## Appendix: addresses and offsets used here

| Item | Address / offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `agl::CascadeShadow::updateCascadeRanges` (the port's split hook) | `0x027987BC` |
| `updateShadowView` (contexts from the band) | `0x027C93A8` |
| `aglShadowPopulateWorkspace` (`mWorkspace.mDiameter` from the slice) | `0x027D85E8` |
| `agl::shadow::configureProjection` (the crop) | `0x027C8270` |
| `aglShadowProjectWorkspace` (light-space bounds) | `0x027D9FD4` |
| `geometry::quantizeDown` | `0x027C81E8` |
| `sLayerShadowTuning` (middle/far tuning, `mFirstMode`/`mOtherMode`) | `0x101F8994` |
| `sLayerShadowDrawExtraCascades` | `0x101F89DC` |
| `ShadowContext` / `hdShadowView_l` size | `0x5B4` |
| `mWorkspace.mDiameter` | `ctx+0x10C` |
| `mWorkspace.mCorners` (8 x float3, world) | `ctx+0xAC` |
| `mTransform` (light view) / `mProjection` (light projection) | `ctx+0x134` / `ctx+0x164` |
| `mCroppedProjection` (row 0 col 0 at `+0x284`, row 0 col 3 at `+0x290`, row 1 col 3 at `+0x2A0`) | `ctx+0x284` |
| `mSecondProjection` (what the draw and the mask use) | `ctx+0x2C4` |
| `mMatrixMode` value / `mCropEnabled` | `ctx+0x7C` / `ctx+0x5A0` |
| `mMinimumDepth` / `mMaximumDepth` (the band the workspace was filled for) | `ctx+0x120` / `ctx+0x130` |
| `hdShadowCamera_l::mHeight` / `mHeightOffset` | `+0x280` / `+0x7CC` |

## 8. Follow-up 2026-12-22: host-texel origin lattice and crop-side deadband

The two fixes between the 2026-12-03 hold and the 2026-12-22 far-edge trace are recorded here (merged
from the former standalone quantization-lattice page).

### 8.1 The new observation and what it points at

The earlier work measured two things on the middle/actor cascades (cascades 1/2, mode-2 cropped projection):

- their square crop side `mWorkspace.mDiameter` changes every frame with the camera's boom/height (`scale`
  drift of up to ~1.9x a second while walking), while the near cascade's mode-1 projection is static;
- the port's fix holds the crop side (`gfx/shadow_fit.h`, hook `027C8270`) and widens the mask lookup
  (**Shadow filtering**); both are active only while Shadow filtering is on.

The new observation is that the residual "boiling" on the middle shadows is **as fast as Link's walk/run speed**:
walk very slowly and the waves move slowly; run and they speed up. It looks as if the player's position is a
seed for the shadow shape.

That is the signature of a **texel-grid phase** that changes as the camera moves through the world, not of a
moving caster or of the mask's per-pixel dither:

- the crop projection maps a square of side `width` onto the map's `N` texels;
- mode 2 snaps the crop origin with `geometry::quantizeDown` (`0x027C81E8`), whose step is
  `2 / dimensions->mWidth` in clip units (it receives `dimensions->mWidth / 2` as `subdivisions`);
- in the game's own world the map is 1024 texels and `dimensions->mWidth == 1024`, so the snap is one texel;
- the **port renders the map at a different host size** (Shadow maps 0.5x/1x/2x times the Shadow details factor),
  while **the guest's `dimensions->mWidth` stays 1024**. The snap is therefore still 1/1024 of the crop, which is
  `N_host / 1024` host texels.

If `N_host / 1024` is an integer, stepping the snapped translation moves the map window by a whole number of
host texels and the world-anchored grid keeps its phase. If it is **fractional** — the default Fast map
(`N_host = 512`, ratio 0.5), Continuous (`3584`, ratio 3.5), Continuous+ (`4608`, ratio 4.5), or any other
non-integer product — each step of the crop centre shifts the map's world grid by a fraction of a host texel
(0.5 texel for 0.5x, 3.5x and 4.5x; 0.75 for 1.75x; etc.).

The crop centre comes from the camera frustum slice's projected bounds (`ShadowBoundsCollection.cpp`,
`collectProjectedBounds` -> `configureProjection`). The camera follows Link, so its light-space centre moves
across the world at Link's speed. Every time it crosses one `width / 1024` step, the shadow map is rasterised
and sampled on a grid whose phase has shifted by that fraction of a texel. The shadow edge is re-quantised on
the new grid; the visible ripple therefore travels/scales with Link's movement, and standing still or turning
in place through a rigid frustum slice does not move the centre the same way (the old scale-only symptom was
also invariant under rotation: the diameter of a rigid frustum slice does not change while turning).

Independent corroboration already in the notes: [perf-test.md](perf-test.md) describes the player's **Shadow maps
> Fast** (`0.5x`) as `+5-7% fps ... wavier shadow edges`, and the player's demanding-scene settings in
[30fps-demanding-scene.md](30fps-demanding-scene.md) are "shadow fast on, filtering 1". At 0.5x the mismatch is
at its worst: the game snaps in **half-texel** increments. The Shadow filtering filter (`gfx/area_sample.h`,
footprint-aware since 2026-12-22) softens the binary flips but cannot keep the map's grid from moving; the crop-side hold (`shadow_fit.h`) keeps the
*size* still but does not touch the snap lattice. That is why the earlier fix "doesn't really work" in that
layout in particular.

### 8.2 The exact code chain

| Step | Where | What it does |
|---|---|---|
| guest shadow resolution | `decomp/wwhd_src/hd/hd_layer_shadow.cpp:200-202` | `layer->mResolution = 1024 x 1024` (constant; the port never changes guest memory) |
| port shadow map scale | `runtime/src/gfx/deko/surfaces.cpp` `wanted_scale` / `is_shadow_map` | allocates/renders the shadow map at `1024 * want` host pixels (512 Fast, 1024 Default, 3584 Continuous, 4096 Detailed, 4608 Continuous+, times the player scale); calls `render::set_shadow_map_pixels(pixels)` |
| viewport scaling | `runtime/src/gfx/deko/draw.cpp` target scaling | scales the guest viewport/scissor so the guest's 1024 clip space covers the `N_host` image |
| dimensions passed to crop setup | `decomp/wwhd_src/agl/ShadowBoundsCollection.cpp:24-88` (`collectProjectedBounds`) | passes `width,height` from the guest resolution (1024) into `configureProjection` as `ProjectionDimensions_l` (stack local) |
| mode-2 crop | `decomp/wwhd_src/agl/ShadowProjection.cpp:50-78, 107-109` | `radius = mDiameter/2`, `width = height = mDiameter`, `halfWidth = dimensions->mWidth * 0.5`; `translateX/Y` snapped by `geometry::quantizeDown(translate, halfWidth)` |
| snap lattice | `decomp/wwhd_src/agl/GeometryMath.cpp:16-24` (`027C81E8`) | `quantizeDown(value, subdiv)` returns `floor(value * subdiv) / subdiv` in f32; with `subdiv = halfWidth = 1024/2 = 512`, one step is `2/1024` clip = `N_host / 1024` host texels |
| port hold | `runtime/src/interp_fx.cpp` `hook_027C8270` + `gfx/shadow_fit.h` | holds `mDiameter` (crop side), changing x/y scale only; **does not change `dimensions`** |
| mask lookup | `runtime/src/gfx/deko/shaders_dk.cpp:1460-1461`, `gfx/area_sample.h` | bakes the **host** texel `1/render::shadow_map_pixels()` into the wider compare box; uses the game's `mSecondProjection` |

#### 8.2.1 Lattice table (`Shadow details` x player `Shadow maps`)

`N_host = 1024 * modeFactor * playerScale` (capped 4x, or 4.5x for Continuous+); the game's snap step is
`N_host / 1024` host texels:

| Shadow details | factor | maps 0.5x | maps 1x | maps 2x |
|---|---:|---:|---:|---:|
| Default | 1.0 | 512 (**0.5**, bad) | 1024 (1, ok) | 2048 (2, ok) |
| Continuous | 3.5 | 1792 (**1.75**, bad) | 3584 (**3.5**, bad) | 4096 (4, ok) |
| Continuous+ | 4.5 | 2304 (**2.25**, bad) | 4608 (**4.5**, bad) | 4608 (4.5, bad - cap) |
| Detailed | 4.0 | 2048 (2, ok) | 4096 (4, ok) | 4096 (4, ok) |

(Bold ratios are fractional; every fractional ratio re-phases the map grid whenever the crop centre moves.
0.5x Default is the player's "Fast" case noted as "wavier shadow edges" in `perf-test.md`; Continuous and
Continuous+ at 1x are the other large cases.)

### 8.3 Why the previous fix's other parts still make sense

- Holding `mDiameter` removes the per-frame **scale** change (the breakdown's measured drift); keep it.
- The widened lookup (`Shadow filtering`) removes the binary 2x2 PCF flip on a stable grid; keep it.
- What was missing is the **origin snap is only a whole *host* texel when the guest dimensions equal the host
  map width**. With a guest 1024 map drawn into 512/3584/4608 host pixels, the game's origin snap is a
  half/three-and-a-half/four-and-a-half host texel step. On the original console `N_host == 1024`, so the
  game's own snap was exact; the port's shadow-map scaling introduced the mismatch.

### 8.4 Other candidates checked (and why they are secondary)

These are real effects at large coordinates and remain worth a check if any residual ripple survives the fix,
but their magnitudes do not explain the waves:

1. **Sun direction recomputed from camera-relative sun positions** (`d_kankyo_3.cpp` `setLightPosHD` /
   `setSunPos`; `hd_layer_shadow.cpp` `getShadowDirection`). World coordinates reach about -180000/-200000
   (sea center values in `d_camera_bg.cpp`, island coordinates in `docs/world-objects.md`), so
   `fl(camEye + sunOffset) - camEye` loses up to one `f32` ULP of the camera coordinate. With a sun offset of
   ~80000 units, that is at most ~2e-7 rad, far below a texel on casters hundreds of units tall. It is a
   constant tiny bias, not a walking-speed re-grid.
2. **Crop depth range and normalized caster polygon offset** (`ShadowProjection.cpp` correction z row; caster
   offset `layer->mFadeDistance/mDistance` 3/80 in `hd_layer_shadow.cpp:719-722`). The crop's light-space z
   bounds follow the cascade band, which still changes with the camera's boom/height while walking; the
   normalized depth bias's world reach and D16 depth quantisation follow that depth range. This can leave a
   slower band-driven drift in shadow length/self-shadowing after the grid is stable, but it is not tied to the
   map's x/y lattice phase and does not produce the player-speed waves described above. It is the next thing to
   measure with the depth row and bias in the log if needed.
3. **Mask combined matrix / receiver world position cancellation** (`ShadowUniformUpdate.cpp`
   `mCombined = shadowMatrix * inverseView` in f32, `area_sample.h` receiver reconstruction). The cancelling
   products are on the order of tens, giving ~1e-6 UV (~0.01 texel at 4096) — not enough for a visible boil;
   BlueWake's finite-far-plane issue would be a broad mid-distance bias, not a moving ripple.
4. **Caster animation / wind sway / dither**: already ruled out by the earlier tests (freezing sway changed
   nothing; the mask dither is screen-fixed).
5. **Crop origin quantization in the *map window* only** (whole texels at 1x): at an integer host/guest ratio the
   window steps by whole host texels, so a static caster's rasterisation stays world-anchored; that is why the
   earlier grid measurement at 1x reported whole-texel steps and why the 1x fix looked plausible.

### 8.5 Fix (implemented)

`runtime/src/interp_fx.cpp` `hook_027C8270`:

- reads `ProjectionDimensions_l* dimensions = c->r[6]` (the stack copy `collectProjectedBounds` passes);
- whenever the pointer/dimensions are sane and the host map width differs from the guest dimensions (i.e. at any
  non-1x host shadow-map scale), temporarily writes `render::shadow_map_pixels()` into `dimensions->mWidth` and
  `mHeight` for the call and restores the guest values immediately after;
- `configureProjection` uses those dimensions only for `halfWidth/halfHeight` in the mode-2 `quantizeDown`
  calls (verified in `ShadowProjection.cpp` lines 41-43 and 107-109), so this changes only the snap step:
  `N_host` subdivisions of the map instead of the guest's 1024 -> **one host texel** in every mode;
- logs once per host map size when the substitution changes the dimensions:
  `[shadow-fit] map quantize 1024 x 1024 -> 512 px (host shadow map texel grid)`;
- the crop-side hold (`mDiameter` windowed peak/ladder) and the mask lookup box are unchanged.

Gate: this grid fix is **unconditional for scaled maps** (not gated on Shadow filtering), because it corrects a
map-resolution mismatch rather than changing the look. At the game's own 1024 map (`shadow_map_pixels() == 1024`)
it is a no-op (dimensions equal, no stores, no log), so a fresh install's picture is byte-for-byte unchanged.
With filtering off at a scaled map it fixes this contribution while the old width-drift boil from the unheld
crop side remains until filtering is turned on (the hold is still gated as before).

Properties:

- Fixes the fractional host ratios (0.5x Fast, 1.75x, 2.25x, 3.5x Continuous, 4.5x Continuous+) by making the
  grid world-fixed again.
- At integer ratios (Default 1x/2x, Detailed 0.5x/1x/2x) the snap becomes one host texel instead of 2/4 texels
  (finer centring; still world-fixed, max edge shift <=1 texel). The held side and mask projection still match.
- With Shadow filtering off at Default 1x the hook calls the original untouched (no `[shadow-fit]` line),
  preserving the fresh-install game picture and the A/B. At a scaled map the one `map quantize` line records the
  correction.
- `shadow_fit` Dev row `Off` with filtering on still gets the correct map-texel snap (the row controls the
  crop-side hold, not the map resolution), so the row's "game's own per-frame side" means the game's own size
  evolution on the actual map texel grid.

Limits / not done here:

- The Vulkan/Metal/GL renderers have their own shadow-map scale path (`WWHD_SHADOW_SCALE`, internal resolution);
  `render::shadow_map_pixels()` is set by the deko backend only. On those renderers this hook is a no-op until
  they also expose their actual shadow map width (fractional scales there can have the same bug, e.g. 0.5x or
  dynamic resolution).
- First console result (2026-12-21, EU, Continuous+, maps 1x, filtering 1): line
  `[shadow-fit] map quantize 1024 x 1024 -> 4608 px (host shadow map texel grid)` at line 299 of the session log;
  near shadows improved a lot, far shadows in the same pass improved only a little (section 8.5a).

### 8.5a The second console finding: the tight crop side was still being resized during play

The session log (`build/console-session.log`, copied with `wwhd_debug.py lastlog`) had **61**
`[shadow-fit] ... crop side A -> B` lines. In the Continuous+ merged cascade (`3B5A71CC`) the `game` diagonal was
constant at **10351.7** with `band far 4395.0`, yet the held side kept changing: e.g.
`10237.6 -> 10623.7`, then `9805.9 -> 10173.3` and down/up through `8933 -> 9329 -> 9742 -> 10173 -> 10623`
repeatedly (lines 480-1122). Why:

- Continuous and Continuous+ force the **tight** footprint side (`low_middle` -> `kShadowFitTight`), not the
  game's diagonal. The tight side is `max(extentX, extentY)` of the frustum slice in the light's two axes.
  Turning the camera around the sun rotates the slice in light space, so the footprint extent changes with camera
  yaw/pitch while `mDiameter` (a rigid diagonal) stays 10351.7. The log's `need` values span ~7804..10265
  (**±~30 %**) in one scene.
- `ShadowFitParams` had `shrinkSteps = 2` (8.3 % deadband) and a 1.5 s peak window. After the camera turned to a
  smaller footprint for ~1.5 s the held side shrank one ladder step; turning back grew it at once. Each change
  re-rasterises the **whole** 4608 map at a new world texel size: a 4 % side change moves texel centres by up to
  ~90 texels at the crop edge, which re-quantises every shadow edge. The crop centre follows the slice centre
  near the view/player, so the scale change is smallest near the player and largest at the map's edges / far
  shadows -- matching "near is MUCH better, far shadows in the same pass still wave".

Fix (in the tree, 2026-12-21, `runtime/src/gfx/shadow_fit.h`):

- `ShadowFitParams::shrinkSteps` **2 -> 12** (deadband factor `2^(-12/16) = 0.594`, i.e. the held side must be
  >~41 % above the peak ladder for 1.5 s before shrinking). Camera-yaw footprint variation is bounded by the
  slice's own shape: for a square-sided footprint the max bounding extent can only vary by up to sqrt(2) (29 %
  down; observed ~25 % in the log), so it never triggers the 12-step deadband. A real layout/band change still
  drops the peak below 59 % of the held side and shrinks after the window.
- `windowSteps` stays 45 (1.5 s); growth is still immediate when `need > held`, and a real band increase still
  grows at once (never below the slice's need).
- New test in `runtime/tools/shadow_fit_test.cpp` (the observed Continuous+ `7804..10265` yaw oscillation over
  5 cycles causes **0 resizes** after settling; a drop to 4000 still shrinks after the window).
- No new log line; `[shadow-fit]` crop-side lines should become rare (only initial growth or a >41 % layout
  drop), and the map should stop re-rasterising while turning/walking within a stage.
- Log evidence to compare on the next console check: 61 crop-side lines in the Continuous+ session -> only a
  handful on entering a stage (initial growth per size), none during a straight walk/turn within the stage.
  If the far-edge waves persist with **zero** crop-side lines during the walk, the remaining cause is
  receiver/sampling rather than the map grid: next check section 4's depth-row/bias and the mask lookup /
  footprint minification (section 4 items), not more hold changes.

### 8.6 Verification plan

1. **Console/Eden, player's Fast layout**: Shadow maps **Fast (0.5x)**, Shadow filtering **on** (start with Low
   or Medium), Shadow details **Default**. Walk slowly, then run, past the same trees/grass at middle distance:
   the waves should no longer speed up with Link; the `[shadow-fit] map quantize 1024 x 1024 -> 512 px` line
   must appear once at startup/after a map-size change.
2. Repeat with **Shadow details Continuous** at maps 1x (`1024 -> 3584`), and Continuous+ 1x (`-> 4608`): the
   same walk should be clean. At Default maps 1x (`1024 -> 1024`) there must be no log line and no change.
3. Turn the camera in place at Fast 0.5x: this is the strict test that the lattice phase (not Link's scripted
   movement) was the cause; the old hold-only build should show repositioning here too at 0.5x while the fixed
   build must not.
4. **Shadow filtering off**: at Default maps 1x there is no `[shadow-fit]` line and no map change (the
   fresh-install picture stays the game's). At a scaled map (e.g. Fast 0.5x) the `map quantize` line appears and
   the grid contribution is fixed even with filtering off; the unheld crop-size boil remains until filtering is
   on, as designed.
5. **No coverage change**: crop edges / seams / screen-edge casters at `quantize` and `tight`, and the actor
   cascade (2), must match the previous build up to the one-texel centring shift; map texel size/density is
   unchanged (`mDiameter` still the same held side).
6. **Perf**: this only changes `ProjectionDimensions_l` for `quantizeDown` (two stores); no GPU or draw change.
   No `perf_test.py` run is needed for this alone; a normal shadow pass check is enough.
7. If any residual ripple remains after the grid fix, instrument the **depth row** (`mCroppedProjection`
   `+0x284` rows 2) and the caster bias reach against the band (`mMaximumDepth - mMinimumDepth`), and the
   `mCombined` intermediate magnitudes; those are the secondary candidates in section 4.
8. The second session answered the crop-side check (none during play) and left the far-shadow residue.
   [shadow-far-edge-waves.md](shadow-far-edge-waves.md) tested the minification/filter-width hypothesis:
   `raw shadowfilter 5` reduced far waves only by making everything too soft and still left grazing/sideways
   residuals; adaptive 2- and 1-host-texel-spacing taps still waved (the 1-texel version also wrecked the frame
   rate) and were removed. The follow-up is now the height/camera/bump clue and the `raw shadowtrace` data
   capture, not another filter change.

### 8.7 Files

- `runtime/src/interp_fx.cpp` — `hook_027C8270`: substitute actual host map dimensions in
  `ProjectionDimensions_l` for mode-2 crop setup; one-time `[shadow-fit] map quantize` log; comments.
- `runtime/src/gfx/shadow_fit.h` — `ShadowFitParams::shrinkSteps` 2 -> 12 (the tight crop side's deadband;
  stops camera-yaw resize churn, section 8.5a); comment.
- `runtime/tools/shadow_fit_test.cpp` — yaw-oscillation hold test + >41 % drop shrink check.
- `docs/shadow-middle-pass-plan.md` — this section 8 (merged from the former standalone lattice page).
- Not edited: `decomp/` (never), `mods/ZeldaWWHDMods/` (never), existing shadow docs; this page links and
  supersedes their "middle pass still boils" open item with the grid-phase explanation.

## Appendix: section 8 addresses and offsets

| Item | Address / offset |
|---|---|
| `agl::shadow::configureProjection` (mode, r6 = `ProjectionDimensions_l*`) | `0x027C8270` |
| `geometry::quantizeDown` | `0x027C81E8` |
| `hdLayerShadow_c::drawShadowPass` (shadow resolution / ranges) | `0x02736C10` |
| `hdLayerShadow_c::mResolution` | `layer + 0x1BDC` (initialized 1024 x 1024 at `initializeLayerShadow`) |
| `ShadowContext::mCroppedProjection` / `mSecondProjection` | `ctx + 0x284` / `ctx + 0x2C4` |
| `ShadowContext::mWorkspace.mDiameter` | `ctx + 0x10C` |
| `ProjectionDimensions_l` (`mWidth`, `mHeight`) | `r6 + 0` / `r6 + 4` |
| `ShadowMap` host scale / pixel width | `runtime/src/gfx/deko/surfaces.cpp` `wanted_scale`; `render::shadow_map_pixels()` |
| `Shadow filtering` / `shadow_fit` | `gfx/renderer.{h,cpp}`, `interp_fx.cpp` `hook_027C8270`, `gfx/shadow_fit.h` |
