# The smoothed minimap pictures: NoHalo + median

The owner's recipe for the HD minimap's 100 x 100 island art, found in GIMP, and the research behind it.
The port implements it in `runtime/src/mods/nohalo_median.cpp` (`game_layouts::nohalo_median`), called by
`fork::upscale_smoothed` (`runtime/src/mods/game_layouts_fork.cpp`).

## The recipe

1. Scale the picture with **NoHalo** to 500 x 500 (the owner's test size); the port enlarges to
   `max(500, panel pixels)` and then reduces to the HUD panel's physical size.
2. Apply GIMP's **Median Blur**: neighbourhood **circle**, **radius 6**, **percentile 50**, **alpha
   percentile 50** (the defaults).

At 500 px, radius 6 reaches about 1.2 source texels at a 5x enlargement. The median removes the stair
steps the upscaler leaves on a diagonal while keeping the flat colour areas and the crisp silhouette;
the alpha percentile median keeps the transparency edge in step with the colour.

## What the port does

- **NoHalo**: a port of Nohalo level 1 from N. Robidoux's subdivision (the same math as GEGL's nohalo
  sampler): a 2x "double density" image whose new half-grid values come from minmod-limited slopes of the
  5x5 neighbourhood (a co-monotone, no-halo interpolation), then a bilinear resample to the requested
  size. GIMP's NoHalo adds the **LBB** (locally bounded bicubic) finishing scheme; the level-1 variant
  differs by a visible RMS of 1.4/255 on the island art, and the median makes the two indistinguishable
  at the display size.
- **Median blur**: GEGL's semantics - a circle, an alpha-weighted per-channel histogram for the colour
  (each pixel counted with its weight) and a plain histogram for alpha, the 50th percentile of each. The
  port slides the histograms (add/remove one column per output pixel) so a 500 x 500 picture costs a few
  million operations rather than 500 x 500 x 169 x 4. On every visible texel the port's output is
  byte-identical to GIMP 3.2's filter; the only difference is under fully transparent texels, where the
  port keeps the bled silhouette colour (GIMP zeroes it) so the overlay's mips and bilinear sampling do
  not darken the outline.
- The **display-sized reduction** already in place (Lanczos-3 to `300 * TV width / 1280`) and the
  overlay's mip chain/LOD bias are unchanged; the NoHalo + median picture is the source they consume. A
  picture already that large on its long side is returned unchanged.

## Why it beats the edge-directed upscalers here

xBRZ, Super-xBR and Anime4K all *synthesise* edge shapes from the 100 x 100 pixels. On a flat, two-colour
silhouette such as this island art that shows up as wavy, slightly jagged contours (the "artefacts"): the
source has no texture for them to follow, so their edge decisions are noise. NoHalo only straightens the
diagonals of the source's own staircase, and the median then removes what is left of it. The result keeps
the source's shape instead of inventing detail.

Measured: the port's 500 x 500 NoHalo + median against GIMP 3.2's own NoHalo + median of the same
100 x 100 extraction has a visible RMS of 1.40/255; the remaining difference is GIMP's LBB finish and
GIMP running the filter in float rather than 8-bit.

## Similar approaches (research)

The owner's method is a **resample + robust edge-preserving smoothing** pipeline. The literature has
several relatives:

| Approach | What it is | How it compares |
| --- | --- | --- |
| **NoHalo / LoHalo** (Robidoux, GEGL/GIMP) | no-halo interpolation; Nohalo = subdivision + bilinear/LBB, LoHalo = sigmoidized EWA | NoHalo is the right one for enlargement; LoHalo is designed for reductions. The port uses Nohalo level 1 (no LBB). |
| **Median filter** (Tukey, 1971) / GEGL `median-blur` | rank filter; the 50th percentile is the median | The battle-tested robust smoother: removes isolated steps, keeps edges, adds no colours. GIMP's variant is alpha-weighted. |
| **Bilateral filter** (Tomasi & Manduchi, 1998) | range-weighted Gaussian: an edge-preserving blur | Softer than a median, more expensive; would round the edges further and can drift colours. |
| **Guided filter** (He, Sun & Tang, 2010) | edge-preserving smoothing guided by the picture itself, linear time | Faster than bilateral, smoother; less "hard" edge preservation than the median. |
| **Kuwahara filter** (1979) / generalized Kuwahara | selects the least-variance quadrant's mean: an edge-preserving mean | Strong stylisation, rounds corners heavily; popular for painterly looks. |
| **Mean-curvature blur / anisotropic diffusion** | edge-preserving PDE smoothing | Smooths along edges; needs iterations, can soften the outline. |
| **xBR / xBRZ / Super-xBR / Scale2x / HQx** | rule-based, edge-directed pixel-art scalers | Invent edge shapes; best on sprites with clear pixel-art intent, worst on silhouettes and text. |
| **NNEDI3, Anime4K/waifu2x (CNN)** | edge-directed or learned upscalers | They reconstruct edges from training data; on this flat art they hallucinate detail and are much heavier. |

Closest named relatives of the owner's pipeline are **Nohalo + median** itself (a GIMP workflow) and
**Nohalo + bilateral/guided** (a softer, more "photographic" variant). The median is the simplest of the
edge-preserving smoothers and the one that preserves flat colour regions best, which is why it fits this
art. The port therefore keeps NoHalo + median rather than replacing it with a learned upscaler.

## Sources

- N. Robidoux, M. Gong, J. Cupitt, A. Turcotte, K. Martinez, *CPU, SMP and GPU implementations of Nohalo
  level 1, a fast co-convex antialiasing image resampler*, C3S2E '09.
- GEGL, `gegl/buffer/gegl-sampler-nohalo.c` and `operations/common/median-blur.c` (LGPL-3.0-or-later).
- GIMP 3.2 Image > Scale Image (NoHalo) and Filters > Blur > Median Blur (radius, percentile, alpha
  percentile).
