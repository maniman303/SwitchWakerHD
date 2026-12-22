# Far sun-shadow edge waves: receiver footprint at grazing camera angles

> **Historical document (2026-12-22).** All Shadow details modes (Continuous / Continuous+ /
> Detailed), Shadow filtering, Shadow fit and Shadow passes described here were removed; the
> current system is Default-only plus the Picture tab's Shadow maps option. See
> [shadow-system.md](shadow-system.md) for the current reference. Headers/tests such as
> `shadow_distance.h` and `shadow_fit.h` referenced below no longer exist.


Status: **root cause supported by the 2026-12-22 trace capture; v2 overlapping-tap filter implemented,
offline-verified, and deployed (2026-12-22) — live visual/perf verification pending**. Original-code
review and v2 implementation record are in
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (sections 5 B0 and 8).
Two earlier fixes are in the tree and were checked on the console:

1. the mode-2 crop origin snaps to the **host** map texel grid (`hook_027C8270`, substituting
   `render::shadow_map_pixels()` into `ProjectionDimensions_l`), and
2. the tight crop side is held with a 12-step deadband (`runtime/src/gfx/shadow_fit.h`,
   `shrinkSteps = 12`).

They removed the walking-speed grid phase and the per-frame crop resize: `[shadow-fit]` crop-side lines
stopped during play, close shadows became much cleaner, and most near-field boil disappeared. **Far shadows in
the same Continuous+ pass still wave**, and close shadows can show a little at grazing camera/sun angles.

The 2026-12-22 trace capture (`build/shadowtrace-session.log`, section 3.3) now measures the missing variable
directly. In the player's standing camera-angle test, the cascade-1 x/y projection was stable (crop side held
at 10623.71, linear scale constant), while a receiver on the lower ground in front of the camera had a shadow-map
footprint of **4.21 host texels per 960x540 mask pixel** at camera yaw `-47.27 deg`, just outside the 4-texel
`Shadow filtering 1` lookup box. Rotating the camera left to yaw `+24.83 deg` moved the same world receiver to a
steeper, shorter view: its footprint fell to **2.19 host texels** (bounding-box requirement 4.31 -> 2.61), inside
the box, and the waves disappeared. A receiver at the player's own elevation on the same ray had a footprint of
only 2.22 -> 1.41 across the orbit, matching the player's observation that similar-height shadows do not wave.
The vertical height difference matters because it makes the ground receiver deeper from the camera (here depth
1650 vs 871 units), which scales the footprint through the filter width.

The later `raw shadowfilter 3` test confirmed the threshold at the moderate angle (section 3.5): the
8-host-texel box removes the waves there, but it makes close shadows too blurry and leaves steep/edge-on
shadows waving because their footprint is strongly **anisotropic**. Recommended fix directions (footprint-aware
anisotropic line taps first, then LOD/prefilter fallback and pass-mismatch handling) are documented in
sections 3.6-3.7. Direction A is implemented as the v2 overlapping-tap filter and recorded in
`docs/shadow-sampling-breakdown.md` sections 5 B0 and 8; it was deployed on 2026-12-22 and live console
verification is still pending.

The earlier adaptive-filter experiments still matter and are recorded below: they did **not** prove the
footprint mechanism wrong, but the implementations tried were either not wide enough for the worst views or too
expensive:

- a fixed 12-texel box (`raw shadowfilter 5`) made the far waves much less noticeable, but shadows became too
  soft everywhere and a residual remained at extreme grazing angles (where footprint can exceed 12 texels) and
  during sideways movement;
- adaptive 2-host-texel-spaced taps (up to 8 taps) restored near sharpness and held 30 fps, but the far waves
  remained in some views: they became steady while moving sideways and changed wave direction/speed with
  distance;
- adaptive 1-host-texel-spaced taps (up to 12 taps) still waved and caused severe frame-rate loss;
- **all adaptive filter changes were reverted.** The runtime keeps only the fast fixed rewrite
  (`runtime/src/gfx/area_sample.h`, `rewrite_shadow_area`) and the two earlier grid/crop fixes.

The player's observations that led to the trace:

- the artifact **does not happen when the player is at a similar height to the shadow**;
- most/all flickering shadows or casters have a **non-trivial height difference between their location and the
  player**;
- the artifact needs a certain camera angle ("like having the camera right in front of it"); moving the camera
  left by enough while making the same Link move (same direction/speed/distance) leaves the shadow in the
  viewport with no visible issue or much less;
- the visible edge has **big bumps** that make the waves: it should be smooth, and the bumps are **not**
  screen-pixel staircasing — each bump is made of many pixels and is sharp.

The diagnostic trace (`raw shadowtrace on|off|mark TEXT`, section 5) was implemented and deployed for this
capture; it records Link's 3D position/velocity/height, both camera views and angles, sun/light vectors, cascade
band/fade values, and every cascade's crop/projection state.

The earlier pages are [shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) (mode-2 crop/hold, host
texel snap and deadband in section 8),
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (original pipeline and code review,
section 8), [shadow-distance-plan.md](shadow-distance-plan.md) and
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md).

## 1. What the two console sessions established

Session 2 (`build/console-session2.log`) ran Continuous+, maps 1x, internal resolution 1.00, Shadow filtering
1. The log showed:

- `[dk] shadow map ... 218FC800: 1.00 -> 4.50 (4608x4608 image)` and
  `[shadow-fit] map quantize 1024 x 1024 -> 4608 px (host shadow map texel grid)`;
