# Stabilising the middle-pass sun shadows (research)

Status: **4 A and B implemented** (2026-12-03); the `tight` side (the slice's footprint held) for the
middle/actor cascades is the denser mode this page proposes, on only while the Picture tab's Shadow
filtering is on (any level but 0, which is its default), pending a console test. **Code/doc mismatch to
resolve:** the runtime's initializer (`g_shadowFit` in `renderer.cpp`) defaults to **`quantize`**, while
this page and the `shadow_fit.h`/`renderer.h` comments say `tight`; the console test decides, and until
then the code's `quantize` is what a fresh install runs. The near pass is stable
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
diameter, which "throws away ~a third of the texels" against a tight crop (the note on
`render::shadow_near_quant()` in `gfx/renderer.h`, added when the near cascade was given mode 2 for an A/B
and rejected as blur).

So the near pass has one bug and got it fixed (the lookup's binary flip). The middle pass has *two*: the
same lookup flip, which Shadow filtering already reduces, and a map that is **re-rasterised on a new grid
every frame**, which no filter in map texels can fix. Section 2 is that second one.

## 2. The middle pass's own piece: the crop's *size* is a per-frame camera value

### The chain (all of it in the decomp; the port recompiles the same code)

| Step | Where | What it does |
|---|---|---|
| shadow pass | `hdLayerShadow_c::drawShadowPass` `0x02736C10` | band = `calculateShadowRanges` (camera), per-cascade `mMode` = 1 for 0, 2 for 1/2 after the port's `mOtherMode` write |
| split hook | `updateShadowSurface` `0x027987BC` (`hook_027987BC`) | the port's Shadow distance and 60 fps split blend write the band array |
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
several times the documented figure, on top of the square-vs-tight loss the port's `shadow_near_quant` note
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
  `shadow_fit_tight_side(corners, transform, projection, margin)`, the four values
  (`off` / `hold` / `quantize` / `tight`) and their names. The shipped parameters: **45 logic steps** (1.5 s)
  window, **16 steps a doubling** (at most +4.4 %), shrink only once the peak's ladder is **2 steps**
  (8.3 %) below the held side. Tests in `runtime/tools/shadow_fit_test.cpp` + CMakeLists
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
  **default `tight`**, plus `shadow_fit_active()` - it only runs while the Picture tab's **Shadow
  filtering** is on (any level but 0, its default), so the shipped coupling is "filtering on, hold on";
  `off` is kept for an A/B and for a bug report; `WWHD_SHADOW_FIT=off|hold|quantize|tight` at start.
- `runtime/src/platform/debug_switch.cpp`: `raw shadowfit [off|hold|quantize|tight]` (live, not saved, and
  it says `inactive: Shadow filtering is off` when the gate closes), and the log
  `[shadow-fit] <context> crop side A -> B (game ..., band far ..., +x.x%)` once per change.
- `runtime/src/platform/overlay_switch.cpp`: the Dev tab's **Shadows (A/B test)** rows - *Middle and actor
  shadow crop side* (Off / Hold / Quantize / Tight) and *Texel-quantize the near shadow cascade* (the existing
  `shadowquant` lever) - so the A/B can be flipped in the game menu on the console and in Eden, where the
  debug server's `raw` commands are not available. English, behind "Show developer options", not saved.
- `runtime/src/gfx/deko/surfaces.cpp`: **Very high's map factor 3.5 -> 4.0** (the cap), so its near pass is
  0.83 units/texel against Default's 0.95 (14 % denser; 3.5x maps only kept Default's density). The formula
  stays `map = 1024 x Shadow maps x distance factor`, capped at 4x (4096 square x 3 layers, ~100 MB).
- `gfx/deko/{shaders_dk.cpp,dk_shaders.h,backend.cpp,surfaces.cpp}`: `invalidate_shader_variants()`. The
  mask's translated source bakes the filtering level **and the shadow map's width** into its key
  (`rewrite_shadow_area(1 / shadow_map_pixels)`, `kTransVersion` 8), but the draw path holds `Shader*` by
  programs and register state (the memo, the recent combinations, the combos) - so a new **Shadow maps** size
  or Shadow distance factor kept drawing the variant built for the old width until something else re-keyed the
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
Shadow maps (0.5x / 1x / 2x) and Shadow distance now changes the picture at once**, without touching Shadow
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
  finer texels also mean less shimmer to start with (the port's own note on `shadow_near_quant`: the square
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
  second axis: *Texel-quantize the near shadow cascade* (the near pass's crop A/B), Shadow maps 2x and
  `Shadow distance Very high` (its near pass should now be 14 % denser than Default's, 0.83 against 0.95
  units/texel).
- **Console**: the same walk from the Dev tab (the debug server's `raw shadowfilter` / `raw shadowfit` /
  `raw shadowdistance` set the same things there) with the GamePad's surface (it has its own contexts), the
  near/middle seam, the screen's edges (the tight side's margin), and the middle pass's detail against
  `Quantize` (the tight side's gain). Standing still must be pixel-identical between `Off` and `Tight` up to
  the ladder - if it is not, the state is leaking across surfaces or frames. With Shadow filtering off there
  must be no `[shadow-fit]` line at all and the Dev tab must say `Inactive`.
- **Low** (`docs/shadow-distance-plan.md` 5): Picture > Shadow distance > **Low** - one world pass, its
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
