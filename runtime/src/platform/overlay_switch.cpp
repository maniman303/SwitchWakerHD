// SwitchWakerHD (this fork): the settings overlay's Switch parts, registered through overlay::ext
// (overlay_switch.h).
#include "overlay_switch.h"

#include <switch.h>

#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <atomic>
#include <mutex>

#include "imgui.h"
#include "guest_addr.h"
#include "../gfx/shadow_distance.h"
#include "../gfx/shadow_fit.h"
#include "../gfx/switch_renderer.h"
#include "../gfx/deko/frame_pacing.h"
#include "../build_info.h"
#include "../input.h"
#include "../interp.h"
#include "../mods/game_settings.h"
#include "../mods/mods.h"
#include "../mods/warps.h"
#include "../motion/motion.h"
#include "../hle/olv_park.h"
#include "../input_map.h"
#include "../overlay/extensions.h"
#include "../overlay/release_gate.h"
#include "../overlay/hostui.h"
#include "../overlay/overlay.h"
#include "../frame_profile.h"
#include "../render_prof.h"
#include "../report_header.h"
#include "../rumble.h"
#include "../runtime.h"
#include "../screen_mode.h"
#include "background_shaders_switch.h"
#include "debug_switch.h"
#include "input_switch.h"  // input::prompt_text with the game's request (the firmware keyboard)
#include "prepare_graphics_switch.h"
#include "settings_switch.h"
#include "shader_wait_switch.h"
#include "../menu_i18n.h"
#include "ui_text_switch.h"
#include "update_notice_switch.h"
#include "video_clips_switch.h"

namespace overlay_switch {
namespace {
using overlay::set_open;

// the overlay's widgets (overlay.cpp keeps its own in an unnamed namespace): the same look
double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void help(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", text);
}
void heading(const char* text) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.95f, 0.85f, 1.0f));
    ImGui::SeparatorText(text);
    ImGui::PopStyleColor();
}
void note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void note(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.70f, 0.78f, 0.84f, 1.0f));
    ImGui::TextWrappedV(fmt, ap);
    ImGui::PopStyleColor();
    va_end(ap);
}
void warn(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void warn(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.80f, 0.35f, 1.0f));
    ImGui::TextWrappedV(fmt, ap);
    ImGui::PopStyleColor();
    va_end(ap);
}
bool radio(const char* label, bool active, bool enabled = true) {
    ImGui::BeginDisabled(!enabled);
    bool clicked = ImGui::RadioButton(label, active) && !active;
    ImGui::EndDisabled();
    return clicked;
}
// a radio button whose own tooltip says what that choice does
bool radio_tip(const char* label, bool active, const char* tip, bool enabled = true) {
    const bool clicked = radio(label, active, enabled);
    help(tip);
    return clicked;
}
bool check(const char* label, bool value, bool* out, bool enabled = true) {
    ImGui::BeginDisabled(!enabled);
    bool v = value;
    bool changed = ImGui::Checkbox(label, &v);
    ImGui::EndDisabled();
    *out = v;
    return changed;
}
// a widget's label in the player's language with a fixed ImGui id, so the id does not change with the language
std::string lbl(const char* text, const char* id) { return std::string(text) + "##" + id; }
// motion::status() (upstream's English) in the player's language; a text not known here stays as it is
std::string gyro_status() {
    const ui_text::MenuTexts& m = ui_text::menu();
    std::string s = motion::status();
    static const std::string kStick = " The right stick is pushed: the game ignores the gyro until it is released.";
    const bool stick = s.size() > kStick.size() && s.compare(s.size() - kStick.size(), kStick.size(), kStick) == 0;
    if (stick) s.resize(s.size() - kStick.size());
    const char* t = s == "Receiving motion." ? m.gyroReceiving
                    : s.rfind("Receiving motion; calibrating", 0) == 0 ? m.gyroCalibrating
                    : s == "A controller with a gyro is connected, no motion yet." ? m.gyroNoMotion
                    : s.rfind("No connected controller has a gyro", 0) == 0 ? m.gyroNone
                    : s.rfind("Gyro off", 0) == 0 ? m.gyroOff
                                                  : nullptr;
    if (!t) return motion::status();
    return std::string(t) + (stick ? m.gyroStick : "");
}
// the gyro settings, saved as the Controls tab saves them (overlay.cpp save_gyro)
void save_gyro(const motion::Settings& g) {
    hostui::post([g] {
        motion::set_settings(g);
        for (const char* k : motion::kKeys) hostui::set(k, motion::value_of(g, k));
    });
}
// "Show developer options" (Dev tab): the Dev tab appears; saved as switchDevOptions, off by
// default. Only the menu: a debug server that is running keeps running either way.
std::atomic<int> g_dev{-1};  // -1: not read yet
}  // namespace

bool dev_options() {
    int v = g_dev.load(std::memory_order_relaxed);
    if (v < 0) {
        std::string s;
        v = hostui::get(switch_settings::kKeyDevOptions, s) && s == "1" ? 1 : 0;
        g_dev.store(v, std::memory_order_relaxed);
    }
    return v == 1;
}
void set_dev_options(bool on) {
    g_dev.store(on ? 1 : 0, std::memory_order_relaxed);
    hostui::post([on] { hostui::set(switch_settings::kKeyDevOptions, on ? "1" : "0"); });
}
namespace {
}  // namespace

// Warp (mods/warps.h): the game's own scene change to the chosen stage, room and spawn point. The list stays
// hidden until the player ticks the box (not saved: it is off again at every start); the debug server's
// `warp` command does not need it.
void tab_warp() {
    const ui_text::MenuTexts& tx = ui_text::menu();
    static bool unlocked = false;
    warn("%s", tx.warpWarning);
    bool v;
    if (check(lbl(tx.warpUnlock, "warpunlock").c_str(), unlocked, &v)) unlocked = v;
    if (!unlocked) return;
    const char* cur = reinterpret_cast<const char*>(mem::ptr(GD(0x1046F0B0) + 0x5134));  // the start stage
    note(tx.warpNowIn, cur, mods::warp_pending() ? tx.warpPending : "");
    auto go = [](const mods::Warp& w) {
        mods::request_warp(w.stage, w.room, w.point);
        set_open(false);  // the game takes over: fade, load, spawn
    };
    heading(tx.warpMain);
    for (const mods::Warp& w : mods::kMainWarps) {
        char label[96];
        snprintf(label, sizeof label, "%s##main%s%d", w.label, w.stage, w.room);
        if (ImGui::Selectable(label)) go(w);
    }
    heading(tx.warpAll);
    for (const mods::Warp& w : mods::kAllWarps) {
        char label[96];
        int n = snprintf(label, sizeof label, tx.warpRoomPoint, w.stage, w.room, w.point);
        if (n >= 0 && size_t(n) < sizeof label) snprintf(label + n, sizeof label - size_t(n), "##all");
        if (ImGui::Selectable(label)) go(w);
    }
}

