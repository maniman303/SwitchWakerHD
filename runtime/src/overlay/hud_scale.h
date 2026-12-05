// The physical width of the TV picture as last presented (in pixels). The code mods' smoothed layout pictures are
// downscaled to the size the HUD draws them at (the expanded minimap panel is 300 of the HUD's 1280 units), instead
// of leaving that to the GPU's mip selection; guest_hud.cpp and overlay.cpp set it.
#pragma once
#include <atomic>

namespace overlay::hud_scale {

inline std::atomic<float> tv_pixels_wide{0};

}  // namespace overlay::hud_scale