- `[shadow-continuous] merged cascade (cascade 1) crop: tight side ... of the game's square ...`;
- no `[shadow-fit]` crop-side lines after the band settled (line 469 of that log), through the 30 fps gameplay
  section.

So during play the map's origin grid and crop size were stable. That is consistent with the player's report
that near shadows became much better. It also means the remaining artifact is not explained by the original
per-frame re-grid that the grid/crop fixes removed.

## 2. What the filter-width experiments showed (and why they were rejected)

The mask is a 960x540 screen-space pass; each mask pixel rebuilds the receiver and samples the shadow map
through `sampler2DArrayShadow`. The port's fixed rewrite widens each compare to a `taps x taps` grid spaced
2 host texels apart, with hardware 2x2 compare giving a gap-free `2 * taps` host-texel box. The original
minification estimate was:

```
mask pixel angle  delta = 2 * tan(fov/2) / 540 = 0.0021383 rad
host texel size   t     = crop_side / host_map_pixels      (2.3 world units at 4608, side ~10624)
screen footprint  rho   = (r_distance * delta / t) * projection factor on the receiver
```

At far distance and grazing camera angles `rho` can exceed the 4-host-texel Low box (`Shadow filtering 1`), so
the mask undersamples the sharp 4608 map.

### 2.1 Live A/B results

All tests were in the same session/state (Continuous+, maps 1x, 4608 map, near/far and sideways passes):

| Test | Result | Verdict |
|---|---|---|
| `raw shadowfilter 5` (12-host-texel box, 36 compares) | far waves became **much less noticeable**; shadows **too soft** everywhere; residual at extreme grazing angles and sideways movement | width is a contributor, but not a complete or acceptable fix |
| adaptive 2-host-texel-spaced taps, max 8 | near sharpness restored and 30 fps held; far still waved; became stable moving sideways; wave direction/speed changed with distance | **rejected** — residual waves and unacceptable as a final look |
| adaptive 1-host-texel-spaced taps, max 12 | still waved; severe frame-rate loss | **rejected — performance was abysmal and unforgivable** |

The adaptive code was completely removed from `area_sample.h`, `shaders_dk.cpp`, `area_sample_test.cpp`, and
`renderer.cpp`. The current tree has the fixed fast box only. **Do not reintroduce** fixed wider boxes, 2-texel
comb spacing, or adaptive tap loops without a measured root cause.

### 2.2 What the failure does and does not rule out

- It does **not** rule out that the sharp host map contributes to edge aliasing. It rules out that simply
  widening the lookup box is a sufficient explanation/fix: even very wide boxes left residual waves in the
  reported worst cases, and the cost of doing it per pixel destroyed performance.
- It shows the artifact has a component that survives changing the filter width. A wide box changes the shape
  of the edge sample but not some other state that moves the edge by **many screen pixels** with a **sharp**
  transition.

## 3. The new observational clues

### 3.1 Height difference

The player reports that the waving/flickering does **not** occur when the player is at a similar height to the
shadow; flickering shadows/casters have a non-trivial height difference from the player. This is not yet
quantified (how many units, whether it is Link vs the shadow's receiving surface or the caster's height, and
whether it is relative to the camera or cascade band).

Candidate mechanics to measure, not assume:

| Mechanism | What it would predict in the trace |
|---|---|
| cascade band/range is driven by the shadow camera's height (`calculateShadowRanges` uses `hdShadowCamera_l::mHeight` + offset - 70 and the eye-target boom; bands choose cascade assignment) | a height change moves `middle/far` splits or the fade pair across the transition; the trace `S`/`B` rows show cascade band or split changes at the same time as the artifact |
| the receiver is farther in Euclidean distance when vertically far from Link/camera, moving it to another cascade/depth/fade band | `maxD/minD`, `splits`, `fade` and camera-to-shadow receiver distance change with the height difference; the trace plus scene observation identifies which cascade |
| height changes the camera pitch/angle to the receiver (the player states camera-angle changes correlate too) | camera forward/up vectors and receiver direction change together with the artifact; camera pitch/yaw from the trace should correlate better than raw height delta if this is the actual variable |
| height changes the shadow's world location relative to casters/surfaces (e.g. shadow on a surface far below a cliff, long light-space ray) | shadow geometry/caster geometry or light-space depth spread changes; this needs scene data or a map-side capture to separate from sampling |
| receiver normal-offset `20 * (1 - |N.L|)^9` and 2x2 depth-reconstructed normals are affected by the receiver's slope/height relation | normal-offset magnitude is a function of `N.L`; it can shift the lookup by up to 20 world units (~9 host texels at 4608). On a sloped/non-planar surface small normal errors could produce coherent multi-pixel shape bumps. Needs a separate mask/shader diagnostic once geometry state is logged |

### 3.2 "Big bumps, many pixels, sharp" — why the minification story alone is suspect

The prior page predicted the far map is minified: one mask pixel footprint is many map texels. In that regime a
point/box lookup aliases the high-frequency shadow map; classic minification aliasing would appear at the
**mask pixel grid** (960x540, then 1.33x to the screen, roughly 1–3 screen pixels), especially after the mask's
built-in blur chain. The player's description is different: the bumps are **large coherent features made of many
pixels and sharp**, not per-pixel staircasing.

Possible reasons a sharp multi-pixel bump could appear despite high-resolution maps:

1. **Shadow-map texel staircase at a coarser effective resolution**: if a map texel or a rasterized caster edge
   covers several screen pixels in the affected view, each texel step is a sharp multi-pixel bump. At 4608 and
   the settled Continuous+ crop, a texel is ~2.3 world units, which is smaller than a 960x540 pixel at far
   distance in screen projection — but a grazing receiver stretches the screen footprint, and the actual map
   texel projection per receiver normal needs the trace/camera/matrix data to verify. Also the actor/far cascade
   may use a much coarser world/texel or different crop.