// ---- tabs (registered in register_ext, in this order): Picture, Controls, then Warp and
// Developer (hidden until "Show developer options" is ticked)

// Picture: resolution per mode, colours and effects
void tab_picture() {
    using namespace switch_settings;
    const ui_text::MenuTexts& tx = ui_text::menu();
    // first, as the most useful thing here: it removes the black or late-appearing effects of places seen the first
    // time. One text, below its button (in the game's language, ui_text_switch.cpp); the button says where a sweep stands
    if (prepare_graphics::ui_section()) set_open(false);  // platform/prepare_graphics_ui_switch.cpp
    // one picture profile per mode (as SwitchWaker): the one shown starts as the active mode's
    heading(tx.resolution);
    static int edit = -1;
    const int active = active_mode();
    if (edit < 0) edit = active;
    for (int m = 0; m < kModes; m++) {
        if (m) ImGui::SameLine();
        std::string label = m == kDocked ? tx.docked : tx.handheld;
        if (m == active) label += tx.active;
        if (radio(lbl(label.c_str(), kDocked == m ? "docked" : "handheld").c_str(), edit == m)) edit = m;
    }
    help(tx.modeHelp);
    const ResProfile rp = res_profile(edit);
    static const float scales[] = {1.0f, 1.25f, 1.5f};  // (a saved 0.75 still applies; the menu no longer offers it)
    static const char* const names[] = {"1x  (1280x720)", "1.25x  (1600x900)", "1.5x  (1920x1080)"};
    for (int i = 0; i < 3; i++) {
        if (i) ImGui::SameLine();
        const float s = scales[i];
        if (radio(names[i], std::fabs(rp.scale - s) < 0.01f))
            hostui::post([m = edit, rp, s] { set_res_profile(m, {s, rp.dynamic}); });
    }
    bool dyn;
    if (check(lbl(tx.dynamicRes, "dynres").c_str(), rp.dynamic, &dyn))
        hostui::post([m = edit, rp, dyn] { set_res_profile(m, {rp.scale, dyn}); });
    help(tx.dynamicResHelp);
    if (edit != active) note("%s", edit == kDocked ? tx.appliesDocked : tx.appliesHandheld);
    else note(tx.resNow, gfxsw::dynamic_res_scale());

    heading(tx.colours);
    gfxsw::PictureGrade g = gfxsw::picture_grade_now();
    bool changed = false, done = false;
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    changed |= ImGui::SliderFloat(lbl(tx.exposure, "exposure").c_str(), &g.exposure, 0.5f, 1.5f, "%.2f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    help(tx.exposureHelp);
    changed |= ImGui::SliderFloat(lbl(tx.contrast, "contrast").c_str(), &g.contrast, 0.5f, 2.0f, "%.2f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    changed |= ImGui::SliderFloat(lbl(tx.saturation, "saturation").c_str(), &g.saturation, 0.0f, 2.0f, "%.2f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    changed |= ImGui::SliderFloat(lbl(tx.gamma, "gamma").c_str(), &g.gamma, 0.5f, 2.0f, "%.2f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    help(tx.gammaHelp);
    ImGui::PopItemWidth();
    if (changed) gfxsw::set_picture_grade(g);
    if (ImGui::Button(lbl(tx.originalColours, "origcolours").c_str())) {
        gfxsw::set_picture_grade(gfxsw::PictureGrade{});
        done = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(lbl(tx.vivid, "vivid").c_str())) {
        gfxsw::set_picture_grade(gfxsw::PictureGrade{0.85f, 1.3f, 1.1f, 1.0f});
        done = true;
    }
    if (done) hostui::post([] { save_picture(); });
    {
        // texture sharpness at an angle: 1x (off, the default) to 16x; saved as switchAnisoLevel
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tx.anisoLabel);
        const int cur = gfxsw::aniso_level();
        for (int n : {1, 2, 4, 8, 16}) {
            ImGui::SameLine();
            char label[16];
            snprintf(label, sizeof label, "%dx##aniso", n);
            if (radio_tip(label, cur == n, n == 1 ? tx.anisoOffTip : tx.anisoTip)) {
                gfxsw::set_aniso_level(n);
                hostui::post([n] { hostui::set(kKeyAnisoLevel, aniso_level_setting(n)); });
            }
        }
    }
    {
        bool v;
        if (check(lbl(tx.fxaa, "fxaa").c_str(), gfxsw::fxaa(), &v)) {
            gfxsw::set_fxaa(v);
            hostui::post([v] { hostui::set(kKeyFxaa, v ? "1" : "0"); });
        }
        help(tx.fxaaHelp);
    }
    {
        bool v;
        if (check(lbl(tx.bloom, "bloom").c_str(), gfxsw::bloom(), &v)) {
            gfxsw::set_bloom(v);
            hostui::post([v] { hostui::set(kKeyBloom, v ? "1" : "0"); });
        }
        help(tx.bloomHelp);
    }
    {
        bool v;
        if (check(lbl(tx.blur, "blur").c_str(), gfxsw::distance_blur(), &v)) {
            gfxsw::set_distance_blur(v);
            hostui::post([v] { hostui::set(kKeyDistanceBlur, v ? "1" : "0"); });
        }
        help(tx.blurHelp);
    }
    {
        bool v;
        if (check(lbl(tx.fsr, "fsr").c_str(), gfxsw::fsr(), &v)) {
            gfxsw::set_fsr(v);
            hostui::post([v] { hostui::set(kKeyFsr, v ? "1" : "0"); });
        }
        help(tx.fsrHelp);
    }
    {
        // the shadow maps' size (gfxsw::shadow_scale); saved as switchShadowScale ("0.5", "1" the default, or "2")
        const float cur = gfxsw::shadow_scale();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tx.shadowLabel);
        struct Q { float f; const char* label; const char* tip; const char* id; };
        const Q quals[] = {{0.5f, tx.shadowFast, tx.shadowFastTip, "shadowq0"},
                           {1.0f, tx.shadowOriginal, tx.shadowOriginalTip, "shadowq1"},
                           {2.0f, tx.shadowHigh, tx.shadowHighTip, "shadowq2"}};
        for (const Q& q : quals) {
            ImGui::SameLine();
            if (radio_tip(lbl(q.label, q.id).c_str(), std::fabs(cur - q.f) < 0.01f, q.tip)) {
                gfxsw::set_shadow_scale(q.f);
                hostui::post([f = q.f] { hostui::set(kKeyShadowScale, f < 1 ? "0.5" : f > 1 ? "2" : "1"); });
            }
        }
    }
    {
        // the cascades' details: Default, Continuous, Continuous+ or Detailed (the last three render the
        // maps larger); saved as switchShadowDistance
        const int cur = gfxsw::shadow_distance();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tx.shadowDetailsLabel);
        struct Q { int mode; const char* label; const char* tip; const char* id; };
        const Q quals[] = {{render::kShadowDistanceDefault, tx.shadowDetailsDefault, tx.shadowDetailsDefaultTip, "shadowd0"},
                           {render::kShadowDistanceContinuous, tx.shadowDetailsContinuous, tx.shadowDetailsContinuousTip, "shadowd3"},
                           {render::kShadowDistanceContinuousPlus, tx.shadowDetailsContinuousPlus, tx.shadowDetailsContinuousPlusTip, "shadowd1"},
                           {render::kShadowDistanceDetailed, tx.shadowDetailsDetailed, tx.shadowDetailsDetailedTip, "shadowd2"}};
        for (const Q& q : quals) {
            ImGui::SameLine();
            if (radio_tip(lbl(q.label, q.id).c_str(), cur == q.mode, q.tip)) {
                gfxsw::set_shadow_distance(q.mode);
                hostui::post([m = q.mode] { hostui::set(kKeyShadowDistance, render::shadow_distance_name(m)); });
            }
        }
    }
    {
        // shadow filtering: how many compares the sun shadow mask makes per pixel, two texels apart on each
        // axis, one tap wider per level (0 = the game's own lookup); saved as switchShadowFiltering
        const int cur = gfxsw::shadow_filtering();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tx.shadowFilteringLabel);
        struct Q { int level; const char* label; const char* id; };
        const Q quals[] = {{0, tx.shadowFilteringOff, "shadowf0"}, {1, tx.shadowFilteringLow, "shadowf1"},
                           {2, tx.shadowFilteringMedium, "shadowf2"}, {3, tx.shadowFilteringHigh, "shadowf3"},
                           {4, tx.shadowFilteringVeryHigh, "shadowf4"}, {5, tx.shadowFilteringExtreme, "shadowf5"}};
        for (const Q& q : quals) {
            ImGui::SameLine();
            if (radio(lbl(q.label, q.id).c_str(), cur == q.level)) {
                gfxsw::set_shadow_filtering(q.level);
                hostui::post([l = q.level] { hostui::set(kKeyShadowFiltering, std::to_string(l)); });
            }
        }
        help(tx.shadowFilteringHelp);
    }
    {
        // ambient occlusion on (the game's own look, the default) or off; saved as switchAmbientOcclusion
        bool on;
        if (check(lbl(tx.ao, "ao").c_str(), !gfxsw::skip_ao(), &on)) {
            gfxsw::set_skip_ao(!on);
            hostui::post([on] { hostui::set(kKeyAmbientOcclusion, on ? "1" : "0"); });
        }
        help(tx.aoHelp);
    }
    heading(tx.fpsHeading);
    const char* const modes[] = {tx.fpsOff, tx.fpsRate, tx.fpsLoad};
    const int fm = gfxsw::fps_overlay_mode();
    const int shown = dev_options() || fm == 2 ? 3 : 2;  // "and load" is a diagnostic: with developer options
    for (int i = 0; i < shown; i++) {
        if (i) ImGui::SameLine();
        const char* const tips[] = {tx.fpsOffTip, tx.fpsRateTip, tx.fpsLoadTip};
        char id[8];
        snprintf(id, sizeof id, "fps%d", i);
        if (radio_tip(lbl(modes[i], id).c_str(), fm == i, tips[i])) {
            gfxsw::set_fps_overlay_mode(i);
            hostui::post([i] { hostui::set(kKeyFpsCounter, std::to_string(i)); });
        }
    }
    help(tx.fpsHelp);
    {
        // (#38) video clips: the Capture button held records the last 30 s; 96 MiB of memory, off by default
        heading(tx.clipsHeading);
        const video_clips::Availability a = video_clips::availability();
        bool on;
        if (check(lbl(tx.clips, "clips").c_str(), video_clips::enabled(), &on, a == video_clips::Availability::kAvailable))
            hostui::post([on] { video_clips::set_enabled(on); });
        help(tx.clipsHelp);
        if (a == video_clips::Availability::kNotApplication) note("%s", tx.clipsNotApplication);
        else if (a == video_clips::Availability::kOtherTitle) note("%s", tx.clipsOtherTitle);
        else if (a == video_clips::Availability::kUnsupported) note("%s", tx.clipsUnsupported);
        else if (video_clips::failed()) warn("%s", tx.clipsFailed);
        else if (video_clips::recording() && !video_clips::enabled()) note("%s", tx.clipsKeptUntilRestart);
    }
    heading(tx.experimental);
    warn("%s", tx.experimentalWarn);
    {
        // the upstream 60 fps modes (the screen is 60 Hz: 60 fps only)
        const int m = interp::mode();
        auto choose = [](int mode) {
            hostui::post([mode] {
                if (mode == 1) interp::set_fps(60);
                interp::set_mode(mode);
                LOG("[interp] frame rate mode from the Switch tab: %s (not saved)", interp::mode_name());
            });
        };
        if (radio_tip(lbl(tx.fps30, "interp0").c_str(), m == 0, tx.fps30Tip)) choose(0);
        ImGui::SameLine();
        if (radio_tip(lbl(tx.fpsInterp, "interp1").c_str(), m == 1, tx.fpsInterpTip)) choose(1);
        ImGui::SameLine();
        if (radio_tip(lbl(tx.fpsTrue60, "interp2").c_str(), m == 2, tx.fpsTrue60Tip)) choose(2);
        help(tx.fpsModesHelp);
        if (m == 1) {
            bool paced;
            if (check(lbl(tx.keepSpeed, "paced").c_str(), interp::paced_interpolation(), &paced, !getenv("WWHD_INTERP_PACED")))
                hostui::post([paced] {
                    interp::set_paced_interpolation(paced);
                    LOG("[interp] keep game speed from the Switch tab: %s (not saved)", paced ? "on" : "off");
                });
            help(tx.keepSpeedHelp);
            if (float share = interp::paced_drawn_share(); share >= 0)
                note(tx.drawnLately, share * 100.0f);
        }
    }
}

