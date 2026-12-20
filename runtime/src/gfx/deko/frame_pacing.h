// SwitchWakerHD (issue #23): select the NWindow hardware swap interval.
// NWindow/deko3d own vsync and buffer swapping; this module only maps the game's target rate to the
// compositor's swap interval (2 at 30 fps; 1 with frame interpolation / true 60).
// Pacing mode (WWHD_DK_PACING=n at boot, debug command "pacing [0|1]"):
//   0: swap interval 1 (the behaviour before #23)
//   1 (the default): the game's interval
#pragma once

#include <cstdint>

namespace frame_pacing {
uint32_t swap_interval();
int mode();
void set_mode(int m);
// 30 fps present pacing grid (backend.cpp pace_present): off by default, Dev tab switch (saved)
bool present_pacing();
void set_present_pacing(bool on);
}  // namespace frame_pacing
