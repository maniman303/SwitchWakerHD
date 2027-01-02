// The game's debug server commands (debug_switch.h). The client is tools/switch/wwhd_debug.py; docs/debug-server.md.
#include "debug_switch.h"

#include <switch.h>

#include <arpa/inet.h>
#include <dirent.h>
#include <malloc.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "../build_info.h"
#include "../frame_profile.h"
#include "../gfx/switch_renderer.h"
#include "../shadow_trace.h"
#include "../gfx/deko/frame_pacing.h"
#include "../gfx/deko/dk_shaders.h"
#include "../game_clock.h"
#include "../render_prof.h"
#include "../scene_report.h"
namespace gx2 { extern uint32_t g_render_thread_handle; }  // (gx2_core.cpp: rtcores)
#include "../mods/mods.h"
#include "../mods/warps.h"
#include "../savestate.h"
#include "../input_replay.h"
#include "../file_select_quit.h"
#include "../hle/olv_park.h"
#include "../runtime.h"
#include "../overlay/hostui.h"
#include "debug_server.h"
#include "cores_switch.h"
#include "host_switch.h"
#include "prepare_graphics_switch.h"
#include "shader_scan_switch.h"
#include "background_shaders_switch.h"
#include "audio_guard_switch.h"
#include "thread_sampler.h"
#include "bench_switch.h"
#ifdef WWHD_PGO_GEN
namespace pgo { void register_commands(); }
#endif  // (this fork) the performance test
#include "shader_wait_switch.h"
#include "host.h"
#include "settings_switch.h"

namespace render { uint64_t frame_count(); }

#ifdef WWHD_HEAP_CENSUS
namespace heap_census {
void register_commands();
}
#endif