2. **Normal-offset displacement**: the mask moves the lookup up to 20 world units along the receiver normal
   (`20 * (1 - |N.L|)^9`). If the reconstructed normal changes in coherent surface patches (e.g. from the 2x2
   depth gather on a slope, a height step, or a distant low-resolution depth buffer), the edge shifts in
   multi-pixel patches with sharp boundaries. This is a strong candidate to test if the trace shows a
   height/slope correlation.
3. **Mask chain / mask resolution**: the 960x540 mask is blurred to 240x135 and enlarged to 480x270; if a
   sharp-looking bump comes from the quarter-size level or a bilinear upscale, its characteristic size is many
   screen pixels. Need compare raw mask vs chain or shader diagnostics, not screenshots.
4. **Caster/geometry silhouette or depth-bias/self-shadow patches**: a caster's actual geometry or the
   normalized caster depth bias can produce sharp multi-pixel outline bumps; the trace's per-cascade projection
   and light data will show whether it is map-grid/band driven.
5. **Crop/grid re-rasterization**: the earlier fix removed the obvious walking-speed version, but any remaining
   band changes, cascade switches, or caster/light camera changes still need to be ruled out from the trace
   (the trace logs every crop `B` and layer `S` state, plus marks).

Do **not** collapse these into one assumption. The trace should first tell which quantities change at the
artifact's location/time. If the trace shows no crop/cascade/band change while the wave moves, the next
diagnostic is mask-side (normal offset, dither, raw mask level), not another crop hold.

### 3.3 Trace capture 2026-12-22: standing camera orbit at the failure spot

`build/shadowtrace-session.log` (9.9 MB, 3015 logic steps, ~101.9 s, 30 Hz, no `MARK` lines) contains the
player's capture. The strongest controlled interval is the standing/orbit sequence:

- Steps 4585-4810 (47.3-54.8 s): Link is stationary at
  `(-194169, 423.8, 316982.4)`, camera yaw `-47.27 deg`, pitch `-20.97 deg`,
  eye `(-193782, 735.6, 316625.1)`, `near 3`, `far 400000`, FOV 60 deg.
- Steps 4811-4845 (54.8-56.1 s): Link remains stationary while the camera orbits: yaw sweeps from `-47.27`
  through `+24.86` (step 4831-4832) and back toward `-16.0`; camera eye orbits around Link at roughly constant
  height.
- Steps 4851-4910 then show the same kind of traversal down the slope with yaw `-17`/`-38` (with Link moving);
  later intervals repeat the slope path at yaw `-2.46` (steps 5135-5234), `-7.95` (steps 5464-5500), `-65.99`
  (steps 5525-5545), and `-36.27` (steps 5650-5900).

What the projection trace shows in this interval:

- Cascade 1 (`ctx 3B5A71CC`) is mode 2, `low=1`, `w=1024 h=1024`, `mapPx=4608`, band `minD=30 maxD=4395`.
  Its crop side is **held at `used = 10623.71`** throughout the orbit; the x/y linear shadow projection scale is
  constant (`cp[0] = cp[5] = 0.00018826`, i.e. `2 / 10623.71`), and only the crop translation steps in whole
  host texels. Cascade 0 is mode 1; cascade 2 is mode 2 with `used ~35733` and its own stable matrix.
- The depth row of `mCroppedProjection` changes slightly with camera yaw (e.g. `cp[10]` `-0.0002157` at
  yaw `-47.3` vs `-0.00020496` at yaw `-2.5`), and the depth term of the uploaded `M` matrix changes with it;
  the **x/y mapping does not change**. So the map grid is not moving/rescaling in the way that caused the
  earlier walking waves.
- The sun/light itself is constant in world space over the session (`mSunPos - camera eye = (+56568, +56569,
  +33942)` units, elevation ~41 deg, horizontal sun bearing `59.04 deg`). Camera yaw relative to the sun changes
  from `-106 deg` at yaw `-47.3` to `-34 deg` at yaw `+24.8`.

Using the traced `M` (world -> shadow map UV), camera pose/FOV and the 960x540 mask pixel footprint, a fixed
world receiver on the view-center ray at lower-ground height `y=145` (279 units below Link; still in cascade 1)
has the following shadow-map footprint (`host map texels per mask pixel`; `sv` = singular values of the
2x2 Jacobian, `bneed = max(|du/dx|+|du/dy|, |dv/dx|+|dv/dy|)` = axis-aligned box width needed for the footprint):

| Step / time | Camera yaw | Depth to receiver | Footprint `sv max/min` | `bneed` | 4-texel box (Shadow filtering 1) |
|---|---:|---:|---:|---:|---|
| 4700 / 51.1 s | `-47.27` | 1650 | **4.21 / 1.02** | **4.31** | **too narrow: aliases** |
| 4815 / 54.9 s | `-37.95` | 1638 | 4.20 / 1.00 | 4.19 | too narrow |
| 4820 / 55.1 s | `-10.56` | 1462 | 3.65 / 0.82 | 3.50 | inside |
| 4825 / 55.2 s | `+21.00` | 1053 | 2.37 / 0.47 | 2.77 | inside |
| 4830 / 55.4 s | `+24.83` | 994 | **2.19 / 0.43** | **2.61** | **inside: smooth** |
| 4844 / 56.1 s | `-16.02` | 1512 | 3.83 / 0.86 | 3.51 | inside |

