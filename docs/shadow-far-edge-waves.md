# Far sun-shadow edge waves: receiver footprint at grazing camera angles

> **Historical document (2026-12-22, updated 2026-12-28).** All Shadow details modes
> (Continuous/Continuous+/Detailed), Shadow filtering levels, Shadow fit/passes described
> here were removed. Current system is Default-only plus Picture **Shadow maps**; see
> [shadow-system.md](shadow-system.md). Headers/tests such as `shadow_distance.h` and
> `shadow_fit.h` referenced below no longer exist.

Status: root cause supported by 2026-12-22 console trace; v2 overlapping-tap filter
implemented/verified/deployed; live visual/perf verification pending at time of writing.
Later fixes superseded much of this: host-texel origin snap + windowed crop hold removed
walking-speed grid phase; fixed box5 + receiver center-depth/normal fix addressed remaining
static/grazing waves. This page preserves the grazing-footprint trace evidence, rejected
filter experiments and remaining fallback directions (B LOD/prefilter, C pass mismatch, C.4
simple deadband split hold).

Related: [shadow-system.md](shadow-system.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) (crop/grid/
deadband history merged there), [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md)
(original code review, filter record, open questions),
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) (removed
modes/layouts).

## 1. Two console sessions and the filter-width finding

Session 2 (`build/console-session2.log`; Continuous+, maps 1x, internal 1.00, filtering 1):
`[dk] shadow map ... 1.00 -> 4.50 (4608x4608 image)`, `[shadow-fit] map quantize 1024 x 1024
-> 4608 px (host shadow map texel grid)`; merged cascade crop side held at 10623.71 through
play (no `[shadow-fit]` crop-side lines after band settled). Near shadows much better, but
far shadows in same pass still waved and close shadows could show a little at grazing
camera/sun angles.

### 1.1 Player observations leading to trace

- Artifact does not happen when player at similar height to shadow.
- Flickering shadows/casters have non-trivial height difference from player.
- Needs certain camera angle ("camera right in front of it"); moving camera left enough while
  same Link move leaves shadow in viewport with no visible issue/much less.
- Visible edge has **big bumps** that make waves: should be smooth; bumps are **not**
  screen-pixel staircasing — each bump many pixels and sharp.

### 1.2 Filter-width experiments (all before v2 fixed kernel)

Mask is 960x540 screen-space pass; each pixel rebuilds receiver and samples shadow
`sampler2DArrayShadow`. Original fixed rewrite widened compare to taps grid spaced 2 host
texels (gap bug later found); old minification estimate:
`delta = 2*tan(fov/2)/540 = 0.0021383 rad`, host texel `t = crop_side/map_pixels` (~2.3 world
units at 4608/side 10624), footprint `rho=(r_distance*delta/t)*projection factor`.

| Test | Result | Verdict |
|---|---|---|
| `raw shadowfilter 5` (12-host-texel box, 36 compares) | far waves much less noticeable; shadows too soft everywhere; residual extreme grazing + sideways | width contributor, not acceptable fix |
| adaptive 2-host-texel-spaced taps max 8 | near sharpness restored, 30 fps held; far still waved; stable moving sideways; wave direction/speed changed with distance | rejected — residual waves |
| adaptive 1-host-texel-spaced taps max 12 | still waved; severe frame-rate loss | rejected — perf abysmal |

What failure does/doesn't rule out: does not rule out sharp host map contributing; rules out
that simply widening lookup box is sufficient (very wide boxes still left residual waves, cost
quadratic). Artifact has component surviving filter width: wide box changes edge sample shape
but not state moving edge by many screen pixels with sharp transition.

## 2. Observational clues

### 2.1 Height difference

Not quantified at time; candidate mechanics to measure: cascade band/range driven by shadow
camera height (`height=mHeight+mHeightOffset-70`) so height change moves middle/far splits
across transition; receiver farther in Euclidean distance when vertically far moves to other
cascade/depth/fade band; height changes camera pitch/angle to receiver; height changes shadow
world location relative to casters/surfaces; normal offset `20*(1-|N.L|)^9` and 2x2
depth-reconstructed normals affected by receiver slope/height relation (up to 20 world units
~9 host texels at 4608). Needs mask-side diagnostic once trace available.

### 2.2 "Big bumps, many pixels, sharp"

Possible reasons sharp multi-pixel bump despite high-res maps:

1. **Shadow-map texel staircase at coarser effective resolution**: if map texel/rasterized edge
   covers several screen pixels, each texel step sharp multi-pixel bump (grazing stretches
   screen footprint; need trace/camera/matrix verify).
2. **Normal-offset displacement**: lookup moves up to 20 world units along normal; reconstructed
   normal changing in coherent surface patches shifts edge in multi-pixel patches.
3. **Mask chain / mask resolution**: 960x540 blurred to 240x135/enlarged 480x270; sharp-looking
   bump from quarter level/bilinear upscale can be many pixels.
4. **Caster geometry silhouette or depth-bias/self-shadow patches**: actual geometry or
   normalized caster depth bias produces sharp outline bumps.
5. **Crop/grid re-rasterisation**: trace logs `B`/`S` rows; if no crop/cascade/band change while
   wave moves, next diagnostic is mask-side, not another crop hold.

### 2.3 Trace capture 2026-12-22: standing camera orbit at failure spot

`build/shadowtrace-session.log` (9.9 MB, 3015 steps, ~101.9 s, 30 Hz). Strongest controlled
interval: steps 4585-4810 standing at `(-194169, 423.8, 316982.4)`, camera yaw -47.27°, pitch
-20.97°, eye `(-193782,735.6,316625.1)`, near 3/far 400000/fov 60. Steps 4811-4845 orbit:
yaw -47.27° through +24.86° (step 4831-4832) back toward -16.0; later traversals down slope.
Sun/light constant world space (`mSunPos - eye = (+56568,+56569,+33942)`, elevation ~41°,
horizontal bearing 59.04°); camera yaw relative sun changes -106° to -34° across orbit.

Projection trace: cascade 1 (`ctx 3B5A71CC`) mode 2, low=1, w/h=1024, mapPx=4608, band
`[30,4395]`; crop side held `used=10623.71`; x/y linear scale constant
`cp[0]=cp[5]=0.00018826=2/10623.71`; only translation steps whole host texels. Cascade 0 mode1;
cascade 2 mode2 used ~35733. Depth row `cp[10]` still varied slightly with yaw (e.g.
`-0.0002157` at -47.3° vs `-0.00020496` at -2.5°), x/y mapping did not change.

Fixed world receiver on view-center ray at lower ground `y=145` (279 units below Link, cascade
1) footprint (`host map texels/mask pixel`; `bneed = max(|du/dx|+|du/dy|, |dv/dx|+|dv/dy|)`):

| Step/time | Yaw | Depth | Footprint sv max/min | bneed | 4-texel box (filtering 1) |
|---|---:|---:|---:|---:|---|
| 4700/51.1s | -47.27 | 1650 | **4.21/1.02** | **4.31** | **too narrow: aliases** |
| 4815/54.9s | -37.95 | 1638 | 4.20/1.00 | 4.19 | too narrow |
| 4820/55.1s | -10.56 | 1462 | 3.65/0.82 | 3.50 | inside |
| 4825/55.2s | +21.00 | 1053 | 2.37/0.47 | 2.77 | inside |
| 4830/55.4s | +24.83 | 994 | **2.19/0.43** | **2.61** | **inside: smooth** |
| 4844/56.1s | -16.02 | 1512 | 3.83/0.86 | 3.51 | inside |

Same receiver at player elevation `y=423.75`: `sv=2.22/0.54`, `bneed=2.27` at bad yaw ->
`1.41/0.41` (`1.75`) at good yaw; slope-hugging path near Link height `y~430` has `sv~1.1`
all phases; slightly lower `y=200`: `3.82 -> 2.03`; `y=145`: `4.21 -> 2.19`. Height difference
linearly increases camera-to-ground vertical/depth distance pushing footprint across fixed
4-texel box; at player height footprint stays inside box at every tested angle. Cascade-1
depth at lower receiver ~1650 within `[30,4395]`; far actor cascade starts 4395 not involved.

Explains big sharp bumps rather than pixel staircasing: at footprint ~4.2 host texels per mask
pixel, hard depth-compare edge sampled ~4.2 texels/pixel; beat between sampling rate and pixel
grid has low difference frequency ~0.2 cycles/pixel, producing coherent moire-like bumps
several pixels wide; as footprint changes with distance/angle (4.21 -> 4.20 -> 3.65 -> ...),
beat wavelength/phase moves reading as waves; once footprint below 4-texel box (~2.2 at good
angle), PCF box band-limits edge and bumps disappear. Edge stays sharp because compare is
binary hardware depth compare, not smooth low-pass.

