# Sun shadows: the animated-caster shimmer

Status: **unresolved** (2026-12-03). Thin shadows (trees, grass) boil while the camera's distance to
them changes - stable standing still, worst somewhere in the middle distance, gone again up close - and
inside one cascade, not at a seam. Every candidate that was tested and removed is listed in section 5
(the mask's lookup, the cascade grid, the animated content, the compare filter). **No code for this
issue is in the tree**: the working tree is back at the committed Shadow distance work (see section 3
for what is still broken and section 6 for the concrete leads).

## 1. The pipeline in one page

- **Shadow map**: three D16 depth layers, one per cascade, rendered from the sun, one mip. Cascade 0
  (near) uses the game's `mode 1` light fit; cascades 1/2 its cropped `mode 2`, whose crop origin
  `geometry::quantizeDown` puts on the map's texel grid (when the crop is enabled).
- **Which casters**: cascade 2 draws the model list only; cascades 0 and 1 also draw the grass, trees
  and wood.
- **Shadow mask**: the G of the 960x540 light buffer (scaled with the internal resolution). A pixel
  gathers the 2x2 scene depth, rebuilds the receiver, its **normal** and its cascade, **moves the
  receiver along that normal** by up to 20 world units (section 4), transforms it into the cascade's map
  and reads the map: a **depth-compare array** (`sampler2DArrayShadow`, one layer per cascade, the
  game's sampler is already linear = hardware 2x2 PCF). Two compares weighted 0.8 / 0.2, their uvs
  dithered by a hash of the **screen** uv with the radius `0.01 * uf[19].x` - the game's soft penumbra.
  The mask is then Gaussian-blurred in place, shrunk to 240x135, blurred again and enlarged to
  **480x270**; lit materials read that level.
- **Texel scale**: the world is ~100 units per metre. At Very high the near pass is 2940 units over
  3584-4096 texels, i.e. ~0.3-0.8 units per texel; a screen pixel at 10 m covers about one unit.

## 2. The evidence

| Observation | What it says |
|---|---|
| Only thin silhouettes (trees, grass) boil; broad inanimate shadows do not | The caster matters through the *frequency* of its shadow edge |
| Stable while Link stands, even when the shadows' casters sway; **freezing the wind sway** changes nothing | Not the map's animated content and not the sway's interpolation |
| Walking **toward/away** boils it, walking **left/right** does not | The pattern is anchored to the map, not to the screen |
| **Closer** is worse than far, and **very close it stops** entirely | A distance-dependent sampling change, not a fixed noise |
| It happens **within one cascade**, not at a seam (the player checked) | Not the cascade transition or the fade band |
| The **middle** cascade is at least as bad as the near one | Not cascade 0's own projection |
| The boil survived: a footprint filter (3 and 5 taps), the dither removed, the normal offset replaced by a receiver-plane depth bias, linear compare filtering, an origin snap, a held layout | None of the lookup-, filter- or grid-side candidates is sufficient |

## 3. What is in the tree

The committed **Shadow distance** setting (Picture tab: High/Very high grow the near pass, the maps
render larger to keep the density), plus one fix kept from the investigation:

- **Shadow maps now truly multiplies the distance mode's factor** (`gfx/deko/surfaces.cpp`):
  `min(playerScale * modeFactor, 4x)` with a single 4x memory limit. Before, Very high floored the
  product at 3x and capped it at 4x (0.5x rendered at 3x, 2x at 4x) and High capped it at 2x, so the
  player's choice was partly ignored.

Everything that was tried for the boil itself has been reverted. One thing found on the way is **not**
fixed and stays a known issue:

- **The near band follows the camera's boom.** `middle` comes from `|eye - target| * 2.5` minus the
  height term; the log shows it drifting between 420 and 1500 in one session, and the distance modes
  scale that span (Very high 3x). Holding a normal stage's layout at 30 / 1000 / 3425 / 14000 before
  the transform removes a real per-frame re-scale of the whole near map. It was in the tree during the
  tests and did not stop the boil, but it is a genuine stabilisation if the band's motion matters
  later.

## 4. The mechanism that the source suggests (and the measurement that failed)

The mask moves the receiver up to 20 world units along a **per-pixel, noisy normal** before it looks the
shadow up, then compares that moved point's depth with the map's texel. Normal-offset shadow mapping
assumes a locally planar receiver; on a bump a 20-unit tangent-plane shift lands off the surface, and
because the normal is rebuilt per pixel the lookup *position* jumps per pixel, per frame (Dou, Yan,
Kerzner, Dai, Wyman, *Adaptive Depth Bias for Shadow Maps*, JCGT 3(4) 2014; Microsoft's *Cascaded Shadow
Maps* article's per-texel bias with ddx/ddy; PlayCanvas' normal-offset notes). That is consistent with
the observations, but replacing the offset with the textbook bias (section 3) did not remove the boil,
so the model is incomplete.

The follow-up measurement was meant to settle whether the map's projection origin slides per frame (a
re-rasterization of every texel, most visible where a texel is about one pixel). It could not be done:
the decompilation places `agl::shadow::configureProjection` at `0x027C8270`, but in this **EU** build the
arguments there are not `(context, transform, mode, dimensions, f64, f64)` - the hook logged pointers
where it expected a mode (`997833232` = 0x3B7B...) and the `ShadowContext` offsets read garbage. Any snap
written from that assumption would corrupt a matrix, so it is not in the tree and the address needs to
be identified properly (by disassembly of this build) before that path can be taken again.

## 5. What was tried and removed

- Cascade 0's projection snap, the per-mode layout hold as a *lever*, the mask-source dump, a
  `[shadow-grid]` trace of the cascade matrices: tried, then removed in the cleanup. The hold came back
  in its measured form (section 3).
- Freezing the foliage sway as a Dev test: it answered the question (the animation is not the cause).
- The footprint-only kernels (On/Wide) and the Sharp variant (dither dropped): they isolated the
  lookup's role but were not the cause.
- The grazing-footprint filter (`rewrite_shadow_aniso`, 4/8 taps around the normal-offset lookup): built
  on a misreading of the tests, stayed inside a texel.
- Linear compare filtering for depth-compare samplers: the game's sampler was already linear (the log
  confirms `mag linear`), so it was a no-op.

