#include "mods/camera_angle.h"
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>

using mods::camera_angle::EaseCarry;
using mods::camera_angle::TargetCarry;

static int16_t converted(float fed) { return static_cast<int16_t>(std::trunc(fed)); }

int main() {
    // A 0.2-unit target step used to truncate to zero forever. Carry lands on the cumulative target.
    for (double step : {0.2, 0.07, -0.2, -0.07}) {
        TargetCarry carry;
        int16_t work = 0;
        for (int i = 0; i < 100; ++i) {
            const float fed = carry.units(static_cast<double>(work) + step, work);
            work = converted(fed);
        }
        assert(work == static_cast<int16_t>(std::round(step * 100)));
        assert(std::fabs(carry.rest) < 1.0 + 1e-9);
    }
    // Reversal conserves the fractional distance instead of lurching or drifting.
    TargetCarry reverse;
    int16_t work = 0;
    for (int i = 0; i < 50; ++i) work = converted(reverse.units(work + 0.2, work));
    for (int i = 0; i < 50; ++i) work = converted(reverse.units(work - 0.2, work));
    assert(work == 0);

    // Varying sub-unit input keeps the stored target within one unit of the exact cumulative turn.
    TargetCarry varying;
    work = 0;
    double wanted = 0;
    uint32_t seed = 0x12345678u;
    for (int i = 0; i < 1000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const double delta = (static_cast<int>(seed % 401) - 200) / 1000.0;
        wanted += delta;
        work = converted(varying.units(work + delta, work));
        assert(std::fabs(work + varying.rest - wanted) < 1.0 + 1e-9);
    }

    // s16 wrapping stays native while the remainder follows the wrapped stored value.
    TargetCarry wrap;
    work = 32760;
    for (int i = 0; i < 20; ++i) work = converted(wrap.units(work + 0.8, work));
    assert(work == static_cast<int16_t>(32760 + 16));
    for (int i = 0; i < 180; ++i) work = converted(wrap.units(work + 0.8, work));
    assert(work == static_cast<int16_t>(32760 + 160) && wrap.wrap == 65536);
    TargetCarry negative_wrap;
    work = -32760;
    for (int i = 0; i < 20; ++i) work = converted(negative_wrap.units(work - 0.8, work));
    assert(work == static_cast<int16_t>(-32760 - 16) && negative_wrap.wrap == -65536);

    // A target written by another camera system invalidates the old remainder.
    TargetCarry external;
    (void)external.units(100.8, 100);
    assert(external.stored == 100 && std::fabs(external.rest - 0.8) < 1e-5);
    assert(converted(external.units(101.2, 101)) == 101);  // not 102 from the stale 0.8

    // A clamped latitude cannot accumulate a remainder that later pushes it past the limit.
    TargetCarry clamped;
    (void)clamped.units(100.8, 100);
    assert(converted(clamped.units(100.4, 100, true)) == 100 && clamped.rest == 0);
    assert(converted(clamped.units(100.4, 100)) == 100 && std::fabs(clamped.rest - 0.4) < 1e-5);

    // The second stall: one target unit with 0.66 easing also used to truncate to zero forever.
    for (double amount : {0.66, 0.45, -0.66}) {
        EaseCarry ease;
        int16_t view = 0;
        for (int i = 0; i < 100; ++i) {
            const float fed = ease.factor(1, amount, view);
            view = static_cast<int16_t>(view + converted(fed));
        }
        assert(view == static_cast<int16_t>(std::round(amount * 100)));
        assert(std::fabs(ease.rest) <= 0.5 + 1e-9);
    }
    // Larger differences and a changing gap retain the same cumulative easing behavior.
    EaseCarry changing;
    int16_t view = 0;
    double ease_wanted = 0;
    for (int i = 0; i < 200; ++i) {
        const int difference = i % 5 == 0 ? -2 : 3;
        const double amount = i % 7 == 0 ? 0.45 : 0.66;
        const float fed = changing.factor(difference, amount, view);
        const int moved = converted(difference * fed);
        view = static_cast<int16_t>(view + moved);
        ease_wanted += difference * amount;
        assert(std::fabs(view - ease_wanted) <= 0.5 + 1e-9);
    }
    // An external view write drops the old easing fraction; factor 1 is exactly the native direct step.
    EaseCarry external_view;
    (void)external_view.factor(1, 0.66, 0);
    assert(external_view.factor(1, 0.66, 9) == 1.5f);  // the stale -0.34 would have made this zero
    assert(external_view.factor(3, 1.0, 9) == 1.0f && external_view.rest == 0);

    // Invalid guest float data falls back to the native zero angle rather than poisoning the carry.
    TargetCarry invalid_target;
    assert(invalid_target.units(std::numeric_limits<double>::quiet_NaN(), 0) == 0 && !invalid_target.valid);
    EaseCarry invalid_ease;
    assert(invalid_ease.factor(1, std::numeric_limits<double>::infinity(), 0) == 0 && invalid_ease.rest == 0);

    // Both stages together: a slow target advances and the drawn view follows it, then finishes its
    // native easing tail after release instead of stalling one unit behind forever.
    TargetCarry target;
    EaseCarry ease;
    int16_t target_angle = 0, view_angle = 0;
    for (int i = 0; i < 100; ++i) {
        target_angle = converted(target.units(target_angle + 0.2, target_angle));
        const int difference = static_cast<int16_t>(target_angle - view_angle);
        const float fed = ease.factor(difference, 0.66, view_angle);
        view_angle = static_cast<int16_t>(view_angle + converted(difference * fed));
    }
    assert(target_angle == 20 && view_angle > 0 && view_angle <= target_angle);
    for (int i = 0; i < 500; ++i) {
        const int difference = static_cast<int16_t>(target_angle - view_angle);
        const float fed = ease.factor(difference, 0.66, view_angle);
        view_angle = static_cast<int16_t>(view_angle + converted(difference * fed));
    }
    assert(view_angle == target_angle);

    std::puts("camera_angle: target and easing fractional carry PASS");
}
