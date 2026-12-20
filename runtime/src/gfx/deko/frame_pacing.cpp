// SwitchWakerHD (issue #23): hardware presentation timing.
//
// Vsync and front/back-buffer selection belong to NWindow. dkSwapchainSetSwapInterval reaches
// nwindowSetSwapInterval, and dkQueueAcquireImage waits on the compositor's buffer-release fence.
// There is deliberately no display event thread, software vblank clock, GPU timing report or swap index here:
// this module only chooses the hardware interval for the game's current target rate.
#include "frame_pacing.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>

#include "gx2/gx2.h"
#include "runtime.h"

namespace interp { uint32_t effective_swap_interval(uint32_t game); uint32_t vsync_granule_ticks(); }

namespace frame_pacing {
namespace {
std::atomic<int> g_mode{[] {
    const char* e = getenv("WWHD_DK_PACING");
    return e ? std::clamp(atoi(e), 0, 1) : 1;  // hardware interval 2 at 30 fps by default (#23)
}()};
std::atomic<bool> g_present_pacing{false};
}  // namespace

int mode() { return g_mode.load(std::memory_order_relaxed); }
void set_mode(int m) {
    m = std::clamp(m, 0, 1);
    if (g_mode.exchange(m) != m)
        LOG("[dk] hardware swap interval mode %d: %s", m, m ? "the game's (2 at 30 fps)" : "1 (as before #23)");
}

bool present_pacing() { return g_present_pacing.load(std::memory_order_relaxed); }
void set_present_pacing(bool on) {
    if (g_present_pacing.exchange(on, std::memory_order_relaxed) != on)
        LOG("[dk] 30 fps present pacing %s (Dev tab)", on ? "on" : "off");
}

uint32_t swap_interval() {
    // Normal play stays hardware-vsynced. At 30 fps the guest's interval 2 holds each frame for two
    // refreshes; interpolation / true 60 already reduces the effective interval to one. Uncapped mode
    // keeps the minimum synchronized interval.
    if (!mode() || gx2::uncapped() || interp::vsync_granule_ticks() <= 2) return 1;
    return std::clamp<uint32_t>(interp::effective_swap_interval(gx2::swap_interval()), 1, 2);
}

}  // namespace frame_pacing