## 6. Leads for the next attempt

1. **Find the function that builds the cascade's render matrix in this EU build.** The decompilation's
   `configureProjection` (`0x027C8270`) does not take the arguments it lists: a hook there logged
   pointers where the mode should be (`997833232` = `0x3B7B...`) and read garbage at the
   `ShadowContext` offsets, so it cannot be used as documented. Start from `uploadShadowEnvironment`
   (`0x027FB678`, already hooked) and log where its `mMatrices[i]` come from, or disassemble the
   cascade setup around `configureCascadeSetupRange` (`0x027C93A8`, also hooked) and
   `hdLayerShadow::drawShadowPass` pass 2.
2. **Measure, don't infer.** Two consecutive frames' render targets are enough to localise the change:
   the port's capture (both sticks) writes the light buffer (the mask) and the shadow maps to
   `captures/<frame>/`. If the *map* is identical between two walking frames but the *mask* differs,
   the boil is in the mask's reconstruction (receiver, normal, uv); if the map differs, it is the
   projection/rasterisation. This does not need any address.
3. **Do not trust the decompiled `hd/agl` signatures for this build.** The port's own hooks work
   because they were verified against the running game; several reconstructed function bodies and
   struct offsets in `decomp/` were derived from a different regional build.
4. If the map *is* the source, the suspects in order: the projection origin (no texel snap in mode 1,
   and mode 2 snaps only when cropped), and the cascade's world size (the boom-driven `middle`, see
   section 3).
## Appendix: addresses

| Item | Address / offset |
|---|---|
| `hdLayerShadow_c::drawShadowPass` | `0x02736C10` |
| `agl::CascadeShadow::updateCascadeRanges` (split array) | `0x027987BC` |
| `uploadShadowEnvironment` (fades) | `0x027FB678` |
| `agl::shadow::configureProjection` per the decompilation (signature does not match the EU build) | `0x027C8270` |
| `sLayerShadowDefaultDepth` / `StageDepth` | `0x101F89A4` / `0x101F89A8` |
