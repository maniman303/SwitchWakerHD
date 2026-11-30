// Fractional camera angles kept across logic steps.
//
// WWHD stores camera angles as s16 units (65536 a turn). The manual camera truncates its final
// latitude/yaw targets to s16, then truncates each target-minus-view step again while easing. A slow
// stick can therefore produce less than one unit every step and never move, while a one-unit target
// with 0.66 smoothing also truncates to zero forever. Carry preserves those fractions; the game's own
// speed ramp, easing curve, latitude clamps and angle wrapping stay intact.
#pragma once
#include <cmath>
#include <cstdint>
#if defined(__SWITCH__)
#include "ppc.h"
#endif

namespace mods::camera_angle {

// The manual camera's work target, converted at the two final fctiwz instructions. `native_product`
// is the game's final float degrees * 182.04445 value, after latitude clamping. The previous stored
// value detects a target another camera system wrote; a clamped latitude drops its excess.
struct TargetCarry {
    double rest = 0;
    int16_t stored = 0;
    int32_t wrap = 0;  // 0 or one turn, keeping yaw continuity bounded across any number of wraps
    bool valid = false;

    void reset() { *this = {}; }

    float units(double native_product, int16_t current_work, bool clear = false) {
        if (!std::isfinite(native_product)) { reset(); return 0; }
        if (!valid || stored != current_work || clear) reset();
        const float fed = static_cast<float>(native_product + wrap + rest);
#if defined(__SWITCH__)
        const int32_t whole = static_cast<int32_t>(u64_as_f64(ppc_fctiwz(fed)));
#else
        const int32_t whole = static_cast<int32_t>(std::trunc(fed));  // fctiwz for finite camera values
#endif
        rest = clear ? 0.0 : static_cast<double>(fed) - whole;
        stored = static_cast<int16_t>(whole);
        if (wrap == 0) {
            if (whole >= 32768 && whole < 65536) wrap = 65536;
            else if (whole <= -32769 && whole > -65536) wrap = -65536;
        }
        valid = true;
        return fed;
    }
};

// The drawn view's target-minus-view step. Adjusting only the factor argument makes the game's own
// s16 * f32 conversion produce the nearest whole cumulative step instead of losing the fraction.
struct EaseCarry {
    double rest = 0;
    int16_t view = 0, added = 0;
    bool valid = false;

    void reset() { *this = {}; }

    float factor(int difference, double amount, int16_t current_view) {
        if (!std::isfinite(amount)) {
            reset();
            view = current_view;
            valid = true;
            return 0;
        }
        if (!valid || static_cast<int16_t>(view + added) != current_view) reset();
        view = current_view;
        if (difference == 0) {
            added = 0;
            valid = true;
            return static_cast<float>(amount);
        }
        if (amount == 0) {
            reset();
            view = current_view;
            valid = true;
            return 0;
        }
        if (amount == 1) {  // no easing: do not carry an earlier fractional ease into a direct step
            reset();
            view = current_view;
            added = difference;
            valid = true;
            return 1;
        }
        const double want = difference * amount + rest;
        const double whole = std::round(want);
        rest = want - whole;
        added = static_cast<int16_t>(whole);
        valid = true;
        if (whole == 0) return 0;
        // A half-unit landing bias makes the following float multiply + truncation produce `whole`.
        return static_cast<float>((whole + std::copysign(0.5, whole)) / difference);
    }
};

}  // namespace mods::camera_angle