The same fixed receiver at **player elevation** (`y=423.75`, same ray from the `-47.27` pose) has only
`sv = 2.22/0.54`, `bneed = 2.27` at yaw `-47.27`, falling to `1.41/0.41` (`bneed 1.75`) at yaw `+24.83`; a
receiver on the slope-hugging path near Link at height `y~430` has `sv ~1.1` across all yaw phases. A receiver
slightly lower (`y=200`) is `3.82` at bad yaw -> `2.03` at good yaw; `y=145` is `4.21` -> `2.19`.
Thus the height difference linearly increases the camera-to-ground vertical/depth distance and pushes the
footprint across the fixed 4-texel box; at the player's own height the footprint stays inside the box at every
tested camera angle. The cascade-1 depth of the lower receiver is ~1650, within its `[30, 4395]` band; the
far actor cascade (starts at 4395) is not involved.

This also explains the **big sharp bumps** rather than pixel staircasing. At a footprint of ~4.2 host texels per
mask pixel, a hard depth-compare edge is sampled at ~4.2 texels/pixel; the beat between that sampling rate and
the pixel grid has a low difference frequency (~0.2 cycles/pixel), producing coherent moire-like bumps several
pixels wide rather than 1-pixel noise. As the footprint changes with distance/camera angle (4.21 -> 4.20 ->
3.65 -> ...), the beat wavelength and phase move, reading as the waves; once the footprint drops below the
4-texel filter box (~2.2 at the good angle), the PCF box band-limits the edge and the bumps disappear. The
shadow edge stays sharp because the compare is a binary hardware depth compare, not a smooth low-pass.

At the bad yaw the footprint is only slightly above 4 (`sv=4.21`, `bneed=4.31`), so `Shadow filtering 2`
(3x3 taps -> 6-texel box) or `3` (8-texel box) is predicted to remove this failure spot; `Shadow filtering 5`
(12-texel box) helped far shadows more but was too soft and still failed where the footprint exceeds 12
(extreme grazing/far views in the earlier tests). The failed adaptive experiments are consistent with either
testing views whose footprint exceeded their maximum box or the earlier kernel/tap-selection not covering the
traced footprint; they do not contradict the measured 4.21 > 4 threshold here.

### 3.4 What to verify next (cheap, same spot)

At the captured standing spot (`steps ~4700`, camera yaw ~`-47 deg`; link
`(-194169, 423.8, 316982.4)`), with Shadow details Continuous+ and Shadow maps 1x:

1. Confirm the live A/B prediction with `raw shadowfilter 1` (current) vs `2` (6-texel box) vs `3` (8-texel
   box) at the same camera pose; predicted: `1` waves, `2`/`3` smooth, `5` soft but smooth unless the receiver
   footprint is larger. `2`/`3` should cost much less than `5` and keep near sharpness closer to `1`.
2. Then test the planned fix direction: either make the filter box width/level definition resolution- or
   footprint-aware with a cheap bounded tap count (e.g. branch at footprint >4 to a small 3x3/4x4 kernel, not
   the expensive max-12 adaptive loops), or change the shadow map scale/cascade layout so far/lower receivers
   remain inside the filter box. Any change must be tested at this spot, near shadows (sharpness), and 30 fps
   performance (the earlier adaptive max-12 variant was rejected for frame rate).
3. If `shadowfilter 2`/`3` does **not** remove it at this spot, the next diagnostic is mask-side (normal-offset
   damping, dither/raw-mask level) rather than another crop/filter-width guess; the trace has already ruled out
   map grid/size changes and large normal-offset magnitudes here (flat-ground `|N.L| ~0.66` gives
   `20*(1-|N.L|)^9 ~0.0014` world units, far below a texel).

### 3.5 Follow-up test: `Shadow filtering 3` (2026-12-22)

The player tested `raw shadowfilter 3` (4x4 taps = 8-host-texel box, 16 texture calls per dithered compare)
at the captured spot:

- **It helps a lot with the moderate grazing-angle waves.** The trace's `4.21` host-texel footprint at the
  bad angle is inside an 8-texel box, so this confirms the footprint/filter-width threshold in section 3.3.
- **But it makes close shadows too blurry.** The 8-texel box is applied uniformly: close/magnified receivers
  whose footprint is `< 2` texels only need the game's 2x2 PCF, yet get an 8-texel box in world units. Near
  sharpness is lost everywhere to fix a far/grazing condition.
