#pragma once
#include "game_layouts.h"

namespace game_layouts {
// The owner's smoothed-picture recipe (docs/pixel-art-upscaling.md): a NoHalo upscale to `target` pixels on the long
// side (Nohalo level 1, ported from GEGL/Robidoux), then GIMP's median blur: circle radius 6, percentile 50, alpha
// percentile 50. The picture is returned as it is when it is already that large.
Image nohalo_median(const Image& image, uint32_t target);
}  // namespace game_layouts