// Controls: stick tuning, rumble and gyro aiming
void tab_controller() {
    const ui_text::MenuTexts& tx = ui_text::menu();
    // Switch uses this tab instead of the desktop Controls page. Keep the shared mapping persistence:
    // input_map::set_current saves controls.json and immediately updates the game's controller filter.
    heading("Sticks");
    // one length for the dead zone and the rumble strength sliders: half of the width the dead zone
    // slider takes by default (it filled the page before)
    const float slider_width = ImGui::CalcItemWidth() * 0.5f;
    {
        input_map::Mapping m = input_map::current();
        float deadzone = m.deadzone * 100.0f;
        ImGui::SetNextItemWidth(slider_width);
        if (ImGui::SliderFloat(lbl("Stick dead zone", "stick_deadzone").c_str(), &deadzone, 0.0f, 90.0f, "%.0f%%")) {
            m.deadzone = deadzone / 100.0f;
            input_map::set_current(m);
        }
        help("Default: 15%. Ignores a circular resting-stick area on both sticks; deflection outside it is rescaled.");
    }

    // the controller's motors follow the game's rumble requests (input_switch.cpp update_rumble; saved as
    // "rumble" as on the desktop)
    heading(tx.rumbleHeading);
    {
        bool v;
        if (check(lbl(tx.rumble, "rumble").c_str(), rumble::enabled(), &v)) {
            rumble::set_enabled(v);
            hostui::post([v] { hostui::set("rumble", v ? "1" : "0"); });
        }
        help(tx.rumbleHelp);
        // the share of the game's own strength the motors run at (100%: as the game asks; 50% on a fresh install)
        ImGui::BeginDisabled(!rumble::enabled());
        float pct = rumble::strength() * 100.0f;
        ImGui::SetNextItemWidth(slider_width);
        if (ImGui::SliderFloat(lbl(tx.rumbleStrength, "rumblestrength").c_str(), &pct, 0.0f, 100.0f, "%.0f%%",
                               ImGuiSliderFlags_AlwaysClamp)) {
            const float share = std::round(pct) / 100.0f;
            if (share != rumble::strength()) {
                rumble::set_strength(share);
                hostui::post([share] { game_settings::set_rumble_strength(share); });  // saved (one SD write a step)
            }
        }
        ImGui::EndDisabled();
        help(tx.rumbleStrengthHelp);
    }

    // gyro aiming with the controller's own motion sensors (input_switch.cpp feeds motion.h); the
    // Cemuhook and mouse sources of the desktop Controls tab make no sense on the console
    heading(tx.gyroHeading);
    {
        motion::Settings g = motion::settings(), before = g;
        bool v;
        if (check(lbl(tx.gyroAim, "gyroaim").c_str(), g.source == motion::kController, &v))
            g.source = v ? motion::kController : motion::kOff;
        help(tx.gyroAimHelp);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(tx.turnBy);
        const char* const axes[] = {tx.axisPlayer, tx.axisYaw, tx.axisRoll};
        static_assert(sizeof axes / sizeof axes[0] == motion::kAxisModeCount, "a name per axis mode");
        for (int a = 0; a < motion::kAxisModeCount; a++) {
            ImGui::SameLine();
            if (radio(lbl(axes[a], motion::axis_id(a)).c_str(), g.tuning.axis == a)) g.tuning.axis = a;
        }
        help(tx.axisHelp);
        const float lo = motion::Tuning::kMinSensitivity, hi = motion::Tuning::kMaxSensitivity;
        ImGui::SetNextItemWidth(220);
        ImGui::SliderFloat(lbl(tx.sensX, "sensx").c_str(), &g.tuning.sensitivity_x, lo, hi, "%.2fx", ImGuiSliderFlags_Logarithmic);
        ImGui::SameLine(0, 16);
        if (check(lbl(tx.invert, "gyrox").c_str(), g.tuning.invert_x, &v)) g.tuning.invert_x = v;
        ImGui::SetNextItemWidth(220);
        ImGui::SliderFloat(lbl(tx.sensY, "sensy").c_str(), &g.tuning.sensitivity_y, lo, hi, "%.2fx", ImGuiSliderFlags_Logarithmic);
        ImGui::SameLine(0, 16);
        if (check(lbl(tx.invert, "gyroy").c_str(), g.tuning.invert_y, &v)) g.tuning.invert_y = v;
        if (ImGui::Button(lbl(tx.defaultSens, "defsens").c_str()))
            g.tuning.sensitivity_x = g.tuning.sensitivity_y = motion::Tuning::kDefaultSensitivity;
        ImGui::SameLine();
        if (ImGui::Button(lbl(tx.recalibrate, "recal").c_str())) motion::recalibrate();
        help(tx.recalibrateHelp);
        ImGui::TextUnformatted(gyro_status().c_str());
        if (!(g == before)) save_gyro(g);
    }
    heading(tx.menuHeading);
    note("%s", tx.menuNote);
}

