# Sun shadows: what was tried, what failed, and what fixed the flicker

The single record of past shadow work. The current system is in [shadow-system.md](shadow-system.md).
This page replaces about 30 earlier design, idea and log documents; git history has them
(`git log --all -- docs/shadow-*.md`).

## 1. The edge flicker and its fix (2027-01-02)

### Symptom

Walking with a low camera, the staircase "teeth" on shadow edges slid along the edge and opened
moving gaps, like a chainsaw. With the camera high, only distant shadows did it. Disabling wind
changed nothing. Other games of the era with dynamic shadows did not look like this.

### Root causes

1. **The mask undersamples the shadow map at low angles.** One mask pixel seen at a shallow
   angle covers many shadow texels. Only a few were compared (a 5-tap cross, or 2x2 for far), so
   which texels got hit changed with every camera step.
2. **The filter meant to prevent that had never run.** It measured the pixel footprint with
   `dFdx`/`dFdy`, which are 0 in this shader on the Switch. Every footprint-adaptive kernel,
   steep-angle blur and LOD level built before this date was therefore switched off in practice,
   and the player verdicts on them ("better", "no effect") say nothing about the ideas.
3. **The materials amplify what is left.** The ground shader raises the mask value to about
   the 4th power, turning small sampling differences into visible gaps. This is the game's own
   curve; whether the Wii U shows the same flicker was not verified.

### How it was found

- An offline numpy copy of the mask (`tools/switch/shadow_probe/mask_sim.py`), fed with the
  console's own depth, shadow maps and matrices, reproduced the captured mask to a mean error of
  about 0.001 near and 0.004..0.008 middle/far.
- Swapping one stage at a time showed which ones mattered. Measuring the mask alone said "almost
  no flicker" (0.1% of edge points flip); adding the material's contrast curve made it visible
  (1.1%). **Measure the final picture, not the intermediate buffer.**
- The copy matched the console best with the footprint-dependent parts fed zero derivatives.

### The fix

Commit `8aa959476`, New shadow mode only. The per-mask-pixel step is computed from the game's
view rays and the receiver plane, and the kernel covers that whole footprint. Implementation in
[shadow-system.md](shadow-system.md) section 5. A/B: Dev tab **Diag: old shadow edge filter** or
`shadowdiag oldfilter 1`.

### Measured on console

Same replay point, two consecutive frames per filter. "Jump" = an edge pixel whose final shade
changes by more than 0.25 between frames, at the same world point, Link's surroundings excluded.

| Surfaces seen at a low angle | Old | New |
|---|---|---|
| All distances | 2.9% | 1.4% |
| 600..1000 units | 6.3% | 1.2% |
| 1000..1500 units | 2.0% | 1.0% |
| 1500..2455 units | 2.9% | 1.5% |
| Seen head-on (cos > 0.42; not a terrain slope) | 1.4% | 2.1% |

Edge width 7.8 -> 8.2 px (head-on 10.9 -> 11.1). 30 fps at stock clocks apart from dips around
load and capture. Player verdict: "good enough".

Limits of this evidence: one place, two frames per filter, camera positions a few units apart;
the 200..600 bin had too few pixels to mean anything (36); head-on surfaces did not improve; the
extra GPU time was not measured (no `perf_test.py` run, it does not run on this Windows PC).

### Cost and trade-off

Up to 24 compares near and 16 middle/far per mask pixel where the footprint is large (before:
5 or 4). It widens the kernel on grazing surfaces, which touches the rule in section 5; the
owner accepted the result.

## 2. Wrong turns in that investigation

| Claim or attempt | Why it was wrong |
|---|---|
| "The 640x360 mask grid is the main cause; teeth are screen resampling" | With a steady grid and static casters that moves edges by less than a pixel. |
| "Wind causes the flicker" | Wind drives idle flicker (near-map texels changing: 132,759 with wind, 2,552 without), not motion staircasing (camera turn: 238 vs 225 flips). |
| Hold the game's widest cascade range so the grid never resizes (built, deployed, reverted) | Resizes went from 30 to 0 in the replay, and the flicker stayed. Near shadows got coarser than vanilla. |
| Fixed near-grid axes (New mode, kept) | Near grid rotation went to 0 and shifts became whole texels, but the visible flicker stayed. Kept as it is correct. |
| Receiver-plane bias is broken, hence acne and flicker | Only its floor is active (zero derivatives), but turning it "on" in the model changed flicker by almost nothing. |
| Exact per-pixel footprint averaging would remove it all | Even an 8x8 exact average left 1.1..1.5% low-angle jumps in the model: the half-res mask plus the contrast curve set a floor. |

## 3. Earlier attempts

"dFdx" marks results obtained while the footprint code was inactive; treat their visual
verdicts as untested.