- **It does not fix steep-angle / edge-on shadows at all.** A square shadow viewed almost along its plane
  collapses in screen space to a few thick lines: the screen footprint along the view/surface tangent becomes
  very long while across it stays narrow (or vice versa). A fixed isotropic square box must cover the long
  axis to band-limit it, so it either undersamples (`8` is far below the long footprint in extreme cases; the
  trace's screen grid reaches 20-50 texels/pixel near the horizon/edge) or becomes a huge blur/cost if widened
  enough globally. The anisotropy ratio, not just the mean footprint, is the missing variable.

So fixed `Shadow filtering` levels are not the right control: widening a square box trades near sharpness for
far/grazing coverage and still loses at the extreme ratios. The next change should be in the mask lookup
shape, not another global box width.

### 3.6 Requirements collected from the player

1. **Keep near sharpness.** A close receiver (footprint at or below a texel / 2x2 PCF) must stay as sharp as
   the current game/Shadow filtering 1 result, not inherit a wide far filter.
2. **Far shadows may get progressively blurrier.** The player explicitly accepts blur with distance as long
   as it is gradual and does not cause popping.
3. **No steep-angle aliasing.** Edge-on shadows (square collapsing to a few perspective lines) must be
   filtered along their long footprint axis, not just a small symmetric box.
4. **Work in Continuous+** (one merged world pass, cascade 1 `[30, 4395]` in the captured layout; no
   near/middle split) and avoid bringing back a near/middle seam.
5. **No performance hammer.** The previous adaptive square loops were rejected (the 1-texel max-12 variant
   lost the frame rate; even the max-8 2-texel square variant was only a stopgap). Near/typical pixels should
   stay inexpensive.
6. **Fix Default's pass mismatch / new-shadow pop-in.** The player does not mind far shadows being blurrier,
   but sees "new" shadows pop in out of the blue when the rendering passes/details change. The fresh-install
   default (`Shadow filtering 0` = the game's own lookup) must remain unchanged; any fix belongs to the
   filtering/shadow-detail path when the player enables it (or to a separately tested default change).

### 3.7 Recommended fixes and ideas (documented, not yet implemented)

These are ordered from the recommended direction to fallbacks. Direction A is implemented as v2
(see `docs/shadow-sampling-breakdown.md` section 5 B0 and section 8); B and C are still open. Each
change must be tested at the traced bad angle, the steep edge-on-square angle, a close-shadow view, and on
30 fps performance.

#### A. Implemented (v2): footprint-aware overlapping PCF filter

Replaces the fixed `taps x taps` square box and the flawed v1 filter in `rewrite_shadow_area` /
`wwhdShadowWide` with a kernel that sizes and orients itself to the receiver pixel's actual shadow-map
footprint, using **overlapping bilinear-PCF taps spaced <= 1 host texel** (bilinear shadow PCF is a
triangle kernel of radius 1 host texel; 2-texel spacing left zero-weight gaps and was the v1 bug).

- Computes `dFdx/dFdy` of the **undithered** base shadow UV `R127i.z/w`; the 2x2 Jacobian in host map
  texels is `J = mapPixels * [[du/dx, du/dy], [dv/dx, dv/dy]]` per mask pixel. Each derivative column
  length is clamped to `taps + 1` host texels to bound silhouette spikes.
- The SVD of `J` gives footprint singular values `smax/smin` and major-axis unit vector in UV space.
- `smax <= 2`: single `texture(t, p)` (the game's own 2x2 compare; near stays sharp).
- Otherwise support width `W1 = 2 + strength * (smax - 2)` host texels (continuous at 2), fixed `taps`
  centers along the major eigenvector, spacing `d1 = clamp((W1 - 2)/(taps - 1), 0, 1)` host texels;
  overlapping radius-1 PCF triangles cover `(taps - 1) d1 + 2 = W1` texels (capped at `taps + 1`).
- `smin > 2`: `minorTaps` rows along the perpendicular eigenvector, `W2 = 2 + strength * (smin - 2)`,
  `d2 = clamp((W2 - 2)/(minorTaps - 1), 0, 1)`; at `smin = 2+` the rows collapse onto the line (no pop).
- Per-level config (`shadow_filter_config`): level 1 Low 8 taps / 2 rows / 1.00x / up to 9 texels;
  2 Medium 12 / 2 / 1.25x / 13; 3 High 16 / 2 / 1.50x / 17; 4 Very high 20 / 3 / 1.75x / 21;
  5 Extreme 24 / 3 / 2.00x / 25. At the traced 4.21 x 1.02 footprint, level 1 averages 8 taps across
  4.21 texels and level 3 across 5.315 texels (levels now visibly differ; v1 had level 3 == level 1).
  Levels 1..5 use 2x the major taps per dithered compare (8..48 texture calls total); old fixed level 3
  was 32 total, old level 5 was 72. `Shadow filtering 0` stays the game's untouched source.
- Extreme footprints beyond the per-axis support cap (major > taps+1, minor > minorTaps+1) remain the
  documented residual for LOD/prefilter (B); do not add sparse/unbounded taps.
- Applies the kernel to both 0.8/0.2 dithered compares via a helper taking the base UV as a separate
  argument. Derivative spikes are bounded by the column clamp; silhouette-crossing fallback not in v2.
- Why this also helps pass mismatch/pop-in in Default: the filter's effective blur is measured in **world
  footprint per screen pixel**, so a fine near cascade and a coarse middle/far cascade both integrate the same
  world footprint at a seam. Fixed host-texel boxes instead produce different world blur per cascade (and
  different caster-bias reach), which makes the crossfade visibly change detail. Footprint-aware filtering
  equalizes the filter contribution across passes, preserves near sharpness, and gives progressive blur with
  distance without adding a near/middle seam to Continuous+.
- Cost model to verify live: close ground uses 1 call per compare; traced bad-angle line uses `taps` calls
  per compare (8 at level 1, 16 at level 3); 2D pixels multiply by `minorTaps` (2 or 3). Offline host tests
  and uam/DKSH compilation of all five levels passed; live 30 fps and `[dk] clocks` still need measuring.

#### B. Fallback / complementary: shadow-map LOD (mip chain or prefiltered low-res copy)

If the extreme long-axis footprint exceeds a cheap line cap, prefilter the shadow map so hardware can choose
a blurrier level with a handful of taps.

- Generate mip levels for the D16 shadow array (or a downsampled/prefiltered copy) and sample with mip LOD
  driven by `max(sigmaMajor, sigmaMinor)`. Near uses mip 0 (sharp); far/steep uses coarser mips (progressively
  blurry, no per-pixel tap loop). This directly satisfies "further shadows get blurrier" and avoids seams
  because the LOD is continuous per pixel.
- Caveats: the current shadow surface is one mip (`mips <= 1` in `is_shadow_map`) and deko has no existing
  shadow-mip generation path; averaging **depth** before the compare is not the same as averaging shadow
  coverage (thin casters can fade/disappear or thickness can shift, and mip transitions can pop if not
  crossfaded). Better variants are a prefiltered **visibility/coverage** map or min/max depth mips, but that
  is a larger renderer change. The texture compare sampler currently has `maxAnisotropy` explicitly excluded
  for `compare`/depth compare (`descriptors.cpp`), so hardware anisotropic filtering on the compare sampler
  cannot be assumed - test capability before considering it.
- Treat this as the second step if the line-tap cap cannot cover extreme grazing within 30 fps, or as the
  long-term way to get smooth distance blur.

#### C. Default-mode pass mismatch and "new shadows pop in" (separate from filter width)

The trace and docs show Default has three cascades with different world/texel densities and the same
normalized caster bias whose world reach scales with texel size (`docs/shadow-distance-plan.md` 2): at a
near/middle or middle/far seam the mask crossfades renderings of different sharpness/bias. Cascade 2 also
draws **models only**, so grass/tree/wood shadows vanish beyond the fade; splits in Default can also move with
the camera. Those cause a shadow to change detail or a new/distinct shadow to appear at a pass boundary even
when each individual pass is filtered well. Recommended sequence:

1. **Footprint-aware filter first** (A): equalizes effective blur across cascades; at the seam the fine and
   coarse maps then both average the same screen footprint instead of showing mismatched sharpness. This is
   also the fix for Continuous+'s one merged pass.
2. **Normalize the world-space caster bias per cascade** (scale the game's 3/80 normalized depth offset by
   each cascade's depth range/texel so the world-space shadow length/thickness change is small across a seam);
   test at the seam and for self-shadow/acne. Do not change the game's default values unless the test shows
   the seam mismatch is reduced without regressions.
3. **Make pass coverage continuous across the fade**: ensure the same caster classes are drawn in every pass
   that overlaps a fade, or ensure a caster's shadow contribution has faded to zero before the pass that does
   not draw it (in Continuous+, cascade 2 is models-only while cascade 1 covers grass/trees/wood; foliage
   shadows must fade out before the far handoff, or cascade 2 must keep the world casters during the fade).
   This addresses shadows vanishing/appearing "out of the blue" independently of filtering; adding world
   geometry to cascade 2 costs GPU time and needs measurement.
4. **Stabilize seam motion**: Default's split distances follow the camera while the mask crossfades; avoid
   sweeping seams across a stationary scene by quantizing/holding the band with a small hysteresis/ladder
   instead of the previously removed wide split hold (the wide hold failed because it widened the whole
   layout; a small deadband near the game's values has not been tested in isolation). If the footprint filter
   is in place, the remaining pop at a seam is mostly caster coverage/bias, not filter width.
5. Keep Continuous+ as the recommended layout for uniformity: one merged world pass removes the near/middle
   seam entirely; the remaining far actor handoff needs the coverage/bias/fade treatment above. Do **not**
   re-add a near/middle cascade to Continuous+ to solve pop-in; that reintroduces the mismatch and seam.

#### D. Not recommended / already tried

- **Global fixed wider box** (`Shadow filtering 3-5`): blurs close shadows, still fails steep anisotropic
  angles, and costs quadratically; `3` is only a diagnostic/workaround at the captured spot.
- **Adaptive square grids** (previous max-8 2-texel and max-12 1-texel): wasted most taps across the short
  axis, could still undersample long axes, and the 1-texel variant destroyed the frame rate; do not re-add.
- **Lowering the whole Continuous+ map resolution** (e.g. 4608 -> 2304): halves footprint but also halves
  near sharpness, which the player explicitly wants preserved.
- **Split-layout hold** (removed earlier): widened the layout and made shadows worse; the crop grid/side
  hold and host-texel snap fixes stay.
- **Normal-offset damping here**: at the traced flat ground `|N.L| ~0.66`, the offset is ~0.0014 world
  units; it is not the cause of the multi-pixel bump. Keep it in mind only for genuinely grazing light
  surfaces (`|N.L|` near 0), not this camera-angle issue.
- **Re-adding the near/middle pass to Continuous+**: would reintroduce the seam and pass mismatch; the
  goal is one merged world pass plus a footprint-correct filter.

## 4. Earlier analysis kept for reference

### 4.1 Sampling chain and host resolution

| Stage | Code | Fact |
|---|---|---|
| guest map | `decomp/wwhd_src/hd/hd_layer_shadow.cpp:200-202` | fixed 1024x1024 guest resolution |
| host map | `runtime/src/gfx/deko/surfaces.cpp` `wanted_scale_uncached` | deko image is `1024 * objectScale * distanceFactor`; Continuous+ factor 4.5 -> 4608 (capped 3200? no: cap 4.5 for Continuous+, 4.0 otherwise) |
| viewport/scissor | `runtime/src/gfx/deko/draw.cpp` `set_viewport`, `scale_scissor` | guest 1024 clip space mapped to host image; `g_drawScale = target->scale` |
| crop origin/size | `runtime/src/interp_fx.cpp` `hook_027C8270`, `gfx/shadow_fit.h` | host-texel origin snap; tight side held with 12-step deadband when filtering is on and Continuous/+ |
| mask pass | `runtime/src/gfx/area_sample.h` | 960x540; gathers 2x2 scene depth; reconstructs receiver/normal; applies `20 * (1-|N.L|)^9`; two dithered compares weighted 0.8/0.2; port filters each compare with the footprint-aware kernel (single 2x2 compare when footprint <= 2 host texels, otherwise major-axis line taps 2 host texels apart, capped grid when minor > 2) |
| mirror sampler | `runtime/src/gfx/deko/descriptors.cpp`, `formats.cpp` | linear depth-compare sampler, D16, one mip, anisotropy not applied to compare samplers |
| mask chain | `docs/shadow-sampling-breakdown.md` | Gaussian blur in place, shrink 240x135, blur, enlarge 480x270; lit materials read that level |

### 4.2 Host texel scale at the observed layout

Using the settled Continuous+ crop side `S ~= 10624` world units and `N_host = 4608`:

```
t = S / N_host ~= 2.306 world units per host texel
```

The former fixed lookup box widths (gap-free hardware 2x2 compare + taps spaced 2 host texels; replaced on
2026-12-22 by the footprint-aware filter recorded in `docs/shadow-sampling-breakdown.md` 5 B0):

| Shadow filtering | taps/side | box host texels | box world units | equivalent guest 1024 texels |
|---:|---:|---:|---:|---:|
| 0 (game) | - | 2 | 4.61 | 0.444 |
| 1 (Low) | 2 | 4 | 9.22 | 0.889 |
| 2 | 3 | 6 | 13.83 | 1.333 |
| 3 | 4 | 8 | 18.44 | 1.778 |
| 4 | 5 | 10 | 23.05 | 2.222 |
| 5 | 6 | 12 | 27.67 | 2.667 |

The screen pixel angle is `delta = 2*tan(30 deg)/540 = 0.0021383 rad`; a flat ground at view distance `r`
and incidence factor gives `rho = (r * delta / t) * factor` host texels per mask pixel. This is why minification
was a plausible contributor at far distances/grazing angles. The failed adaptive tests show it is not the whole
mechanism or not fixable by lookup box width alone.

### 4.3 What is not area/exception scaled

- Dither/penumbra offset is in normalized shadow UV (screen-space hash); its world width does not shrink with
  map width.
- Normal offset `20*(1-|N.L|)^9` is in world units (up to 20 world units = ~8.7 host texels at 4608). This is
  large and nonlinear; it remains a serious candidate for height/slope-dependent multi-pixel bump shifts.
- Caster polygon bias `3/80` is in normalized depth; its world reach scales with the cascade texel and affects
  self-shadow/acne, not necessarily the outer edge phase.
- Scene depth is 1280x720 at internal resolution 1.00; mask is 960x540; `uf_tex0Scale = 1` so `rewrite_gather_rays`
  is a no-op at this layout.

## 5. Diagnostic trace implemented (2026-12-22)

Command: `raw shadowtrace on|off|mark TEXT` (debug server command `shadowtrace`; off by default). When off, the
hooks perform one atomic load and no guest reads; nothing changes the picture or settings. When on, rows are
written to the normal log with shape-prefix `[shadow-trace]`:

- `S` — once per active shadow-world draw pass (`hook_02736C10` / `drawShadowPass`, `info->mPass == 0`):
  - layer pointer, `mDistance`, `mFadeDistance`, cascade count, `mCascadeDistances`, `mCascadeScales`,
    `mBiasParameters`, `mDepthBias`, `mResolution`;
  - surface cascade count and `mpDistances` values;
  - environment pointer, fade parameters, range/near, width/height, fade/intensity/occlusion;
  - light: `mLightDir`, `mSunPos2`, `mSunPos`, `mMoonPos`, `hdShadowLight_l` direction/fade/intensity/blend/
    occlusion.
- `V` — the same pass:
  - Link (`play + GI(0x5B34)`, `daPy_lk_c`): identity/process id, `current.pos`, `old`, `home`, `eyePos`, `speed`,
    `speedF`, `shape_angle`/`angle`;
  - `cam` (`interp::last_camera()`) and `scam` (`play + GI(0x5AF8)`, the game camera used by the shadow layer):
    near/far/fov/aspect/eye/centre/up/bank and the shadow camera body fields at `+0x258`, `+0x264`, `+0x280`,
    `+0x7B4`, `+0x7C0`, `+0x7CC`, `+0x384`;
  - this directly includes player height vs camera height vs shadow band source fields.
- `B` — once per `configureProjection` call with real dimensions (inside `hook_027C8270`, after the original
  returns; the 1x1 default-dimension plane-refresh calls are skipped):
  - context, mode (`ctx+0x7C`), width/height passed to `configureProjection`, crop flag, low-middle flag;
  - game/needed/used crop diameter, current diameter, host map pixels, min/max depth;
  - crop origin/span (`mCropOriginX/Y`, `mCropSpanX/Y`) and the cropped projection matrix (`ctx+0x284`).
  - `027C9AFC` (collectProjectedBounds) is not in `tools/recomp/hooks.txt`, so the trace does not rely on it.
- `M` — per active shadow-world pass: each cascade's view mode and the uploaded 4×4 shadow matrix from the
  environment (`mMatrices[3][16]`), plus view pointer/capacity.
- `MARK` — `raw shadowtrace mark TEXT` records wall time, logic step/pass and the text; use it when the player
  sees the wave/bump onset or a specific view.
- `START`/`STOP` record trace boundaries.

Hooks and files changed for the trace:

- `runtime/src/shadow_trace.h`, `runtime/src/shadow_trace.cpp` (new);
- `runtime/src/interp_fx.cpp`: `hook_027C8270` calls `note_projection` after each `configureProjection`; the
  near/plane path (including mode 1 and the crop-disabled path) logs too, so mode 1 cascade 0 and mode 2
  cascades 1/2 can be compared. `hook_02736C10` calls `note_pass` after the pass (`mPass == 0`).
- `runtime/src/platform/debug_switch.cpp`: `shadowtrace` command.

**Smoke check (console, 2026-12-22):** the diagnostic build was deployed and `shadowtrace on/off` was tested in
the title/sea scene and after loading into the `sea` stage. It produced `S`, `V`, `M` and `B` rows with no
errors or crashes. In the loaded game the `B` rows showed the three contexts:
- cascade 0 (`3B5A6C18`) mode 1, `w=1024 h=1024`, `game/need=0` (the hook's fit path is only for mode 2);
- cascade 1 (`3B5A71CC`) mode 2, `w=1024 h=1024`, `low=1`, `game=4204.056 need=3495.217 used=3596.804`,
  `minD=30 maxD=1784.95`, `cropO=0.135315,0.041617`;
- cascade 2 (`3B5A7780`) mode 2, `low=0`, `game=33889.348 used=34218.762`, `minD=1784.95 maxD=14389.99`.
The `M` row showed cascade 0 `mode=1` and cascades 1/2 `mode=2`, with the live matrices. (This was only a
transport/smoke check, not the artifact capture: the scene must be the player's reported height-difference /
bumpy-shadow case.)

### How to capture on the console

1. Build/deploy the diagnostic NRO (`tools/switch/build_switch.py` + `tools/switch/wwhd_debug.py deploy`).
2. Start a log stream on the PC:
   `tools/switch/wwhd_debug.py log --save build/shadowtrace-session.log`
3. In game, open the Dev tab / run commands:
   `tools/switch/wwhd_debug.py raw shadowtrace on`
   (optionally `raw shadowtrace mark before-case`).
4. Reproduce a smooth surface whose shadow shows the big sharp bumps/waves. Record short windows around:
   - moving Link closer/farther (all axes; include standing on a ledge/height difference vs shadow);
   - moving up/down between heights where the player reports it stops/starts;
   - turning/pitching the camera while standing still;
   - moving sideways across the shadow edge;
   - a case where the player is at similar height to the shadow (expected clean control).
   Use `raw shadowtrace mark` at the exact transition/observation points; 10-20 seconds per window is enough
   (each pass produces S+V rows and each cascade a B row).
5. `tools/switch/wwhd_debug.py raw shadowtrace off`, then fetch/parse the saved log. Correlate `S`/`V`/`B`
   by step/pass.

### Analysis to run on the trace

- Compute per pass: player delta (dx/dy/dz, speed), camera yaw/pitch/roll and fov, player height relative to
  camera, shadow camera height fields, sun/light direction and elevation/azimuth.
- For each cascade context, track `used`, `cropO`, `cropS`, projection scale/translation, `splits`, fade ranges;
  quantify jumps between consecutive passes and identify which rows coincide with wave/bump changes.
- Compare the clean (same height / no flicker) and bad (height-different) intervals: which variable differs
  first and most sharply (crop side/origin, cascade split/fade, cascade assignment, camera pitch/incidence,
  normal-offset magnitude via receiver angle, or light direction)?
- If the trace shows projection/crop state is stable while the artifact persists, move to a mask-side diagnostic
  next (disable/damp the normal offset, inspect raw mask level / dither, or capture the shadow map and mask
  numeric values); do not reintroduce adaptive tap loops or change the crop hold without that evidence.

## 6. Files and references

- `runtime/src/shadow_trace.h`, `runtime/src/shadow_trace.cpp`: diagnostic trace (`S`/`V`/`M`/`B`/`MARK`).
- `runtime/src/interp_fx.cpp`: `hook_027C8270` grid shim + crop hold and `B` trace, `hook_02736C10` pass trace,
  `hook_027987BC` shadow splits.
- `runtime/src/gfx/shadow_fit.h`: `ShadowFitParams::shrinkSteps = 12`.
- `runtime/src/platform/debug_switch.cpp`: shadow debug commands (`shadowfilter`, `shadowfit`, `shadowscale`,
  `shadowdistance`, `shadowtrace`).
- `runtime/src/gfx/area_sample.h`: fixed shadow mask lookup rewrite; `runtime/src/gfx/deko/shaders_dk.cpp`
  applies it; `runtime/src/gfx/deko/surfaces.cpp` host shadow-map scale.
- `runtime/src/gfx/deko/descriptors.cpp`, `formats.cpp`: shadow compare sampler and D16 format.
- `runtime/src/gfx/deko/draw.cpp`: host viewport/scissor scaling and depth bias.
- `runtime/tools/shadow_fit_test.cpp`: crop hold/deadband tests.
- `docs/shadow-middle-pass-plan.md`: section 8 has the earlier mode-2 origin grid snap/crop-side deadband
  history and session logs.
- `docs/shadow-sampling-breakdown.md`: section 8 is the original Wii U shadow code/source review;
  section 5 B0 is the current v2 overlap filter implementation record.
- `docs/shadow-sampling-breakdown.md`: mask pipeline and prior failed experiments.
- `docs/shadow-middle-pass-plan.md`, `docs/shadow-low-single-pass-gpu-research.md`: cascade layout background.
- `build/console-session.log`, `build/console-session2.log`, `build/adaptive-session.log`: previous captures;
  `build/shadowtrace-session.log`: 2026-12-22 3015-step trace capture (the standing camera orbit is steps
  4585-4845 / 47.3-56.1 s).
- `build/mask_gl/239a8daca05e5fd9_ps.glsl`: decompiled mask shader used to inspect the lookup/normal-offset code.