// Developer: tests and diagnostics, none of it for normal play
void tab_developer() {
    using namespace switch_settings;
    // (what a player sees is in their language; the options behind the checkbox are for developers, in English)
    const ui_text::MenuTexts& tx = ui_text::menu();
    // updates (update_notice_switch.h): for every player, before the developer options
    heading(tx.updateHeading);
    {
        bool on;
        if (check(lbl(tx.updateCheck, "updatecheck").c_str(), update_notice::check_enabled(), &on))
            update_notice::set_check_enabled(on);
        help(tx.updateCheckHelp);
        const update_notice::Info u = update_notice::info();
        char line[512];
        switch (u.state) {
        case update_notice::State::kNewer:
            snprintf(line, sizeof line, tx.updateNewer, u.latest.c_str(), u.current.c_str());
            warn("%s", line);
            break;
        case update_notice::State::kUpToDate:
            snprintf(line, sizeof line, tx.updateCurrent, u.current.c_str());
            note("%s", line);
            break;
        case update_notice::State::kChecking: note("%s", tx.updateChecking); break;
        case update_notice::State::kFailed:
            snprintf(line, sizeof line, tx.updateFailed, u.detail.c_str());
            note("%s", line);
            break;
        case update_notice::State::kDevBuild: note("%s", tx.updateDevBuild); break;
        case update_notice::State::kOff: note("%s", tx.updateOff); break;
        case update_notice::State::kIdle: break;
        }
    }
    ImGui::Spacing();
    warn("%s", tx.devWarn);
    bool dev;
    if (check(lbl(tx.devShow, "devshow").c_str(), dev_options(), &dev)) set_dev_options(dev);
    help(tx.devShowHelp);
    if (!dev_options()) return;
    heading("Debug server");
    {
        // the saved choice (read at start, debug_switch.cpp), not whether the server runs now
        static int saved = -1;
        if (saved < 0) {
            std::string v;
            saved = hostui::get(kKeyDebugServer, v) && v == "1" ? 1 : 0;
        }
        bool v;
        if (check("Debug server (network)", saved == 1, &v)) {
            saved = v ? 1 : 0;
            hostui::post([v] { hostui::set(kKeyDebugServer, v ? "1" : "0"); });
        }
        help("Development only. From the next start, the game listens on port 6543 of the local network\n"
             "for tools/switch/wwhd_debug.py (logs, files, screenshots, warps, restart), with NO password:\n"
             "anyone on the same network can use it. Leave it off otherwise. See docs/debug-server.md.");
        if (debug_switch::running()) note("Running now on port %d.", debug_switch::port());
        if ((saved == 1) != debug_switch::running()) note("Applies at the next start.");
    }
    heading("Shadows (A/B test)");
    {
        // (docs/shadow-middle-pass-plan.md, 4 A) the middle/actor cascades' mode 2 crop side; debug server: shadowfit.
        // Not saved: quantize is in again at the next start. Only while Shadow filtering is on (any level but 0).
        const int cur = gfxsw::shadow_fit();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Middle and actor shadow crop side");
        static const char* const names[] = {"Off##shfit", "Quantize##shfit", "Tight##shfit"};
        static const char* const tips[] = {
            "The game's own crop side, recomputed from the camera every shadow pass (the A/B's other arm).",
            "Holds the game's own square (the frustum slice's diagonal) for a stretch: a windowed peak on a\n"
            "ladder. Less boil, but the map still covers the diagonal, not just what the crop needs.",
            "Holds the slice's footprint instead of its diagonal (the square only has to contain the slice, not\n"
            "its 3D diagonal), so the middle and actor maps get about a third more texels a unit of area. The\n"
            "denser of the two holds.",
        };
        for (int m = 0; m < 3; m++) {
            if (m) ImGui::SameLine();
            if (radio_tip(names[m], cur == m, tips[m])) gfxsw::set_shadow_fit(m);
        }
        help("Only while Picture > Shadow filtering is on (any level but 0, which is its default): the hold is the\n"
             "widened lookup's companion, and with the game's own lookup the game's own crop stays. The near pass\n"
             "(cascade 0) is never touched. Applies from the next shadow pass. Not saved.");
        if (gfxsw::shadow_fit() != render::kShadowFitOff && !gfxsw::shadow_fit_active())
            note("Inactive: Picture > Shadow filtering is off.");
    }
    static const char* const optNames[] = {
        "Skip unchanged fixed state", "Shadow draws without the pixel shader", "Cache textures of shared surfaces",
        "Keep vertex layouts", "Submit every 1024 draws", "Render profiler (slower)", "Prefetch shader data",
        "Skip unchanged target/state registers", "Skip the TV picture (Off-TV Play)", "Target memo by state words",
        "Vertex copies on a copy thread", "Recent draw caches", "Same-state draw runs", "Replay same-state draws",
        "Replay continuations directly", "Larger lookup tables", "Fast register writes"};
    static_assert(sizeof optNames / sizeof optNames[0] == gfxsw::kDrawOpts, "a name per switch");
    static const char* const optWhat[] = {
        "Skips setting the GPU's fixed state (blend, depth, culling) again when a draw's is the same as the last.",
        "Draws that only write depth (shadow maps) run without a pixel shader.",
        "Texture lookups at addresses shared by several surfaces are remembered instead of searched again.",
        "Each vertex shader keeps its vertex layout instead of building it for every draw.",
        "Hands the GPU a batch of draws every 1024 draws instead of every 256: fewer submits, more latency.",
        "The render thread's profiler: counts commands, draws and register changes and logs a [prof] line.\n"
        "Slower while on; its report is what Save performance report writes.",
        "Reads ahead the shader data a draw is about to use, so the memory is already in the cache.",
        "Render targets, fixed state and viewport are looked up again only when their registers changed.",
        "In Off-TV Play the TV picture nobody sees is not drawn (about 1.8 ms of GPU a frame docked).",
        "Remembers the render target of a draw by the words of its state and skips repeats in the same frame.",
        "A helper thread on core 3 copies the game's vertex data for the GPU while the render thread goes on.",
        "Three per-draw caches of the title-screen round: a little-endian index list uploaded as written, a front\n"
        "cache for the program pairs that alternate within a frame, and a shader's packed uniform block rebuilt\n"
        "only when its inputs changed. Off: each falls back to its older path.",
        "Recognizes consecutive draws that differ only in their vertex-shader matrix block (the grass); with\n"
        "Replay on, the following ones are drawn again with only that block changed. Off: the ordinary draw path.",
        "Replays a recognized same-state draw with only its changed block (and support entry) instead of the full\n"
        "draw path. Off: they are recognized but every draw takes the full path (the A/B's middle window).",
        "A replayed continuation copies its one changed block, binds it and draws, instead of planning a 2-piece\n"
        "run (a 16-block scan and a scratch slice per piece). Off: every continuation goes through the planner.",
        "The shader combination table (16k sets x 4 ways instead of 8k x 2) and the texture lookup table\n"
        "(8192 entries instead of 1024): fewer collisions, using the Switch's spare RAM.",
        "A write of GX2 registers breaks a same-state continuation once instead of once per register, and\n"
        "registers with no shader key bits, category or block address are skipped after the copy.",
    };
    static_assert(sizeof optWhat / sizeof optWhat[0] == gfxsw::kDrawOpts, "a text per switch");
    auto opt_switch = [](int i, int column) {
        bool on;
        if (column % 2) ImGui::SameLine(0, 30);
        if (check(optNames[i], gfxsw::draw_opt(i), &on)) {
            gfxsw::set_draw_opt(i, on);
            // the 2026-12-08 optimizations are saved; the older A/B switches are not
            const char* key = i == gfxsw::kOptBigLookup ? kKeyBigLookup
                            : i == gfxsw::kOptRegNoWork ? kKeyRegNoWork : nullptr;
            if (key) hostui::post([key, on] { hostui::set(key, on ? "1" : "0"); });
        }
        help(optWhat[i]);
    };
    heading("Draw optimizations (A/B test)");
    for (int i = 0, column = 0; i < gfxsw::kOptDrawRuns; i++, column++) opt_switch(i, column);
    heading("Grass batching (A/B test)");
    for (int i = gfxsw::kOptDrawRuns, column = 0; i <= gfxsw::kOptDrawDirect; i++, column++) opt_switch(i, column);
    help("Each switch applies from the next draw; the log marks each change with its frame.\n"
         "Not saved: they are on again at the next start. The reused color target is always initialized before its\n"
         "first draw (the flicker fix); WWHD_DK_CLEAR_NEW_TARGETS=0 only for tests.");
    heading("Renderer optimizations (A/B test)");
    {
        bool v;
        const bool able = gfxsw::import_guest_available();
        if (check("Import guest memory for the GPU (zero-copy buffers)", gfxsw::import_guest(), &v, able)) {
            gfxsw::set_import_guest(v);
            hostui::post([v] { hostui::set(kKeyImportGuest, v ? "1" : "0"); });
        }
        help("MEM2 becomes one deko3d block over the game's own memory: vertex, index and uniform\n"
             "binds give the GPU those bytes directly instead of copying them every frame, as the\n"
             "Wii U's GPU read game memory. The game's own cache flushes keep it coherent. Off: the\n"
             "per-frame copies. Not available when the kernel cache operations are not exposed to\n"
             "this process (the log says so); it then stays off.");
    }
    for (int i = gfxsw::kOptBigLookup, column = 1; i < gfxsw::kDrawOpts; i++, column++) opt_switch(i, column);
    help("Both switches here are saved (settings.ini); the other A/B groups above are not.\n"
         "O1 imports guest memory; O3 enlarges the shader and texture lookup tables.");
    heading("Shaders");
    {
        const int cur = gfxsw::shader_compile_threads();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Shader compile threads");
        for (int n = 0; n <= 3; n++) {
            ImGui::SameLine();
            char label[16];
            snprintf(label, sizeof label, n ? "%d##shthr" : "Auto##shthr", n);
            static const char* const tips[] = {
                "Automatic (default): three threads while the picture waits for its shaders (the option below, the\n"
                "start-up), one otherwise.",
                "One thread compiles the shaders the game is waiting for (how it was before the test).",
                "Two threads, always. In play they take about 3 fps while they run.",
                "Three threads, always. In play they take about 3 fps while they run."};
            if (radio_tip(label, cur == n, tips[n])) gfxsw::set_shader_compile_threads(n);
        }
        help("How many threads compile the shaders the game is waiting for (a new place, an item seen for the\n"
             "first time). Applies at once. Not saved.");
    }
    {
        // (#49) a model seen for the first time: wait for its shaders instead of drawing it piece by piece
        const int cur = shader_wait::mode();
        ImGui::TextUnformatted("Draws of a shader still compiling");
        for (int m = 0; m < shader_wait::kModes; m++) {
            if (m) ImGui::SameLine();
            static const char* const tips[] = {
                "Draws of a shader that is still compiling are skipped (as before): the item or clothes appear piece\n"
                "by piece while the shaders compile.",
                "The picture waits for the shaders (a short freeze, only the first time) while an item is shown: Link\n"
                "holding up an item, opening a chest.",
                "As the previous choice, and also in every cutscene, talk and door.",
                "Always waits for the shaders, everywhere (new places freeze for a moment)."};
            if (radio_tip(shader_wait::label(m), cur == m, tips[m])) {
                shader_wait::set_mode(m);
                hostui::post([m] { hostui::set(kKeyShaderWait, std::to_string(m)); });
            }
        }
        help("Issue #49: what a draw does while its shader compiles. Applies at once; saved. The log's\n"
             "[shader-wait] lines say how long it waited.");
    }
    heading("Edge smoothing (test)");
    {
        // (issue #58) not saved: on again at the next start (debug server: hudmark)
        bool v;
        if (check("FXAA at the game's HUD start", gfxsw::fxaa_hud_marks(), &v)) gfxsw::set_fxaa_hud_marks(v);
        help("With Edge smoothing (FXAA) on: the picture is smoothed where the game begins drawing its HUD and menus.\n"
             "Off: where the renderer guesses it from the draws (as before), which a fade or a 2D pass before the HUD\n"
             "can start too early. Nothing changes with FXAA off. Applies from the next frame. Not saved: on again at\n"
             "the next start.");
    }
    heading("Performance tests");
    {
        // not saved: off at the next start (debug server: miiverse; shadowscale and noao are in the Picture tab)
        bool stop;
        if (check("Stop the Miiverse thread", hle_olv::parked(), &stop)) hle_olv::set_parked(stop);
        help("Test: the game's Miiverse thread (Tingle Bottle and Miiverse requests, which always fail here) stops\n"
             "instead of running a step every millisecond. Measured: no change in fps or\n"
             "main-thread time in the four Outset views. Applies at once. Not saved: off at the next start.");
    }
    heading("Frame pacing (test)");
    {
        // (#23) the NWindow swap interval: 2 refreshes a frame at 30 fps, or 1 (as before). Not saved; the debug
        // server's "pacing" sets the same mode, WWHD_DK_PACING in [dev] at start.
        bool hold;
        if (check("Hold each frame for two refreshes", frame_pacing::mode() == 1, &hold))
            frame_pacing::set_mode(hold ? 1 : 0);
        help("On: each frame stays two display refreshes at 30 fps (the default; one at 60 fps or uncapped).\n"
             "Off: each finished frame reaches the display at the next refresh, as before #23, so a frame that\n"
             "finishes early can show for only one refresh. Applies from the next presented frame. Not saved: the\n"
             "game's interval at the next start.");
    }
    heading("Camera (test)");
    {
        // (the smoothed manual camera) not saved: on again at the next start
        bool smooth;
        if (check("Smooth slow camera motion", mods::camera_smooth_angle(), &smooth))
            mods::set_camera_smooth_angle(smooth);
        help("Keeps the fraction of a camera-angle step that the game truncates, so a slow stick moves the camera\n"
             "smoothly instead of not at all (the normal 30 fps path; True 60 has its own carry). Off: the game's\n"
             "truncation (as before). Applies from the next logic step. Not saved: on at the next start.");
    }
    heading("Controller and screen (test)");
    // (Debug: the GamePad view is not offered to players) which Wii U controller the Switch controller is: the game's own control mode must match it (with
    // the Pro Controller chosen here the GamePad lies on the table and sends nothing, system_stubs.cpp)
    {
        // saved as controllerMode. The single screen is fixed at start (switch_settings::apply_at_start): the game's
        // screen mode, its controller picker and its options follow it from the title on (screen_mode.cpp), not in
        // the middle of play. Between the Wii U's own GamePad and Pro Controller the choice applies at once.
        using switch_settings::ControllerMode;
        const bool single = screen_mode::single_screen(), pro = input::pro_controller();
        static int saved = -1;  // the saved choice (ControllerMode)
        if (saved < 0) saved = int(single ? ControllerMode::kSingle : pro ? ControllerMode::kPro : ControllerMode::kGamePad);
        auto choose = [&](ControllerMode m, const char* value) {
            saved = int(m);
            hostui::post([single, m, value] {
                if (!single && m != ControllerMode::kSingle) hostui::set_pro_controller(m == ControllerMode::kPro);
                hostui::set(switch_settings::kKeyControllerMode, value);
            });
        };
        ImGui::TextUnformatted("The controller acts as");
        if (radio_tip("GamePad, single screen", saved == int(ControllerMode::kSingle), "Plays in Off-TV Play from the title screen on: no controller choice, Minus is the item menu.\nTakes effect at the next start.")) choose(ControllerMode::kSingle, "single");
        ImGui::SameLine();
        if (radio_tip("Wii U GamePad", saved == int(ControllerMode::kGamePad), "The game as on the Wii U with the GamePad (TV play, its controller choice). Applies at once\nfrom the Pro Controller choice.")) choose(ControllerMode::kGamePad, "gamepad");
        ImGui::SameLine();
        if (radio_tip("Wii U Pro Controller", saved == int(ControllerMode::kPro), "The game as on the Wii U with the Pro Controller. The GamePad lies on the table and sends nothing.\nApplies at once from the GamePad choice.")) choose(ControllerMode::kPro, "pro");
        help("For testing (not offered to players). GamePad, single screen: play in Off-TV Play from the\n"
             "title screen on, no controller choice, Minus the item menu. Wii U GamePad and Pro Controller:\n"
             "the game as on the Wii U (TV play, its controller choice); between those two the choice applies\n"
             "at once, to or from the single screen from the next start.");
        if ((saved == int(ControllerMode::kSingle)) != single) note("Applies at the next start.");
        // the GamePad screen (items, map), full size instead of the TV picture
        const bool view = gfxsw::gamepad_view();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("The screen shows");
        ImGui::SameLine();
        if (radio_tip("TV picture", !view, "The window shows the TV picture. ZL + ZR + Minus switches between the two while playing.")) gfxsw::set_gamepad_view(false);
        ImGui::SameLine();
        if (radio_tip("GamePad screen", view, "The window shows the GamePad screen (items, map) full size; the touch screen works as the GamePad's.")) gfxsw::set_gamepad_view(true);
        help("ZL + ZR + Minus switches between them while playing. Applies from the next frame. On the GamePad\n"
             "screen the touch screen works as the GamePad's (items, map). With the Pro Controller chosen above,\n"
             "the GamePad picture is drawn only while it is shown (test: what the game puts there in that mode).");
        bool pip = false;
        if (check("GamePad screen in a corner of the TV picture", gfxsw::gamepad_pip(), &pip, !pro))
            hostui::post([pip] { switch_settings::set_gamepad_pip(pip); });
        help("While the TV picture is shown, the GamePad's (items, map) also appears small in the\n"
             "bottom right corner, and the touch screen works inside it. Applies from the next frame. Only with the\n"
             "GamePad chosen above.");
    }
    heading("Diagnostics");
    // the clocks, asked at most once a second (clkrst)
    static double clocks_t = -10;
    static std::string clocks;
    if (now_s() - clocks_t >= 1.0) {
        clocks_t = now_s();
        clocks = gfxsw::clock_report_now();
    }
    if (!clocks.empty()) note("Now: %s (%s).", clocks.c_str(), gpu_profile_status().c_str());
    {
        bool v;
        if (check("Log the main thread's runtime calls", threads::main_sampler(), &v)) {
            threads::set_main_sampler(v);
            hostui::post([v] { hostui::set(kKeyMainSampler, v ? "1" : "0"); });
        }
        help("Every 5 s the log says where the game's main thread spends its time in the runtime ([main] lines).\n"
             "Starts or stops at once; saved: it also starts with the game when on.");
        ImGui::SameLine(0, 30);
        if (check("Log the game threads' CPU use", threads::sched_stats(), &v)) threads::set_sched_stats(v);
        help("Every 5 s the log says each game thread's share of its core ([sched] lines).\n"
             "Applies at once. Not saved: off at the next start.");
    }
    {
        // (frame_profile.h) one [fprof] line every 120 frames: ms/frame per part, aggregated in memory
        bool v;
        if (check("Frame profile", fprof::enabled(), &v)) fprof::set_enabled(v);
        help("Every 120 frames the log gets a [fprof] block: ms/frame for the game's logic, the processes'\n"
             "execute (physics), asset loading, the shadow pass and the game's waits; the renderer's base\n"
             "shapes, shading, shadow draws, other work, present path, GPU wait and command wait; the GPU's\n"
             "own time per pass kind; exact counters per pass (draws, triangles, index bytes, texture binds,\n"
             "barriers, uploads...) and sampled draw-cost percentiles with the slowest draws. Aggregated in\n"
             "memory only: no per-frame trace file. Applies at once. Not saved: off at the next start\n"
             "(WWHD_FRAME_PROFILE=1 turns it on at start).");
        if (fprof::enabled()) {
            if (ImGui::Button("Save frame history")) fprof::request_history_dump();
            help("Writes the last 600 frames (frame time, draws, pass, ms per part) to\n"
                 "sdmc:/switch/wwhd/logs/fprof_history.txt at the next frame. Nothing is written while it runs.");
            const std::string report = fprof::latest_report();
            note("%s", report.empty() ? "The first report comes after 120 frames." : report.c_str());
        }
    }
    {
        bool v;
        if (check("Capture a frame with both sticks clicked", switch_settings::capture_combo(), &v))
            hostui::post([v] { switch_settings::set_capture_combo(v); });
        help("Writes the next frame's pictures to sdmc:/switch/wwhd/captures for a picture that\n"
             "goes wrong; the game freezes for a few seconds meanwhile. Applies at once; saved. Off: no accidental\n"
             "captures.");
    }
    {
        // the render profiler's latest report (render_prof.h; on with "Render profiler" above) to the SD card,
        // with the build and settings header the desktop's "Copy performance report" puts on the clipboard
        static std::string saved;
        static double savedAt = -10;
        if (ImGui::Button("Save performance report")) {
            const std::string report = rprof::latest_report();
            reporthdr::Info h;
            h.version = build::version();
            h.commit = build::commit();
            h.os = reporthdr::os_description();
            h.gpu = "Tegra X1";
            h.renderer = "deko3d";
            h.host = "Switch";
            h.fps = interp::mode() == 2 ? "true 60 fps" : interp::mode() == 1 ? "60 fps interpolation" : "30 fps";
            h.scale = hostui::res_scale();
            if (const int g = motion::settings().source; g != motion::kOff) h.gyro = motion::source_id(g);
            const std::string text = reporthdr::format(h) +
                (report.empty() ? std::string("No report: turn on \"Render profiler (slower)\" above, play a few "
                                              "seconds in the spot to measure, then save again.\n")
                                : report);
            const time_t now = time(nullptr);
            struct tm t;
            localtime_r(&now, &t);
            char path[96];
            snprintf(path, sizeof path, "logs/perf_%04d-%02d-%02d_%02d-%02d-%02d.txt", t.tm_year + 1900, t.tm_mon + 1,
                     t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
            if (FILE* f = fopen(path, "w")) {
                fwrite(text.data(), 1, text.size(), f);
                fclose(f);
                saved = std::string("sdmc:/switch/wwhd/") + path;
                LOG("[perf] performance report saved to %s%s", saved.c_str(), report.empty() ? " (no report yet)" : "");
            } else {
                saved = "could not write logs/";
            }
            savedAt = ImGui::GetTime();
        }
        if (ImGui::GetTime() - savedAt < 4.0) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", saved.c_str());
        }
        help("Where the renderer spends its time over the last few seconds, as text for a bug report:\n"
             "turn on \"Render profiler (slower)\", play in the spot, then save. File in sdmc:/switch/wwhd/logs/.");
    }
}

