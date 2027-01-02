# Open shadow issues: start here

Written 2027-01-02 as a handover for the next person or agent. Background, only as needed:
[shadow-system.md](shadow-system.md) (how it works), [shadow-history.md](shadow-history.md)
(what was tried), [shadow-flicker-debugging.md](shadow-flicker-debugging.md) (console and capture
workflow).

## State in three lines

- The low-camera "chainsaw" edge flicker on ground seen at a shallow angle is much reduced
  (commit `8aa959476`, New mode) and the owner called it good enough.
- Flicker on **walls and steep terrain** was mostly at **silhouettes** (a cliff outline in front of
  something farther away), not from the normal offset. Fixed in part on 2027-01-02, next section;
  the owner has not judged it yet.
- The newer numbers come from the `slope_flicker` recording (Outset, steep slope, wind off).

## Silhouettes: what was found and what is left (2027-01-02)

94% of the jumping pixels in six frame pairs of `slope_flicker` were within a few pixels of a depth
break, and 98 to 100% of those on steep sun-facing surfaces. A mask pixel covers 2x2 depth texels;
across a silhouette the averaged depth was a point in mid-air. New mode now looks up the near and the
far surface there ([shadow-system.md](shadow-system.md) section 5). A/B: `shadowdiag oldsilhouette 1`.

Same 12 frame pairs, one method captured on the console and the other recomputed from that capture
(the model matches the console to about 0.0015):

| Jumping pixels | Before | After |
|---|---|---|
| At silhouettes | 10647 | 5957 |
| Elsewhere | 1223 | 1349 |
| On slopes and walls (`n.y` <= 0.9) | 5499 | 2781 |
| Edge width / brightness | 6.81 px / 0.2796 | 6.88 px / 0.2800 |

Left: the half-resolution mask is blurred and then read bilinearly by the materials, so light still
leaks over an outline by a pixel or two. A full-resolution mask in the model leaves about a quarter
of the silhouette jumps (1533 of 6129), which is the floor. "Elsewhere" rose in some pairs (read 75:
132 to 284) and was not explained. GPU cost at the 384 MHz profile is not measured: the test console
ran at 614 MHz, where the scene held 30 fps with the fix on and off.

## Read this first: "steep" in the numbers is not steep terrain

The measurement scripts (`build/dist.py`, `build/offs.py`, `build/sunoff.py`) split pixels by
`cos(surface normal, direction to camera)`:

| Label in the scripts | Test | Meaning |
|---|---|---|
| "shallow" | cos < 0.26 | seen at a grazing angle |
| "steep" | cos > 0.42 | seen fairly head-on: facing walls and slopes, but also ground under a high camera |

These labels say nothing about terrain slope. Use the world normal (`n.y`) and a depth-break test
instead, as in the section above.

## The view-dependent normal offset (not the main cause)

On `slope_flicker`, surfaces with an offset under 1 unit jumped the most (up to 17% of wall edge
pixels) and those over 5 units little (mostly 0 to 3%). The rebuilt normal is also steady: its median
change between frames is about 1 degree or less, and a wider depth baseline did not help. What follows
is the earlier analysis, from captures with hardly any slopes.

The mask shader moves each lookup point along the surface normal by `20 * (1 - |N.L|)^9` world
units (`L` = sun). It is near zero on surfaces facing the sun and up to 20 units on surfaces the
sun grazes. `N` is rebuilt from screen depth every frame, and the ninth power turns small normal
changes into large shifts, so the same world point looks up a different place in the map as the
camera moves. The offset is there to hide self-shadow acne.

Offline evidence (rerun 2027-01-02). "Jump" = an edge pixel whose final shade changes by more
than 0.25 between frames at the same world point. Edge pixels grouped by the size of their offset:

| Capture | Offset > 5 units, game | Same, offset removed | Offset < 1 unit, game |
|---|---|---|---|
| walk (`probe_walk_base6`) | 3.5% | 1.5% | 1.8% |
| camera turn (`probe_camonly_wo_normal`) | 20.6% | 2.4% | 4.2% |
| walk, wind off (`probe_walk_windoff2`) | 6.6% | 1.5% | 2.8% |

The captures were taken before the whole-pixel filter and these rows use the old one. The effect
also shows with an "exact pixel average" lookup, so filtering alone does not remove it.

**Removing the offset is not a fix.** On the surfaces that had an offset, mean brightness falls
from 0.68 to 0.31 (walk), 0.60 to 0.50 (turn), 0.55 to 0.27 (wind off): they go much darker.

### Tried offline, never built: offset along the sun instead of the normal

Same grazing weight, moved towards the sun (`build/sunoff.py`), with the whole-pixel filter
modelled. Head-on class (cos > 0.42), jumps; brightness of the offset surfaces in brackets:

