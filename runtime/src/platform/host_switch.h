// SwitchWakerHD (this fork): host thread placement and priorities, included from host.h. They act on the
// Switch (Horizon cores and priorities) and do nothing elsewhere, so shared code calls them without #ifdefs.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <thread>
#ifdef __SWITCH__
#include <pthread.h>
#include <switch.h>
#endif

namespace host {
// Horizon starts every thread on the process's default core; let the scheduler use the three
// application cores, preferring `core` (the emulated Espresso core, or any host thread's choice).
inline void set_thread_core(uint32_t core) {
#ifdef __SWITCH__
 svcSetThreadCoreMask(threadGetCurHandle(),(s32)(core%3),0x7);
#else
 (void)core;
#endif
}
// WWHD_CORE_LAYOUT (on by default on the Switch, =0 for the old placement): the game's main thread
// (emulated core 1) gets host core 1 to itself; the render thread, Mesa's GL thread and the guest
// threads of emulated cores 0 and 2 share host cores 0 and 2. Before, the higher-priority host
// threads kept landing on the main thread's core and preempting it (it held its emulated core 70%
// of the time but ran only 63%), and the main thread is what limits the frame rate in busy views.
inline bool core_layout_on() {
#ifdef __SWITCH__
    static const bool on = [] {
        const char* e = getenv("WWHD_CORE_LAYOUT");
        return !(e && *e == '0');
    }();
    return on;
#else
    return false;
#endif
}
// a thread's preferred host core and the set it may run on (bit n: core n); Switch only
inline void set_thread_cores(uint32_t preferred, uint32_t mask) {
#ifdef __SWITCH__
 svcSetThreadCoreMask(threadGetCurHandle(), (s32)preferred, mask);
#else
 (void)preferred; (void)mask;
#endif
}
// placement of a thread of emulated core `core` (guest threads, the render and GL threads)
inline void place_thread(uint32_t core) {
    if (!core_layout_on()) return set_thread_core(core);
    if (core % 3 == 1) set_thread_cores(1, 0x2);
    else set_thread_cores(core % 3, 0x5);
}
// (2026-12-09) Emulated-core-2 guest threads are pinned to host core 0 by default: host core 2 is where the
// render thread is pinned (0x2C against the guest threads' 0x3B), so on core 2 those threads only ran in its
// gaps; core 0 sits ~40% busy and its higher-priority audio/update_ubo threads (0x2B) still run first.
// WWHD_CORE2_HOST=2 restores the core-2 placement (Dev tab test switch; the placement takes effect at the
// thread's next emulated-core acquire).
inline std::atomic<bool>& core2_prefers_core0_flag() {
    static std::atomic<bool> v = [] {
        const char* e = getenv("WWHD_CORE2_HOST");
        return !(e && *e == '2');
    }();
    return v;
}
inline bool core2_prefers_core0() {
#ifdef __SWITCH__
    return core2_prefers_core0_flag().load(std::memory_order_relaxed);
#else
    return false;
#endif
}
// runtime test switch (Dev tab / debug server, not saved): false places emulated-core-2 guest threads on core 2.
inline void set_core2_prefers_core0(bool on) {
#ifdef __SWITCH__
    core2_prefers_core0_flag().store(on, std::memory_order_relaxed);
#else
    (void)on;
#endif
}
// the host core a thread of emulated core `emulated` runs on (also for the [thread] start line)
inline uint32_t guest_host_core(uint32_t emulated) {
    if (!core_layout_on()) return emulated % 3;
    if (emulated % 3 == 1) return 1;
    if (emulated % 3 == 2 && core2_prefers_core0()) return 0;
    return emulated % 3;
}
inline void place_guest_thread(uint32_t emulated) {
    if (!core_layout_on()) return set_thread_core(emulated);
    const uint32_t hostCore = guest_host_core(emulated);
    if (hostCore == 1) return set_thread_cores(1, 0x2);
    // (2026-12-09) emulated core 2's threads are pinned to core 0 (not merely preferring it): with 0 and 2 both allowed
    // they drifted back to core 2, where the render thread preempts them, and the point of the move is that they never
    // do. Core 0 is 36% busy and its higher-priority threads (audio, update_ubo at 0x2B) still run first.
    if (core2_prefers_core0() && emulated % 3 == 2) return set_thread_cores(0, 0x1);
    set_thread_cores(hostCore, 0x5);
}
// libnx creates every pthread at priority 59, the only one Horizon time-slices (10 ms) on cores 0-2.
// Host service threads (GX2 render, audio, alarms) move above the guest threads so they run as soon
// as they have work instead of waiting for a busy guest thread's slice to end.
inline void raise_thread_priority() {
#ifdef __SWITCH__
 svcSetThreadPriority(threadGetCurHandle(),0x2C);
 // these run above the guest threads: off the main thread's core (WWHD_CORE_LAYOUT)
 if (core_layout_on()) set_thread_cores(0, 0x5);
#endif
}
// A detached host thread. Horizon commits a small default stack for std::thread, so threads that run
// guest code or the shader compilers ask for `stack` bytes there.
inline void start_thread(void (*fn)(), size_t stack) {
#ifdef __SWITCH__
 pthread_attr_t attr; pthread_attr_init(&attr); pthread_attr_setstacksize(&attr,stack);
 pthread_t t;
 if(pthread_create(&t,&attr,[](void* f)->void* { raise_thread_priority(); ((void(*)())f)(); return nullptr; },(void*)fn)==0) pthread_detach(t);
 pthread_attr_destroy(&attr);
#else
 (void)stack; std::thread(fn).detach();
#endif
}
}  // namespace host