namespace debug_switch {
namespace {
std::atomic<bool> g_quit{false};
int g_port = 0;
bool g_running = false;
constexpr int kPort = 6543;

std::string ip_text() {
    in_addr a;
    a.s_addr = uint32_t(gethostid());  // libnx: the console's address on the network (nifm), network order
    return inet_ntoa(a);
}

bool game_running() { return render::frame_count() > 0; }  // guest memory and the game's data are there

// battery charge, charger and mode (psm), e.g. "72%, on battery, handheld": to know before a long test on the console
std::string power_text() {
    static const bool psm = R_SUCCEEDED(psmInitialize());
    u32 percent = 0;
    PsmChargerType charger = PsmChargerType_Unconnected;
    if (!psm || R_FAILED(psmGetBatteryChargePercentage(&percent)) || R_FAILED(psmGetChargerType(&charger))) return "unknown";
    return std::to_string(percent) + "%, " + (charger == PsmChargerType_Unconnected ? "on battery" : "charging") + ", " +
           (appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld");
}

debugsrv::Reply info(const debugsrv::Args&) {
    char b[640];
    AppletType type = appletGetAppletType();
    snprintf(b, sizeof b,
             "version %s (%s)\nframe %llu\nstage %s\nheap never used %zu MiB\nbattery %s\nrunning as %s\naddress %s:%d\n",
             build::version(), build::commit(), (unsigned long long)render::frame_count(),
             game_running() ? mods::current_stage().c_str() : "-", heap_never_used_mib(), power_text().c_str(),
             type == AppletType_Application ? "application (the HOME menu forwarder: reload works)"
                                            : "applet (hbmenu: reload does not work, use quit and nxlink)",
             ip_text().c_str(), g_port);
    return debugsrv::ok(b);
}

debugsrv::Reply warps(const debugsrv::Args&) {
    std::string out;
    int i = 0;
    char b[160];
    auto add = [&](const mods::Warp& w) {
        snprintf(b, sizeof b, "%3d  %-8s room %2d point %3d  %s\n", i++, w.stage, w.room, w.point, w.label ? w.label : "");
        out += b;
    };
    for (const mods::Warp& w : mods::kMainWarps) add(w);
    for (const mods::Warp& w : mods::kAllWarps) add(w);
    return debugsrv::ok(out);
}

debugsrv::Reply warp(const debugsrv::Args& a) {
    if (a.empty()) return debugsrv::err("usage: warp <number from warps> | warp <stage> [room] [point]");
    if (!game_running()) return debugsrv::err("the game has not started yet");
    const int mainCount = int(sizeof mods::kMainWarps / sizeof mods::kMainWarps[0]);
    const int allCount = int(sizeof mods::kAllWarps / sizeof mods::kAllWarps[0]);
    char* end;
    const long n = strtol(a[0].c_str(), &end, 10);
    std::string stage;
    int room = 0, point = 0;
    if (*end == 0 && a.size() == 1) {
        if (n < 0 || n >= mainCount + allCount) return debugsrv::err("no warp number " + a[0] + " (warps lists them)");
        const mods::Warp& w = n < mainCount ? mods::kMainWarps[n] : mods::kAllWarps[n - mainCount];
        stage = w.stage, room = w.room, point = w.point;
    } else {
        stage = a[0];
        if (stage.size() > 7) return debugsrv::err("a stage name has 7 characters at most");
        if (a.size() > 1) room = atoi(a[1].c_str());
        if (a.size() > 2) point = atoi(a[2].c_str());
    }
    // Reject only while a game is in progress and Link is not under control; before a file loads the request
    // still queues until gameplay (except after the title screen has lost its placeholder save).
    const std::string st = mods::current_stage();
    if (!st.empty() && st != "sea_T" && st != "Name") {
        if (const std::string why = ss::control_problem(); !why.empty()) {
            LOG("[debug] warp to %s room %d point %d refused: %s", stage.c_str(), room, point, why.c_str());
            return debugsrv::err("warp refused: " + why);
        }
    }
    LOG("[debug] warp to %s room %d point %d requested", stage.c_str(), room, point);
    mods::request_warp(stage.c_str(), room, point);
    return debugsrv::ok("warp to " + stage + " room " + std::to_string(room) + " point " + std::to_string(point) +
                        " requested (it happens once a file is loaded and no other scene change is pending)");
}

void remove_dir(const std::string& dir) {
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) remove((dir + "/" + e->d_name).c_str());
        closedir(d);
    }
    rmdir(dir.c_str());
}

// "shot [game]": the next frame's pictures through the renderer's capture (gfx/deko/dk_capture.h), sent and deleted
debugsrv::Reply shot(const debugsrv::Args& a) {
    if (!game_running()) return debugsrv::err("the renderer has not presented a frame yet");
    const bool game = !a.empty() && a[0] == "game";
    const uint64_t before = gfxsw::pictures_done_frame();
    const uint64_t first = gfxsw::request_pictures();
    uint64_t done = 0;
    for (int i = 0; i < 400; i++) {  // 20 s: the PNG writer is a background thread
        done = gfxsw::pictures_done_frame();
        if (done != before && done >= first) break;
        done = 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!done) return debugsrv::err("no capture within 20 s (is the game presenting frames?)");
    const std::string n = std::to_string(done);
    const std::string dir = host::config_dir() + "/captures/" + n;
    debugsrv::Reply r;
    r.file = dir + "/frame_" + n + (game ? ".png" : "_window.png");
    r.after = [dir] { remove_dir(dir); };
    return r;
}

debugsrv::Reply reload(const debugsrv::Args&) {
    if (appletGetAppletType() != AppletType_Application)
        return debugsrv::err("reload needs the HOME menu forwarder (running from hbmenu: quit, then nxlink or hbmenu)");
    debugsrv::Reply r = debugsrv::ok("restarting: the forwarder loads the NRO from the SD card again");
    r.after = [] {
        LOG("[debug] reload: the program restarts (appletRestartProgram)");
        log_flush();
        debugsrv::stop();
        static const char arg[] = "wwhd debug reload";
        const Result rc = appletRestartProgram(arg, sizeof arg);
        // (on success the system ends this process)
        LOG("[debug] reload failed: appletRestartProgram rc 0x%x", rc);
    };
    return r;
}

// "prepare start|stop|status": the Prepare graphics sweep (prepare_graphics_switch.h)
debugsrv::Reply prepare(const debugsrv::Args& a) {
    const std::string what = a.empty() ? "status" : a[0];
    if (what == "start") {
        const std::string why = prepare_graphics::start();
        return why.empty() ? debugsrv::ok("prepare graphics: started") : debugsrv::err(why);
    }
    if (what == "stop") {
        prepare_graphics::stop();
        return debugsrv::ok("prepare graphics: stopping after the current place");
    }
    const std::string st = prepare_graphics::status();
    return debugsrv::ok(st.empty() ? "prepare graphics: not running" : st);
}

// "scanbench": shader_scan over the game's files, in a thread (the result in the log: [scan])
debugsrv::Reply scanbench(const debugsrv::Args&) {
    std::thread([] {
        shader_scan::Stats st;
        const auto progs = shader_scan::scan(config::game_dir, st);
        LOG("[scan] %zu files (%.0f MB read in %.1f s), %zu archives, %zu shaders, %zu distinct; %.0f MB inflated in "
            "%.1f s; total %.1f s", st.files, st.bytesRead / 1048576.0, st.readSeconds, st.archives, st.shaders,
            st.distinct, st.bytesInflated / 1048576.0, st.inflateSeconds, st.totalSeconds);
    }).detach();
    return debugsrv::ok("scan started: see the log ([scan])");
}

// "bgshaders [start]": background shaders (background_shaders_switch.h)
debugsrv::Reply bgshaders(const debugsrv::Args& a) {
    if (!a.empty() && a[0] == "start") {
        const std::string why = background_shaders::start();
        return why.empty() ? debugsrv::ok("background shaders: started") : debugsrv::err(why);
    }
    return debugsrv::ok("background shaders: " + (background_shaders::status().empty() ? std::string("not started")
                                                                                       : background_shaders::status()));
}

// "hudmark [0|1]": the Dev tab's "FXAA at the game's HUD start" (issue #58), not saved
debugsrv::Reply hudmark(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_fxaa_hud_marks(a[0] != "0");
    return debugsrv::ok(std::string("hudmark ") + (gfxsw::fxaa_hud_marks() ? "on" : "off") + ", fxaa " +
                        (gfxsw::fxaa() ? "on" : "off"));
}
// "bloom [0|1]" / "blur [0|1]": the Switch tab's Bloom and Distance blur (gfxsw::set_bloom, set_distance_blur), not saved
debugsrv::Reply bloom(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_bloom(a[0] != "0");
    return debugsrv::ok(std::string("bloom ") + (gfxsw::bloom() ? "on" : "off"));
}
// "fsr [0|1]": FSR 1 in the present pass (gfxsw::set_fsr), not saved
debugsrv::Reply fsr(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_fsr(a[0] != "0");
    return debugsrv::ok(std::string("fsr ") + (gfxsw::fsr() ? "on" : "off"));
}
// "fxaa [0|1]": the Picture tab's edge smoothing (gfxsw::set_fxaa), not saved (a known picture change for lockstep.py)
debugsrv::Reply fxaa(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_fxaa(a[0] != "0");
    return debugsrv::ok(std::string("fxaa ") + (gfxsw::fxaa() ? "on" : "off"));
}
debugsrv::Reply blur(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_distance_blur(a[0] != "0");
    return debugsrv::ok(std::string("blur ") + (gfxsw::distance_blur() ? "on" : "off"));
}

// "pacing [0|1]": hardware swap interval mode (gfx/deko/frame_pacing.h, #23): 1 the game's interval (the default),
// 0 interval 1 (as before); NWindow owns vsync and buffer swapping; not saved
// "clockrate [1-4]": the game clock's rate as the fast forward mod sets it (timebase::set_clock_rate): the
// sessions after a fast forward, reproduced without a dialogue
debugsrv::Reply clockrate(const debugsrv::Args& a) {
    if (!a.empty()) timebase::set_clock_rate(unsigned(atoi(a[0].c_str())));
    return debugsrv::ok("clockrate " + std::to_string(game_clock::rate()) + (game_clock::shifted() ? " (shifted)" : ""));
}

// "targetmemo2 [0|1]": the draw-memo round's switch (gfx/deko dk_draw.h; the Dev tab has it too): on by default, not
// saved; each change is logged with its frame
debugsrv::Reply draw_opt_reply(const char* name, int opt, const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_draw_opt(opt, a[0] != "0");
    return debugsrv::ok(std::string(name) + (gfxsw::draw_opt(opt) ? " 1" : " 0"));
}
debugsrv::Reply targetmemo2(const debugsrv::Args& a) { return draw_opt_reply("targetmemo2", gfxsw::kOptTargetMemo2, a); }
// "asynccopy [0|1]" (issue #145): the draws' vertex copies on the copy thread; on with core 3, not saved
debugsrv::Reply asynccopy(const debugsrv::Args& a) { return draw_opt_reply("asynccopy", gfxsw::kOptAsyncCopy, a); }
// "drawruns [0|1]", "drawreplay [0|1]", "drawdirect [0|1]": same-state draw detection, the O1 replay and the direct
// replay of a continuation (docs/grass-batching-o1-draw-time.md)
debugsrv::Reply drawruns(const debugsrv::Args& a) { return draw_opt_reply("drawruns", gfxsw::kOptDrawRuns, a); }
debugsrv::Reply drawreplay(const debugsrv::Args& a) { return draw_opt_reply("drawreplay", gfxsw::kOptDrawReplay, a); }
debugsrv::Reply drawdirect(const debugsrv::Args& a) { return draw_opt_reply("drawdirect", gfxsw::kOptDrawDirect, a); }
// "scene [on|off]": the scene report - what a frame is made of by object (draws grouped by programs, buffers
// and textures, with the repeats a batching path could merge), textures bound and uploaded, shader translations
// by program, files read, and the per-thread table. Off by default; "scene on" starts a fresh window.
debugsrv::Reply scene_cmd(const debugsrv::Args& a) {
    if (!a.empty()) {
        const bool on = a[0] != "0" && a[0] != "off";
        scene_report::set_on(on);
        return debugsrv::ok(std::string("scene report ") + (on ? "on (a new window)" : "off"));
    }
    return debugsrv::ok(scene_report::report());
}
// "extend [mask]": the draw continuation's wider parts while the game runs (draw.cpp g_aluExtend): 1 vertex
// buffers, 2 the index list, 4 the fetch shader, 8 the pixel stage's blocks; 0 = only uniform registers and blocks.
// A test switch for bisecting an artifact, not saved.
debugsrv::Reply extend_cmd(const debugsrv::Args& a) {
    if (!a.empty()) gfxdk::g_aluExtend.store(uint32_t(strtoul(a[0].c_str(), nullptr, 0)) & 0xFu, std::memory_order_relaxed);
    const uint32_t m = gfxdk::g_aluExtend.load(std::memory_order_relaxed);
    char t[160];
    snprintf(t, sizeof t, "continuation follows: vertex buffers %s, index list %s, fetch shader %s, pixel blocks %s (mask %u)",
             (m & 1) ? "on" : "off", (m & 2) ? "on" : "off", (m & 4) ? "on" : "off", (m & 8) ? "on" : "off", m);
    return debugsrv::ok(t);
}

// "recentcaches [0|1]": the title-screen round's three per-draw caches, one switch (draw.cpp; the Dev tab has it
// too), on by default, not saved. The reused color target clear is a fix and has no command.
debugsrv::Reply recentcaches(const debugsrv::Args& a) { return draw_opt_reply("recentcaches", gfxsw::kOptRecentCaches, a); }
// "asynccopyspin [us]" (issue #145, test): the copy thread's spin for the next job before it sleeps; not saved
debugsrv::Reply asynccopyspin(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_async_copy_spin_us(atoi(a[0].c_str()));
    return debugsrv::ok("asynccopyspin " + std::to_string(gfxsw::async_copy_spin_us()));
}

// "rtcores [preferred mask]" (test): the render thread's cores (svcSetThreadCoreMask; mask bit n = core n), and which
// core it was last seen on (a context read)
debugsrv::Reply rtcores(const debugsrv::Args& a) {
    if (!gx2::g_render_thread_handle) return debugsrv::err("rtcores: no render thread yet");
    if (a.size() >= 2) {
        const Result rc = svcSetThreadCoreMask(gx2::g_render_thread_handle, atoi(a[0].c_str()), strtoul(a[1].c_str(), nullptr, 0));
        if (R_FAILED(rc)) return debugsrv::err("rtcores: svcSetThreadCoreMask 0x" + std::to_string(rc));
        LOG("[debug] render thread cores: preferred %s, mask %s", a[0].c_str(), a[1].c_str());
    }
    s32 pref = -1;
    u64 mask = 0;
    svcGetThreadCoreMask(&pref, &mask, gx2::g_render_thread_handle);
    return debugsrv::ok("rtcores preferred " + std::to_string(pref) + " mask 0x" + std::to_string(mask));
}

// "malloc": the heap's use (mallinfo) and what the call cost. Not in the 5 s [mem] line any more: mallinfo walks every
// free chunk with malloc's lock held (console: ~9 ms after a 10 min warp tour), stalling every allocating thread.
// The same "[mem] malloc ..." start as before in the log (memory_tour.py)
debugsrv::Reply malloc_info(const debugsrv::Args&) {
    const auto t0 = std::chrono::steady_clock::now();
    const struct mallinfo mi = mallinfo();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    char line[200];
    snprintf(line, sizeof line, "[mem] malloc %zu MiB in use of %zu MiB taken (heap never used %zu MiB), %zu free chunks, "
             "mallinfo %.2f ms", size_t(mi.uordblks) >> 20, size_t(mi.arena) >> 20, heap_never_used_mib(),
             size_t(mi.ordblks), ms);
    LOG("%s", line);
    return debugsrv::ok(line);
}

// "coreprobe [core] [seconds] [priority]" (test, docs/cpu-threading-plan.md 0.5): a thread on that core spins for the
// seconds and counts the time it did not run (gaps over 20 us between two reads of the tick counter): how much of the
// core an application thread gets (core 3 needs the forwarder's NPDM to allow it: the process's core mask)
debugsrv::Reply coreprobe(const debugsrv::Args& a) {
    struct Probe {
        double seconds;
        uint64_t wallNs = 0, lostNs = 0, longestNs = 0, gaps = 0, gapsOver1ms = 0;
    };
    const int core = a.size() > 0 ? atoi(a[0].c_str()) : 3;
    const double seconds = a.size() > 1 ? std::clamp(atof(a[1].c_str()), 0.5, 30.0) : 5.0;
    const int prio = a.size() > 2 ? int(strtol(a[2].c_str(), nullptr, 0)) : 0x2C;
    u64 mask = 0;
    svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    static Probe probe;
    probe = Probe{seconds};
    Thread t;
    Result rc = threadCreate(&t, [](void* arg) {
        Probe& p = *static_cast<Probe*>(arg);
        const uint64_t start = armGetSystemTick(), end = start + uint64_t(p.seconds * 19'200'000.0);
        uint64_t last = start;
        for (;;) {
            const uint64_t now = armGetSystemTick();
            const uint64_t gap = armTicksToNs(now - last);
            if (gap > 20'000) {
                p.lostNs += gap;
                p.gaps++;
                p.gapsOver1ms += gap > 1'000'000;
                p.longestNs = std::max(p.longestNs, gap);
            }
            last = now;
            if (now >= end) break;
        }
        p.wallNs = armTicksToNs(last - start);
    }, &probe, nullptr, 0x4000, prio, core);
    if (R_FAILED(rc))
        return debugsrv::err("coreprobe: threadCreate on core " + std::to_string(core) + " refused (0x" +
                             std::to_string(rc) + "); process core mask " + std::to_string(mask));
    threadStart(&t);
    threadWaitForExit(&t);
    threadClose(&t);
    char b[300];
    snprintf(b, sizeof b, "coreprobe core %d priority 0x%X, %.1f s: ran %.1f%% of the time; %llu gaps over 20 us "
             "(%llu over 1 ms, longest %.2f ms); process core mask 0x%llx", core, prio, double(probe.wallNs) / 1e9,
             probe.wallNs ? 100.0 * double(probe.wallNs - probe.lostNs) / double(probe.wallNs) : 0.0,
             (unsigned long long)probe.gaps, (unsigned long long)probe.gapsOver1ms, double(probe.longestNs) / 1e6,
             (unsigned long long)mask);
    LOG("[debug] %s", b);
    return debugsrv::ok(b);
}

// "core3 [0|1]" (test, docs/core3-plan.md): background shader compiles on core 3 or as before (cores 0-2)
debugsrv::Reply core3(const debugsrv::Args& a) {
    if (!a.empty()) cores::wanted() = atoi(a[0].c_str()) != 0;
    if (!a.empty()) LOG("[debug] core 3 for background work: %s", cores::core3() ? "on" : "off");
    return debugsrv::ok(std::string("core3 ") + (cores::core3() ? "on" : "off") +
                        (cores::allowed() ? "" : " (the process has no core 3: the forwarder's NPDM)"));
}

// "guestcore3 [0|1]" (test, docs/guest-core3-plan.md): the game's threads of emulated cores 0 and 2 also on core 3
debugsrv::Reply guestcore3(const debugsrv::Args& a) {
    if (!a.empty()) cores::guest_wanted() = atoi(a[0].c_str()) != 0;
    const bool on = cores::allowed() && cores::guest_wanted().load();
    if (!a.empty()) LOG("[debug] guest threads of cores 0 and 2 on core 3 too: %s", on ? "on" : "off");
    return debugsrv::ok(std::string("guestcore3 ") + (on ? "on" : "off") +
                        (cores::allowed() ? "" : " (the process has no core 3: the forwarder's NPDM)"));
}

debugsrv::Reply workerboost(const debugsrv::Args& a) {
    if (!a.empty()) threads::set_worker_boost(atoi(a[0].c_str()) != 0);
    return debugsrv::ok(std::string("workerboost ") + (threads::worker_boost() ? "on" : "off"));
}

debugsrv::Reply tick_us(const debugsrv::Args& a) {
    if (!a.empty()) threads::set_tick_us(atoi(a[0].c_str()));
    return debugsrv::ok("tick_us " + std::to_string(threads::tick_us()));
}

debugsrv::Reply core2host(const debugsrv::Args& a) {
    if (!a.empty()) {
        host::set_core2_prefers_core0(atoi(a[0].c_str()) != 2);
        LOG("[debug] emulated-core-2 threads prefer host core %d", host::core2_prefers_core0() ? 0 : 2);
    }
    return debugsrv::ok(std::string("core2_prefers_core0 ") + (host::core2_prefers_core0() ? "on (core 0)" : "off (core 2)"));
}

debugsrv::Reply pacing(const debugsrv::Args& a) {
    if (!a.empty()) frame_pacing::set_mode(atoi(a[0].c_str()));
    return debugsrv::ok("pacing " + std::to_string(frame_pacing::mode()) + ": swap interval " +
                        (frame_pacing::mode() ? "the game's" : "1"));
}

// "dspguard [0|1]": the game's DSP-overload guard (audio_guard_switch.h): 1 the game's own, 0 off (the default)
debugsrv::Reply dspguard(const debugsrv::Args& a) {
    if (!a.empty()) audio_guard::set_kept(a[0] != "0");
    return debugsrv::ok(std::string("dspguard ") + (audio_guard::kept() ? "the game's own" : "off"));
}

// "shaderthreads [0-3]": threads that compile the shaders draws ask for (gfx/deko helper_main; 0 auto; not saved)
debugsrv::Reply shaderthreads(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_shader_compile_threads(atoi(a[0].c_str()));
    return debugsrv::ok("shaderthreads " + std::to_string(gfxsw::shader_compile_threads()));
}

// "shaderwait [0-3]": draws of a shader still compiling (shader_wait_switch.h, #49): 0 skipped (the default), 1 wait
// while an item is shown, 2 also during events, 3 always; not saved (the menu saves it)
debugsrv::Reply shaderwait(const debugsrv::Args& a) {
    if (!a.empty()) shader_wait::set_mode(atoi(a[0].c_str()));
    return debugsrv::ok(std::string("shaderwait ") + std::to_string(shader_wait::mode()) + ": " +
                        shader_wait::label(shader_wait::mode()));
}

// "shadowscale [0.5|1|2]", "noao [0|1]", "miiverse [0|1]": the Developer options' performance tests (not saved)
debugsrv::Reply shadowscale(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_shadow_scale(float(atof(a[0].c_str())));
    return debugsrv::ok("shadowscale " + std::to_string(gfxsw::shadow_scale()));
}
// "shadowmode [stability|new|off]": the Dev tab's shadow mode radio (new by default)
debugsrv::Reply shadowmode(const debugsrv::Args& a) {
    if (!a.empty()) {
        using render::ShadowMode;
        const std::string& m = a[0];
        if (m == "stability") gfxsw::set_shadow_mode(ShadowMode::kStability);
        else if (m == "new") gfxsw::set_shadow_mode(ShadowMode::kNew);
        else if (m == "off") gfxsw::set_shadow_mode(ShadowMode::kOff);
        else return debugsrv::err("shadowmode [stability|new|off]");
    }
    return debugsrv::ok(std::string("shadowmode ") + gfxsw::shadow_mode_key(gfxsw::shadow_mode()) +
                        " (baseline " + (render::shadow_stability() ? "on" : "off") + ", new fix " +
                        (render::shadow_motion_fix() ? "on" : "off") + ")");
}
// "shadowuniform [0|1]": the Picture tab's Consistent shadow detail A/B switch (on by default)
debugsrv::Reply shadowuniform(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_shadow_uniform(a[0] != "0");
    return debugsrv::ok(std::string("shadowuniform ") + (gfxsw::shadow_uniform() ? "on" : "off"));
}
// "shadowprobe list | capture [frames] [interval]": numeric shadow diagnostics (not saved)
debugsrv::Reply shadowprobe(const debugsrv::Args& a) {
    if (a.size() >= 1 && a[0] == "list") {
        gfxsw::shadow_probe_list();
        return debugsrv::ok("shadowprobe list requested (see [shadow-probe] log lines)");
    }
    if (a.size() >= 1 && a[0] == "capture") {
        const int frames = a.size() > 1 ? atoi(a[1].c_str()) : 8;
        const int interval = a.size() > 2 ? atoi(a[2].c_str()) : 4;
        gfxsw::shadow_probe_capture(frames, interval);
        return debugsrv::ok("shadowprobe capture requested: " + std::to_string(frames) + " frames, interval " +
                            std::to_string(interval) + " -> shadowprobe.bin");
    }
    return debugsrv::err("shadowprobe list | capture [frames] [interval]");
}
// "shadowdiag [normal|noblur] [0|1]": shadow-wave diagnostic switches (off, not saved)
debugsrv::Reply shadowdiag(const debugsrv::Args& a) {
    auto bit_of = [](const std::string& name) -> int {
        if (name == "normal" || name == "normaloff") return 1 << 0;
        if (name == "noblur") return 1 << 1;
        if (name == "nofootprint" || name == "nofilter") return 1 << 2;
        if (name == "biasconst" || name == "nobias" || name == "bias") return 1 << 3;
        if (name == "nocrossfade" || name == "nofade") return 1 << 5;
        if (name == "oldfilter") return 1 << 6;
        if (name == "oldsilhouette") return 1 << 7;
        return 0;
    };
    if (!a.empty()) {
        const int bit = bit_of(a[0]);
        if (!bit) return debugsrv::err("shadowdiag [normal|noblur|nofootprint|biasconst|nocrossfade|oldfilter|oldsilhouette] [0|1]");
        if (a.size() > 1) gfxsw::set_shadow_diag(bit, a[1] != "0");
        else gfxsw::set_shadow_diag(bit, !gfxsw::shadow_diag(bit));
    }
    char t[192];
    snprintf(t, sizeof t, "shadowdiag normal %s noblur %s nofootprint %s biasconst %s nocrossfade %s oldfilter %s oldsilhouette %s",
             gfxsw::shadow_diag(1 << 0) ? "on" : "off", gfxsw::shadow_diag(1 << 1) ? "on" : "off",
             gfxsw::shadow_diag(1 << 2) ? "on" : "off", gfxsw::shadow_diag(1 << 3) ? "on" : "off",
             gfxsw::shadow_diag(1 << 5) ? "on" : "off", gfxsw::shadow_diag(1 << 6) ? "on" : "off",
             gfxsw::shadow_diag(1 << 7) ? "on" : "off");
    return debugsrv::ok(t);
}
// "wind [0|1]": temporary diagnostic, freeze wind sway (grass, tree, flower, bush, J3D actors, weather sprites; not saved)
debugsrv::Reply wind(const debugsrv::Args& a) {
    if (!a.empty()) {
        if (a[0] != "0" && a[0] != "1") return debugsrv::err("wind [0|1]");
        render::set_wind_disabled(a[0] == "1");
    }
    return debugsrv::ok(std::string("wind ") + (render::wind_disabled() ? "disabled" : "on"));
}
// "shadowtrace [on|off|mark TEXT]": diagnostic trace of the sun-shadow setup (docs/shadow-flicker-debugging.md).
// Off by default; writes S (layer/sun), V (player/cameras) and B (cascade projection) rows to the log.
debugsrv::Reply shadowtrace(const debugsrv::Args& a) {
    if (a.empty() || a[0] == "status")
        return debugsrv::ok(std::string("shadowtrace ") + (shadow_trace::active() ? "on" : "off"));
    if (a[0] == "on") {
        shadow_trace::start();
        return debugsrv::ok("shadowtrace on");
    }
    if (a[0] == "off") {
        shadow_trace::stop();
        return debugsrv::ok("shadowtrace off");
    }
    if (a[0] == "mark") {
        std::string text;
        for (size_t i = 1; i < a.size(); i++) text += (i > 1 ? " " : "") + a[i];
        shadow_trace::mark(text.c_str());
        return debugsrv::ok("shadowtrace mark: " + text);
    }
    if (a[0] == "dump") return debugsrv::ok(shadow_trace::dump());
    if (a[0] == "clear") {
        shadow_trace::clear();
        return debugsrv::ok("shadowtrace cleared");
    }
    return debugsrv::err("shadowtrace [on|off|mark TEXT|dump|clear]");
}
debugsrv::Reply aniso(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_aniso_level(atoi(a[0].c_str()));
    return debugsrv::ok("aniso " + std::to_string(gfxsw::aniso_level()));
}
debugsrv::Reply noao(const debugsrv::Args& a) {
    if (!a.empty()) gfxsw::set_skip_ao(atoi(a[0].c_str()) != 0);
    return debugsrv::ok(std::string("noao ") + (gfxsw::skip_ao() ? "1" : "0"));
}
debugsrv::Reply miiverse(const debugsrv::Args& a) {
    if (!a.empty()) hle_olv::set_parked(atoi(a[0].c_str()) == 0);  // miiverse 0 = the thread stopped
    return debugsrv::ok(std::string("miiverse ") + (hle_olv::parked() ? "0 (parked)" : "1 (running, 1 ms nap per step)"));
}

// "profile [seconds] [flush_seconds]": sample the frame threads (thread_sampler.h, docs/cpu-threading-plan.md 0.2);
// "profile status". The optional flush interval defaults to 1 s (the original behaviour); a value >= seconds buffers
// the whole run in memory and writes it once at the end.
debugsrv::Reply profile(const debugsrv::Args& a) {
    if (!a.empty() && a[0] == "status") return debugsrv::ok("profile: " + thread_sampler::status());
    const double seconds = a.empty() ? 10 : atof(a[0].c_str());
    const double flush = a.size() >= 2 ? atof(a[1].c_str()) : 1.0;
    const std::string why = thread_sampler::start(seconds, flush);
    return why.empty() ? debugsrv::ok("profile: sampling") : debugsrv::err("profile: " + why);
}


// "stall <ms> [core] [count] [gap ms]": a host thread above every game thread spins on a core, as
// the hitches that set off the game's "kill DSP channel" (issue #13) do; to test the guard at will
Thread g_stallThread;
std::atomic<bool> g_stalling{false};
int g_stallMs = 0, g_stallCount = 0, g_stallGapMs = 0;

void stall_main(void*) {
    for (int i = 0; i < g_stallCount; ++i) {
        const uint64_t end = armGetSystemTick() + armNsToTicks(uint64_t(g_stallMs) * 1000000);
        while (armGetSystemTick() < end) {}
        if (i + 1 < g_stallCount) svcSleepThread(int64_t(g_stallGapMs) * 1000000);
    }
    g_stalling = false;
}

debugsrv::Reply stall(const debugsrv::Args& a) {
    if (a.empty()) return debugsrv::err("stall <ms> [core] [count] [gap ms]");
    if (g_stalling.exchange(true)) return debugsrv::err("a stall is running");
    if (g_stallThread.handle) threadClose(&g_stallThread);
    g_stallMs = std::max(1, std::min(atoi(a[0].c_str()), 1000));
    const int core = a.size() > 1 ? std::max(0, std::min(atoi(a[1].c_str()), 2)) : 0;
    g_stallCount = a.size() > 2 ? std::max(1, std::min(atoi(a[2].c_str()), 1000)) : 1;
    g_stallGapMs = a.size() > 3 ? std::max(0, std::min(atoi(a[3].c_str()), 10000)) : 1000;
    if (R_FAILED(threadCreate(&g_stallThread, stall_main, nullptr, nullptr, 64 << 10, 0x20, core)) ||
        R_FAILED(threadStart(&g_stallThread))) {
        g_stalling = false;
        return debugsrv::err("thread not started");
    }
    LOG("[debug] stall: %d ms on core %d, %d times, %d ms apart", g_stallMs, core, g_stallCount, g_stallGapMs);
    return debugsrv::ok("stalling");
}

// "evict [now | idle <frames>]": texture eviction (issue #11, gfx/deko/surfaces.cpp)
debugsrv::Reply evict(const debugsrv::Args& a) {
    if (!a.empty() && a[0] == "now") gfxsw::evict_textures_now();
    else if (a.size() > 1 && a[0] == "idle") gfxsw::set_texture_idle_frames(strtoull(a[1].c_str(), nullptr, 10));
    else if (!a.empty()) return debugsrv::err("evict [now | idle <frames>]");
    return debugsrv::ok(gfxsw::texture_eviction_report());
}

// game memory as hex, 16 bytes a line (big-endian words as the game sees them): MEM2 (data, heap) only
debugsrv::Reply peek(const debugsrv::Args& a) {
    if (a.empty()) return debugsrv::err("peek <address> [bytes]");
    const uint32_t addr = uint32_t(strtoul(a[0].c_str(), nullptr, 16)) & ~3u;
    const uint32_t len = std::min<uint32_t>(a.size() > 1 ? uint32_t(strtoul(a[1].c_str(), nullptr, 0)) : 64u, 4096u);
    if (addr < mem::kMem2Start || addr + len > mem::kMem2End || addr + len < addr)
        return debugsrv::err("peek: outside MEM2 (10000000-4FFFFFFF)");
    std::string out;
    char b[16];
    for (uint32_t o = 0; o < len; o += 4) {
        if (o % 16 == 0) {
            snprintf(b, sizeof b, "%s%08X:", o ? "\n" : "", addr + o);
            out += b;
        }
        snprintf(b, sizeof b, " %08X", ld32(addr + o));
        out += b;
    }
    return debugsrv::ok(out + "\n");
}

// a big-endian word into game memory (MEM2), for experiments on the game's data
debugsrv::Reply poke(const debugsrv::Args& a) {
    if (a.size() < 2) return debugsrv::err("poke <address> <word>");
    const uint32_t addr = uint32_t(strtoul(a[0].c_str(), nullptr, 16)) & ~3u;
    const uint32_t v = uint32_t(strtoul(a[1].c_str(), nullptr, 16));
    if (addr < mem::kMem2Start || addr + 4 > mem::kMem2End) return debugsrv::err("poke: outside MEM2 (10000000-4FFFFFFF)");
    const uint32_t old = ld32(addr);
    st32(addr, v);
    LOG("[debug] poke %08X: %08X -> %08X", addr, old, v);
    char b[64];
    snprintf(b, sizeof b, "%08X: %08X -> %08X\n", addr, old, v);
    return debugsrv::ok(b);
}

// "filesel [0|1|2]": inspect or move the file-select Quest Log selector (0..2 = Quest Log 1..3).
debugsrv::Reply filesel(const debugsrv::Args& a) {
    if (!a.empty()) {
        const int slot = atoi(a[0].c_str());
        if (slot < 0 || slot > 2 || !file_select_quit::request_slot(slot))
            return debugsrv::err("filesel [0|1|2]");
        LOG("[debug] file select: requested Quest Log %d", slot + 1);
    }
    const int focus = file_select_quit::focused_slot();
    char b[128];
    snprintf(b, sizeof b, "filesel focus=%d (%s) %s", focus,
             focus >= 0 && focus <= 2 ? ("Quest Log " + std::to_string(focus + 1)).c_str()
             : focus == -1 ? "Quit" : "unknown",
             file_select_quit::quit_selected() ? "[Quit selected]" : "");
    return debugsrv::ok(b);
}

// "replay record NAME | stop | play NAME | wait [s] | status | cancel": input recording and replay on
// top of a portable state (input_replay.h); the debug-server client gets the files with "get replays/NAME.*".
debugsrv::Reply replay(const debugsrv::Args& a) {
    const std::string what = a.empty() ? "status" : a[0];
    if (what == "status") return debugsrv::ok(input_replay::status_text());
    if (what == "record") {
        if (a.size() < 2 || !input_replay::valid_name(a[1]))
            return debugsrv::err("replay record NAME (letters, digits, _ -)");
        if (input_replay::recording()) return debugsrv::err("already recording; replay stop first");
        if (input_replay::replay_busy()) return debugsrv::err("a replay is running");
        const std::string name = a[1];
        const std::string path = input_replay::state_path(name);
        struct Wait {
            std::mutex m;
            bool done = false, ok = false;
            std::string why;
        };
        auto w = std::make_shared<Wait>();
        ss::request_save_portable_path(path, [w, name, path](bool ok, const std::string& why) {
            std::string err = why;
            bool started = false;
            if (ok) started = input_replay::start_recording(name, path, err);
            std::lock_guard<std::mutex> lk(w->m);
            w->done = true;
            w->ok = ok && started;
            w->why = err;
        });
        for (int i = 0; i < 300; i++) {
            {
                std::lock_guard<std::mutex> lk(w->m);
                if (w->done) {
                    if (!w->ok) return debugsrv::err("not recorded: " + (w->why.empty() ? "state save failed" : w->why));
                    return debugsrv::ok(input_replay::status_text() + "\nstate " + path +
                                        " (play now; call 'replay stop' when done)");
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return debugsrv::err("recording start timed out waiting for the portable state save (is a Quest Log being played?)");
    }
    if (what == "stop") {
        if (input_replay::recording()) return debugsrv::ok(input_replay::stop_recording());
        if (input_replay::replay_busy()) {
            input_replay::cancel_replay();
            return debugsrv::ok(input_replay::status_text());
        }
        return debugsrv::ok(input_replay::status_text());
    }
    if (what == "play") {
        if (a.size() < 2 || !input_replay::valid_name(a[1]))
            return debugsrv::err("replay play NAME (letters, digits, _ -)");
        if (input_replay::recording()) return debugsrv::err("a recording is running; replay stop first");
        std::string why;
        if (!input_replay::arm_replay(a[1], why)) return debugsrv::err("not armed: " + why);
        return debugsrv::ok(input_replay::status_text() + " (use 'replay status' or 'replay wait')");
    }
    if (what == "cancel") {
        input_replay::cancel_replay();
        return debugsrv::ok(input_replay::status_text());
    }
    if (what == "wait") {
        int secs = a.size() >= 2 ? atoi(a[1].c_str()) : 120;
        if (secs < 1) secs = 1;
        if (secs > 600) secs = 600;
        const bool done = input_replay::wait_replay(secs * 1000);
        const std::string st = input_replay::status_text();
        return done ? debugsrv::ok(st) : debugsrv::err("replay not finished: " + st);
    }
    return debugsrv::err("replay record NAME | stop | play NAME | wait [seconds] | status | cancel");
}

debugsrv::Reply quit(const debugsrv::Args&) {
    debugsrv::Reply r = debugsrv::ok("quitting");
    r.after = [] {
        LOG("[debug] quit requested");
        debugsrv::stop();
        g_quit = true;
    };
    return r;
}

}  // namespace

void start() {
    std::string on;
    if (!hostui::get(switch_settings::kKeyDebugServer, on) || on != "1") return;
    g_port = kPort;
    // a console under test from the computer is often left alone for minutes: no auto-sleep while the server runs
    appletSetAutoSleepDisabled(true);
    LOG("[debug] auto-sleep off while the debug server runs");
    debugsrv::add_command("info", "info                   build, frame, stage, heap, battery, address", info);
#ifdef WWHD_HEAP_CENSUS
    ::heap_census::register_commands();  // (this fork, memory round 2) heap_census_switch.cpp
#endif
    debugsrv::add_command("warps", "warps                  the warp destinations, numbered", warps);
    debugsrv::add_command("warp", "warp <n> | warp <stage> [room] [point]", warp);
    debugsrv::add_command("shot", "shot [game]            PNG of the next frame (game: the game's picture alone)", shot);
    debugsrv::add_command("reload", "reload                 restart: the forwarder loads the NRO again (put it first)", reload);
    debugsrv::add_command("prepare", "prepare start|stop|status  the Prepare graphics sweep", prepare);
    debugsrv::add_command("scanbench", "scanbench              time reading the game's shader programs (log)", scanbench);
    debugsrv::add_command("shaderthreads", "shaderthreads [0-3]    shader compile threads: 0 auto, 1-3", shaderthreads);
    debugsrv::add_command("shaderwait", "shaderwait [0-3]       draws of a compiling shader: 0 skip, 1 items, 2 +events, 3 always",
                          shaderwait);
    debugsrv::add_command("shadowscale", "shadowscale [0.5|1|2]   (test) the shadow maps' scale", shadowscale);
    debugsrv::add_command("shadowmode", "shadowmode [stability|new|off]  shadow mode radio (new by default)",
                          shadowmode);
    debugsrv::add_command("shadowuniform", "shadowuniform [0|1]    (A/B) Consistent shadow detail (on by default)",
                          shadowuniform);
    debugsrv::add_command("shadowdiag", "shadowdiag [normal|noblur] [0|1]  (diagnostic) shadow-wave switches (not saved)",
                          shadowdiag);
    debugsrv::add_command("wind", "wind [0|1]             (diagnostic) freeze wind sway (foliage, J3D actors, weather sprites; not saved)", wind);
    debugsrv::add_command("shadowprobe", "shadowprobe list | capture [frames] [interval]  (diagnostic) surface list / raw shadowprobe.bin",
                          shadowprobe);
    debugsrv::add_command("shadowtrace", "shadowtrace [on|off|mark TEXT|dump|clear]  (diagnostic) sun-shadow trace in memory", shadowtrace);
    debugsrv::add_command("aniso", "aniso [1|2|4|8|16]    anisotropic filtering level (not saved)", aniso);
    debugsrv::add_command("noao", "noao [0|1]             (test) skip the ambient-occlusion pass", noao);
    debugsrv::add_command("miiverse", "miiverse [0|1]         (test) 0 parks the Miiverse thread", miiverse);
    debugsrv::add_command("profile", "profile [s] [flush_s] | status   sample the main and render threads (logs/prof_*.samples)",
                          profile);
    debugsrv::add_command("dspguard", "dspguard [0|1]         the game's DSP-overload guard: 1 its own, 0 off", dspguard);
    debugsrv::add_command("clockrate", "clockrate [1-4]        the game clock's rate (as fast forward sets it)", clockrate);
    debugsrv::add_command("targetmemo2", "targetmemo2 [0|1]      target memo by state words + same-frame skip", targetmemo2);
    debugsrv::add_command("asynccopy", "asynccopy [0|1]        vertex copies on a copy thread (core 3)", asynccopy);
    debugsrv::add_command("drawruns", "drawruns [0|1]         same-state draw detection (no hold)", drawruns);
    debugsrv::add_command("drawreplay", "drawreplay [0|1]       replay same-state draws with their changed blocks", drawreplay);
    debugsrv::add_command("drawdirect", "drawdirect [0|1]       a continuation replays itself, not via the planner", drawdirect);
    debugsrv::add_command("scene", "scene [on|off]         the scene report: draws by object, textures, files, threads", scene_cmd);
    debugsrv::add_command("extend", "extend [mask]          (test) the draw continuation's wider parts: 1 vertex buffers, 2 index list, 4 fetch shader, 8 pixel blocks", extend_cmd);
    debugsrv::add_command("recentcaches", "recentcaches [0|1]     the title-screen round's three draw caches", recentcaches);
    debugsrv::add_command("asynccopyspin", "asynccopyspin [us]     (test) the copy thread's spin before it sleeps", asynccopyspin);
    debugsrv::add_command("rtcores", "rtcores [pref mask]    (test) the render thread's preferred core and core mask", rtcores);
    debugsrv::add_command("malloc", "malloc                 heap use (mallinfo; stalls allocations for ms)", malloc_info);
    debugsrv::add_command("coreprobe", "coreprobe [core] [s] [prio]  how much of a core a spinning thread gets (test)", coreprobe);
    debugsrv::add_command("core3", "core3 [0|1]            background shader compiles on core 3 (test)", core3);
    debugsrv::add_command("guestcore3", "guestcore3 [0|1]       guest threads of cores 0/2 also on core 3 (test)", guestcore3);
    debugsrv::add_command("workerboost", "workerboost [0|1]      sead worker threads at priority 0x2B (test, not saved)", workerboost);
    debugsrv::add_command("tick_us", "tick_us [us]           scheduler tick period delivering deferred wakes (test, not saved)", tick_us);
    debugsrv::add_command("core2host", "core2host [0|2]        emulated-core-2 threads prefer host core 0 or 2 (test, not saved)", core2host);
    debugsrv::add_command("pacing", "pacing [0|1]           frame pacing: 1 swap interval the game's, 0 always 1", pacing);
    debugsrv::add_command("hudmark", "hudmark [0|1]          FXAA at the game's HUD start, 0 the guess alone (not saved)", hudmark);
    debugsrv::add_command("bloom", "bloom [0|1]            the Switch tab's Bloom (not saved)", bloom);
    debugsrv::add_command("blur", "blur [0|1]             the Switch tab's Distance blur (not saved)", blur);
    debugsrv::add_command("fsr", "fsr [0|1]              FSR 1 in the present pass (not saved)", fsr);
    debugsrv::add_command("fxaa", "fxaa [0|1]             edge smoothing (FXAA, not saved)", fxaa);
    debugsrv::add_command("stall", "stall <ms> [core] [n] [gap]  spin above the game threads (audio guard tests)", stall);
    debugsrv::add_command("evict", "evict [now | idle <n>] texture eviction: now, or after n unused frames", evict);
    debugsrv::add_command("bgshaders", "bgshaders [start]      background shaders: start / status", bgshaders);
    debugsrv::add_command("filesel", "filesel [0|1|2]       inspect or select a Quest Log on the file select screen", filesel);
    debugsrv::add_command("replay", "replay record NAME|stop|play NAME|wait [s]|status|cancel   input + state recording/replay", replay);
    bench::register_commands();  // (this fork) "bench": docs/perf-test.md
#ifdef WWHD_PGO_GEN
    pgo::register_commands();  // (this fork) a training build (cmake WWHD_PGO=GEN, docs/pgo.md): "pgo"
#endif
    debugsrv::add_command("quit", "quit                   end the program", quit);
    debugsrv::add_command("peek", "peek <addr> [bytes]    game memory (MEM2) as hex words", peek);
    debugsrv::add_command("poke", "poke <addr> <word>     write a word of game memory (MEM2)", poke);
    debugsrv::Config c;
    c.port = g_port;
    c.root = host::config_dir();
    c.log = [](const char* line) { LOG("%s", line); };
    c.threadStart = [] { host::raise_thread_priority(); };
    g_running = debugsrv::start(c);
    if (g_running)
        LOG("[debug] server listening on %s:%d (Dev tab > Debug server, settings.ini %s=1; client: "
            "tools/switch/wwhd_debug.py; local network only, no password)", ip_text().c_str(), g_port,
            switch_settings::kKeyDebugServer);
}

bool quit_requested() { return g_quit.load(std::memory_order_relaxed); }
void request_quit() {
    LOG("[quit] quit requested");
    debugsrv::stop();
    g_quit = true;
}
bool running() { return g_running; }
int port() { return g_port; }

}  // namespace debug_switch