bool load_font(ImGuiIO& io) {
    // the console's own font (shared font service), kept by the system: the atlas does not own it
    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        PlFontData font;
        if (R_SUCCEEDED(plGetSharedFontByType(&font, PlSharedFontType_Standard))) {
            ImFontConfig cfg;
            cfg.FontDataOwnedByAtlas = false;
            if (io.Fonts->AddFontFromMemoryTTF(font.address, int(font.size), 17.0f, &cfg)) {
                LOG("[overlay] font: the system's shared font");
                return true;
            }
        }
    }
    return false;
}

bool frame_layer_wanted(std::string& toast) {
    if (!prepare_graphics::screen_line().empty()) toast = prepare_graphics::screen_line();
    const bool screen = prepare_graphics::running() || background_shaders::card().up;
    // a new release (update_notice_switch.h): its line once nothing else covers the picture
    if (!screen && toast.empty()) update_notice::notice(toast);
    return screen;
}
void frame_layer_draw(float w, float h) {
    if (!background_shaders::draw_screen(w, h)) prepare_graphics::draw_screen(w, h);
}

void register_ext() {
    namespace ext = overlay::ext;
    menu_i18n::set_language_source(ui_text::language_code);  // upstream's menu texts in the game's language (menu_i18n.h)
    // the Switch renderer has its own options (Switch tab); one screen, and the controller maps by position
    // Saves, Picture, Controls, Audio, Mods, Warp, Dev (its content only with "Show developer options"),
    // System
    ext::add_tab({"picture", "Picture", tab_picture, nullptr}, "audio");
    ext::add_tab({"controller", "Controls", tab_controller, nullptr}, "audio");
    ext::add_tab({"warp", "Warp", tab_warp, nullptr});
    ext::add_tab({"developer", "Dev", tab_developer, nullptr});
    // Shortcuts: keyboard keys and desktop actions (full screen, screenshot); the controller column is unbound but for Home
    for (const char* id : {"graphics", "display", "controls", "shortcuts"}) ext::hide_tab(id);
    ext::Features f;
    f.clipboard = false;    // the paths are shown instead
    f.file_picker = false;
    f.screenshots = false;  // the console's own capture button
    f.full_states = false;  // portable states only (savestate.cpp)
    f.code_mods = false;       // the code mods built into the NRO instead (guest_builtin_ui.h)
    f.mod_downloads = false;   // no catalogue or Story Notebook download: mods from the mods folder
    f.speaker_choice = false;  // audout plays stereo
    f.keyboard = false;        // a controller only
    ext::set_features(f);
    ext::set_font_loader(load_font);
    // ZL + ZR held, Minus: the window switches between the TV and the GamePad picture (not the menu)
    ext::add_shortcut([](const overlay::PadValues& pad, bool menu_open) {
        static bool latched = false;
        const bool combo = pad[input_map::kPadLT] > 0.5f && pad[input_map::kPadRT] > 0.5f &&
                           pad[input_map::kPadOptions] > 0.5f;
        if (!combo || menu_open) {
            latched = latched && combo;
            return false;
        }
        if (!latched) gfxsw::set_gamepad_view(!gfxsw::gamepad_view());
        latched = true;
        return true;
    });
    // the console's firmware keyboard in place of the overlay's on-screen one, for the menu's text fields
    // and for the game's own requests (the name at the start of a new game, the rename): its guide text,
    // the keyboard its mode needs, and the game's language's keys where the firmware has the choice
    ext::set_text_input([](const text_entry::Request& r, text_entry::Done done) {
        input::prompt_text(r, std::move(done));
    });
    // Prepare graphics and the first start's card cover the game while the menu is closed
    ext::add_frame_layer({frame_layer_wanted, [](float w, float h) {
                              frame_layer_draw(w, h);
                              return true;
                          }});
}
}  // namespace overlay_switch