At bad yaw footprint slightly above 4 (`sv=4.21`, `bneed=4.31`), so `Shadow filtering 2`
(6-texel box) or `3` (8-texel box) predicted to remove failure spot; `5` (12-texel) helped far
more but too soft/failed where footprint >12. Failed adaptive experiments consistent with views
above max box/tap selection not covering traced footprint; do not contradict measured 4.21 > 4.

### 2.4 Follow-up `Shadow filtering 3` (2026-12-22)

Player tested `raw shadowfilter 3` (4x4 taps = 8-host-texel box, 16 calls per dithered compare)
at captured spot:
- **helped a lot moderate grazing-angle waves** (4.21 footprint inside 8-texel box confirms
  threshold;
- **made close shadows too blurry** (uniform 8-texel box applied to magnified receivers whose
  footprint `<2` only need 2x2 PCF);
- **did not fix steep-angle/edge-on shadows at all**: square shadow viewed almost along plane
  collapses in screen to few thick lines: footprint along view/surface tangent very long while
  across narrow (or vice versa); fixed isotropic square must cover long axis -> undersamples at
  extreme (trace screen grid reaches 20-50 texels/pixel near horizon/edge) or huge blur/cost if
  widened globally. Anisotropy ratio, not just mean footprint, missing variable.

### 2.5 Requirements collected from player

1. Keep near sharpness (close receiver footprint <=1 texel / 2x2 PCF as sharp as game/filter1).
2. Far shadows may get progressively blurrier; gradual, no popping.
3. No steep-angle aliasing: edge-on square must be filtered along long footprint axis, not small
   symmetric box.
4. Work in Continuous+ (one merged world pass, cascade1 `[30,4395]` in captured layout; no
   near/middle seam).
5. No performance hammer (adaptive square loops rejected; 1-texel max-12 lost frame rate, max-8
   2-texel only stopgap). Near/typical pixels inexpensive.
6. Fix Default's pass mismatch/new-shadow pop-in; fresh default filtering 0 must stay unchanged;
   fix belongs to filtering/shadow detail path or separately tested default change.

## 3. Recommended fixes/ideas (documented, not yet implemented at time; A now superseded/extended)

Ordered recommended to fallback. Each change must be tested at traced bad angle, steep edge-on
square angle, close-shadow view, and 30 fps perf.

### A. Footprint-aware overlapping PCF filter (implemented v2; now part of shipped default filter)

Replaces old fixed boxes with kernel sized/oriented to receiver pixel's shadow-map footprint,
overlapping bilinear-PCF taps spaced <=1 host texel (bilinear shadow PCF triangle radius 1).
Computes `dFdx/dFdy` of undithered base UV `R127i.z/w`; Jacobian `J = mapPixels*[[du/dx,du/dy],
[dv/dx,dv/dy]]` per mask pixel; column lengths clamped `taps+1` texels. SVD gives `smax/smin` and
major eigen-axis. `smax<=2`: single game compare; else `W1=2+strength*(smax-2)`, fixed `taps`
centers along major eigenvector spacing `d1=clamp((W1-2)/(taps-1),0,1)`, support `(taps-1)*d1+2
<= W1`, capped `taps+1`; `smin>2`: repeat line on `minorTaps` rows with `W2 = 2+strength*(smin-2)`,
`d2`, rows collapse at `smin=2+`. Config current: 1024 -> 8 taps/2 rows/1.00 (max 9 texels);
2048 -> 12/2/1.25 (max 13); old removed levels 16/20/24 taps strength 1.5/1.75/2.0. Extreme
footprints beyond cap documented residual for LOD/prefilter (B); do not add sparse/unbounded
taps. Applies to both 0.8/0.2 dithered compares via helper taking separate base UV. Cost: close
ground 1 call/compare; traced bad-angle line 8-24 calls/compare depending old level; current
fixed box5 adds fixed 9-tap bilinear near/middle `smax<=4` under stability (see
[shadow-system.md](shadow-system.md) §4 `wwhdShadowBox5`). Historical implementation record in
[shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) §5 B0.

### B. Fallback/complementary: shadow-map LOD (mip chain or prefiltered low-res copy)

If extreme long-axis footprint exceeds cheap line cap, prefilter shadow map so hardware selects
blurrier level with few taps.

- Generate mip levels for D16 array (or downsampled/prefiltered copy), sample with mip LOD from
  `max(sigmaMajor, sigmaMinor)`; near uses mip 0 (sharp), far/steep coarser mips (progressive
  blur, no per-pixel tap loop). Satisfies "further shadows blurrier", avoids seams via continuous
  per-pixel LOD.
- Caveats: shadow surface one mip (`mips<=1` in `is_shadow_map`) and deko has no shadow-mip
  generation path; averaging **depth** before compare != averaging shadow coverage (thin casters
  fade/disappear, thickness shifts, mip transitions pop if not crossfaded). Better variants:
  prefiltered **visibility/coverage** map or min/max depth mips; larger renderer change. Compare
  sampler has `maxAnisotropy` explicitly excluded (`descriptors.cpp`), so hardware anisotropic
  filtering on compare sampler cannot be assumed; test capability.
- Second step if line-tap cap cannot cover extreme grazing within 30 fps, or long-term smooth
  distance blur.

### C. Default-mode pass mismatch and "new shadows pop in" (separate from filter width)

Trace/docs show Default has three cascades with different world/texel densities and same
normalized caster bias whose world reach scales with texel size: at seam mask crossfades
different sharpness/bias. Cascade 2 originally models-only so grass/tree/wood shadows vanished
beyond fade; splits move with camera. Recommended sequence:

1. **Footprint-aware filter first (A)** to equalize effective blur across cascades.
2. **Normalize world-space caster bias per cascade** — done later (`shadow_bias.h`, consistent
   detail/stability; see [shadow-system.md](shadow-system.md)).
3. **Make pass coverage continuous across fade**: same caster classes in every pass overlapping
   a fade, or caster contribution fades to zero before pass not drawing it; done for cascade 2
   world lists under consistent detail.
4. **Stabilize seam motion**: avoid sweeping seams across stationary scene by quantizing/holding
   band with small hysteresis/ladder instead of previously removed wide split hold (wide hold
   failed because widened whole layout; **small deadband near game values never tested in
   isolation** — PREP-14 in flat-surface ideas). Note later stable crop holds keep world texel
   scale/side fixed while splits still move; a split hold remains distinct/open.
5. Keep Continuous+ as recommended layout (historical).

### D. Not recommended / already tried

- **Global fixed wider box** (filtering 3-5): blurs close shadows, still fails steep anisotropic
  angles, cost quadratic; 3 only diagnostic/workaround at captured spot.
- **Adaptive square grids** (max-8 2-texel, max-12 1-texel): wasted taps across short axis, could
  undersample long axes, 1-texel destroyed frame rate; do not re-add.
- **Lowering whole map resolution** (4608 -> 2304): halves footprint and near sharpness (player
  explicitly wants near preserved).
- **Split-layout hold** (wide fixed layout): widened layout, worse shadows.
- **Normal-offset damping here**: flat-ground traced `|N.L|~0.66` gives offset ~0.0014 world
  units far below texel; not cause of multi-pixel bump at this spot. Later ablation confirmed
  little change at steep angles.
- **Re-adding near/middle pass to Continuous+**: reintroduces seam.

## 4. Original pipeline and trace diagnostics

### 4.1 Sampling chain facts (from original review; current details in shadow-system/sampling)

| Stage | Fact |
|---|---|
| guest map | fixed 1024x1024 (`hd_layer_shadow.cpp:200-202`) |
| host map | deko image `1024*objectScale*distanceFactor` (historical Continuous+ 4608) |
| viewport/scissor | guest 1024 clip -> host image (`draw.cpp` `set_viewport`/`scale_scissor`) |
| crop | `hook_027C8270` host-texel origin snap + hold |
| mask | 960x540; gathers 2x2 depth, receiver/normal, normal offset `20*(1-|N.L|)^9`, two dithered compares 0.8/0.2, filter rewrite |
| mirror sampler | linear depth-compare, D16, one mip, no anisotropy for compare (`descriptors.cpp`) |
| mask chain | Gaussian blur in place, shrink 240x135, blur, enlarge 480x270; lit materials read that |

Host texel scale at observed Continuous+ layout: side `S~10624`, `N=4608`, `t=S/N~2.306` world
units/texel. Screen pixel angle `delta=0.0021383 rad`; flat ground footprint
`rho=(r*delta/t)*factor`. Old filter box widths table: filtering 0 game 2 texels (4.61 units);
1 Low 4 (9.22); 2 6 (13.83); 3 8 (18.44); 4 10 (23.05); 5 12 (27.67).

Not area/exception scaled: dither normalized-UV world width doesn't shrink with map width (but
measured `mNoiseWidth=0`); normal offset world units up to 20 (~8.7 host texels at 4608); caster
polygon bias normalized depth; scene depth 1280x720 while mask 960x540; `uf_tex0Scale=1` at
internal 1.0 so `rewrite_gather_rays` no-op.