| Variant | walk | turn | wind off |
|---|---|---|---|
| game offset | 1.9% (0.68) | 8.6% (0.60) | 3.9% (0.55) |
| no offset | 1.2% (0.31) | 3.2% (0.50) | 1.7% (0.27) |
| sun, 20 units | 1.1% (0.41) | 3.9% (0.54) | 1.7% (0.35) |
| sun, 40 units | 1.1% (0.52) | 4.8% (0.58) | 2.0% (0.45) |
| sun, 80 units | 1.6% (0.65) | 5.5% (0.65) | 2.7% (0.56) |

80 units keeps about the game's brightness and removes a third to a half of the excess jumps. A
world-space constant direction cannot shimmer with the reconstructed normal, but the **weight**
still depends on `N`. Unchecked: whether matching mean brightness means it looks the same
(picture difference 0.006 to 0.009), peter-panning (shadows detaching) at 80 units, other places
and times of day.

### Other ideas, untested

- (A steadier `N` from wider depth differences was measured and does not help.) The port already has a normal rebuild (`rewrite_shadow_receiver` in
  `runtime/src/gfx/area_sample.h`) but it is gated on `dFdx`/`dFdy`, which are 0 on the Switch,
  so it probably never runs. The whole-pixel code a few lines below gets its vectors from the
  game's view rays without derivatives; the same can feed the normal. Confirm on console which
  normal the offset really uses.
- A softer exponent, or a lower cap than 20 units, paired with a larger depth bias.
- Measure-only: world-space offset change between frames, by slope.

## Suspect 2 and other open items

| Issue | What is known | What is missing |
|---|---|---|
| Leftover low-angle flicker | Half-res mask (640x360) plus the material curve `0.5*(2m)^p`, `p` up to 4. Even an exact pixel average left about 1.1% jumps in the model. | A decision on changing the material curve (a look change). |
| Receiver-plane bias inactive | Only the 2/65535 floor (zero derivatives). Turning it on in the model barely changed flicker. | Acne check if derivatives are ever replaced by computed steps. |
| Why `dFdx`/`dFdy` are 0 | Inferred from captures matching a zero-derivative model. | The cause. |
| Middle/far handoff | Hard switch; cliff and far actor shadows can change there. A crossfade was tried twice and made it worse. | A way to match casters, crop and bias across the two maps. |
| Near blockiness close to the ground | Also in the original game. | Nothing planned. |
| 60 fps | Interpolated splits are not passed to the cull job. | Effect never measured. |
| Consistent shadow detail off | Crop holds are cleared every call, and New falls back to the old filter. Read in code. | A test. |
| One animated caster that is not wind | Near x -201613..-201533, z 316731..316781, y 343..480 on Outset. | Which actor it is. |
| Cost of the whole-pixel filter | Held 30 fps in spot checks. | `perf_test.py` run (needs macOS or Linux). |

Link's own shadow and wind-blown foliage really do change the shadow map; do not count them as
flicker.

## Ruled out, do not redo without new evidence

Wind (idle flicker only), near-grid rotation and resizing, sun direction, higher map resolution,
mask blur off, receiver bias on/off, middle/far crossfade, wider fixed boxes, moment shadow maps,
temporal accumulation. Reasons in [shadow-history.md](shadow-history.md).

Owner rule: shadows should be **static** and look like vanilla. Higher mask resolution, wider
blur, temporal accumulation, hiding or freezing casters and resolution scaling are not accepted as
fixes. Ask first before going that way. No screenshots; judge by numbers and ask the player.

## Tools

- Offline, needs numpy: `tools/switch/shadow_probe/mask_sim.py` (mask replica; old filter,
  mean error about 0.001 near and 0.004..0.008 farther out), `edge_motion.py`.
- The captures (`build/probe_*.bin`) and the scripts `build/offs.py`, `sunoff.py`, `dist.py` are
  git-ignored and exist only on the owner's PC. `offs.py` and `sunoff.py` print every number
  above. To recapture, see the debugging guide (2 frames per capture).
- Python with numpy on that PC: `%TEMP%\opencode\npenv\Scripts\python.exe` (temporary folder; make
  a new venv if gone).
- Console A/B: `shadowdiag normal 1` (no normal offset), `shadowdiag oldfilter 1`, or the Dev
  tab's "Diag:" boxes. Any shader rewrite change needs a new variant key or `kTransVersion` bump.

## Suggested order

1. Ask the owner to compare `Diag: old silhouette shadows` on and off on the slope.
2. Measure the GPU cost at 384 MHz (sys-clk off).
3. If outlines still flicker: explain the "elsewhere" rise, then look at the blur pass, which mixes
   the two sides of an outline.