### Filtering

| Attempt | Result |
|---|---|
| Removed filtering levels 0..5, taps 2 texels apart, fixed boxes | Gaps; levels 1..5 identical at `smax` 4.2. Removed. |
| Wide fixed box (36 compares) | Near shadows too soft, steep angles unfixed. |
| Adaptive taps by distance, 1 texel spacing | Severe frame loss; 2-texel spacing held 30 fps but waves stayed. |
| Eigen-axis footprint kernel (2026-12-29, kept) | Reported as helping; it could not have run. dFdx. Works in New mode now. |
| Extended 16x4/20x4 taps, 5-tap median on the mask | No visible change. dFdx |
| Steep-angle or anisotropy blur, anisotropy LOD lines | Eroded angled edges or changed shapes; removed. dFdx |
| Min-depth half-resolution LOD map | Removed (`kTransVersion` 84): little effect, cost, a parity bug. dFdx |
| Near gradient blur | No visible effect; with a zero footprint its ramp was never exercised. dFdx |
| "P0": analytic footprint, fixed map-axis kernel, per-tap bias | No conclusive effect, cost fps. Removed 2026-12-29. |
| 5x5 mask blur | Too much blur, staircase still moved. |
| Skipping the mask blur or the downsample chain | More staircasing; motion stayed. |

### Resolution

| Attempt | Result |
|---|---|
| Near shadow map at 2x (kept) | Less close-range blockiness, about +0.6..0.8 ms clear cost. |
| 160x90 and 320x180 mask levels at 2x (kept) | 27.92 -> 27.80 fps. No consumer seen in later traces. |
| Full 2x primary mask | Camera-turn flips -55%, but about 30 -> 20..23 fps. Rejected. |
| Shadow maps at 2x against the flicker | No change in walk flips. |
| Continuous+ mode with a 4608 map | 127 MB, staircasing at 3..3.5x; removed with all detail modes. |

### Maps, cascades, geometry

| Attempt | Result |
|---|---|
| Moment (VSM) shadow maps, "P3" | Shadows wobbled and deformed, more GPU load. Removed. |
| Four-cascade multipass (Continuous) | Removed with the detail modes. |
| Middle/far crossfade | Cliff shadows slid with camera distance and far actor shadows vanished (casters, crop and bias differ). Retest in New mode: 356 vs 261 flips. Keep off. |
| Holding the cascade split layout wide (1000/3425) | Every texel coarser, visibly worse. |
| "P1" group: rectangular near crop, middle/far 2x, weighted normal, split/cull alignment | Waves visibly worse; not isolated one by one. |
| Far bias scaled by near/far texel ratio | Fell below the D16 floor; far surfaces darkened. |
| Fixed slope bias | Acne on terrain. |
| Stage B: world-origin anchor, grow-only crops, frozen splits | Removed at reset; crossfade bands grew from 10% to 35%. |
| First near/middle crossfade | Used the wrong split slot (far split), and lit a line on slopes. Both fixed, kept. |
| Depth from one gather corner (the game's way, 960x540 vs 720p) | Screen-fixed waves; replaced by interpolated depth (kept). |

### Never built

Perspective/trapezoidal maps, static caster cache, separate actor map, edge reconstruction,
screen-space contact shadows, MSM/ESM, PCSS, temporal accumulation, foliage alpha-coverage,
split freeze with hysteresis, detail/4x near map. A 3DS-style design (fixed-size cached world
maps, one compare per scene pixel, no mask) is described in
[shadow-3ds-hd-analysis.md](shadow-3ds-hd-analysis.md).

## 4. Lessons

- Verify that a shader feature executes (capture and compare with a model) before judging it.
- Change the variant key or `kTransVersion` with every rewrite change; one whole round of
  "no effect" results came from a cached shader.
- Judge the final shaded picture; the raw mask hides the contrast curve.
- Compare maps only after aligning by the matrix shift, at matched camera poses.
- Numbers from captures, not screenshots.

## 5. Owner rule for future work (2027-01-02)

The aim is for shadow edges to be **static**, looking like vanilla. These are not accepted as
fixes by themselves: higher mask resolution or supersampling, wider blur or PCF, temporal
accumulation, hiding or freezing casters, resolution scaling. The 2027-01-02 filter does widen
the taps where a pixel covers many texels; it was accepted because the edge width stayed nearly
the same. Ask before going further in that direction.

## 6. Open leads

- Make derivatives work, or find why they are 0 (would also re-enable the receiver normal
  rebuild and the receiver-plane bias; check for look changes).
- Cliff and wall outlines ([shadow-open-issues.md](shadow-open-issues.md)): about half the jumps are left. The
  normal offset `20*(1-|N.L|)^9`, the earlier suspect, was not the main cause.
- The material contrast curve.