### 4.2 Diagnostic trace implemented (2026-12-22; current rows in shadow-system)

`raw shadowtrace on|off|mark TEXT` (debug `shadowtrace`, off default; one atomic load/hook when
off, no picture change); rows prefix `[shadow-trace]`:
- `S` once per active shadow-world draw pass (`hook_02736C10`, `info->mPass==0`): layer/surface
  fields, mDistance/mFadeDistance/cascade count/count scales/distances/bias params/depth bias/
  resolution, surface cascade count/mpDistances, environment fade/range/near/width/height/fade/
  intensity/occlusion, light vectors `mLightDir`/`mSunPos2`/`mSunPos`/`mMoonPos` and light params.
- `V` same pass: Link (`play+GI(0x5B34)`, `daPy_lk_c`) identity/process id/current.pos/old/home/
  eyePos/speed/speedF/shape_angle/angle; `cam` (`interp::last_camera()`) and `scam`
  (`play+GI(0x5AF8)` game camera used by shadow layer): near/far/fov/aspect/eye/centre/up/bank
  and shadow camera body fields `+0x258,+0x264,+0x280,+0x7B4,+0x7C0,+0x7CC,+0x384`.
- `B` once per `configureProjection` real-dim call: ctx/mode/width/height/crop/low-middle,
  game/need/used diameter, current diameter, host map pixels, min/max depth, crop origin/span,
  cropped projection (`ctx+0x284`).
