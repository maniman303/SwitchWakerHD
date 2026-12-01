// Built-in mod "Radial screen blur" (Switch/deko3d only, on by default).
//
// When the game turns on its mDoGph frame blur (tree cuts, the Swift Sail, boss attacks), the
// deko3d renderer replaces the previous-frame overlay with a current-frame radial blur: the center
// stays sharp and the blur grows toward the screen edges. The rate byte 0x101F4826 is used as the
// original overlay's alpha (0..255), so the requested intensity is preserved.
//
// The guest side is the existing 02732D3C function hook (runtime/src/interp_fx.cpp): it posts the
// request and calls the original pass with a zero rate, which keeps scene pass 13 fresh without the
// previous-frame blend. The renderer consumes the request at the HUD switch, or at the frame end if
// no HUD switch came.
//
// Start-up / test switch: WWHD_MOD_RADIAL_BLUR=0 turns it off; WWHD_MOD_RADIAL_BLUR_STRENGTH=0..10 sets
// the strength. Saved as mod.radial-screen-blur.enabled and .strength (mods/manager.cpp, .strength in the
// mod settings page; Switch only).
#include <algorithm>
#include <atomic>
#include <cstdlib>

#include "mods.h"
#include "runtime.h"

namespace mods {
namespace {
std::atomic<bool> g_radial_blur{[] {
    const char* e = getenv("WWHD_MOD_RADIAL_BLUR");
    return !e || atoi(e) != 0;
}()};
// 0..10, the mod settings slider: 5 is the first version's strength, 7.5 the default, 10 twice as strong.
std::atomic<float> g_radial_strength{[] {
    const char* e = getenv("WWHD_MOD_RADIAL_BLUR_STRENGTH");
    return std::clamp(e ? (float)atof(e) : 7.5f, 0.0f, 10.0f);
}()};
std::atomic<int> g_request{0};
}  // namespace

bool radial_blur() { return g_radial_blur.load(std::memory_order_relaxed); }
void set_radial_blur(bool on) {
    if (g_radial_blur.exchange(on, std::memory_order_relaxed) != on) {
        if (!on) g_request.store(0, std::memory_order_relaxed);
        LOG("[mods] radial screen blur %s", on ? "on" : "off");
    }
}
float radial_blur_strength() { return g_radial_strength.load(std::memory_order_relaxed); }
void set_radial_blur_strength(float value) {
    g_radial_strength.store(std::clamp(value, 0.0f, 10.0f), std::memory_order_relaxed);
}
// the shader's mask multiplier: 0 (no blur) .. 2 (twice the first version's strength)
float radial_blur_gain() { return radial_blur_strength() * 0.2f; }
// render thread: the game asked for a frame blur this pass (0..255)
void radial_blur_request(int strength) {
    if (!radial_blur()) return;
    if (strength < 0) strength = 0;
    if (strength > 255) strength = 255;
    g_request.store(strength, std::memory_order_relaxed);
}
int radial_blur_peek() { return g_request.load(std::memory_order_relaxed); }
void radial_blur_clear() { g_request.store(0, std::memory_order_relaxed); }
}  // namespace mods