- `M` per active pass: each cascade view mode and uploaded 4x4 env shadow matrix `mMatrices[3][16]`,
  view pointer/capacity.
- `MARK` wall time/logic step/pass/text; `START`/`STOP` boundaries.

Capture recipe: deploy diagnostic NRO (`build_switch.py` + `wwhd_debug.py deploy`); start log
`wwhd_debug.py log --save build/shadowtrace-session.log`; in game `raw shadowtrace on` (+`mark`);
reproduce smooth surface/shadow with bumps/waves (moving Link closer/farther all axes, height
changes, turning/pitching, sideways across edge, same-height clean control; 10-20 s/window);
`raw shadowtrace off`, fetch/parse log; correlate `S`/`V`/`B` by step/pass. Analysis: per pass
player delta/camera pose/height fields/sun vectors; per cascade track used/cropO/cropS/scale/
translation/splits/fades/jumps; compare clean vs bad intervals; if projection/crop stable while
artifact persists move to mask-side diagnostic, not another crop hold. **Measurements in §2.3
came from this trace.**

## 5. Files/references

- `runtime/src/shadow_trace.{h,cpp}` — `S/V/B/M/C/N` trace.
- `runtime/src/interp_fx.cpp` — `hook_027C8270` grid shim + crop hold/real proof, `hook_02736C10`
  pass trace, `hook_027987BC` splits.
- `runtime/src/gfx/shadow_crop.h` — current stable crop/hold (old `shadow_fit.h` removed).
- `runtime/src/platform/debug_switch.cpp` — `shadowscale`, `shadowtrace`, `shadowstability`.
- `runtime/src/gfx/area_sample.h` — mask lookup rewrite; `deko/shaders_dk.cpp` applies.
- `runtime/src/gfx/deko/surfaces.cpp` — host shadow-map scale; `descriptors.cpp`/`formats.cpp`
  — compare sampler/Z16; `draw.cpp` — viewport/scissor + depth bias.
- `runtime/tools/area_sample_test.cpp`, `shadow_crop_test.cpp`.
- Artifacts: `build/console-session.log`, `console-session2.log`, `adaptive-session.log`,
  `shadowtrace-session.log`; `build/mask_gl/239a8daca05e5fd9_ps.glsl` (decompiled mask).
- Docs: [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (§5 B0 filter, §8 source
  review), [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md)
  (crop/hold/grid/deadband history merged there),
  [shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) (removed
  modes/layouts), [shadow-near-middle-detail.md](shadow-near-middle-detail.md) /
  [shadow-near-middle-implementation.md](shadow-near-middle-implementation.md).
