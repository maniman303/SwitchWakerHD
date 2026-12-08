// Frame profile (frame_profile.h): the scopes, the in-memory window and its [fprof] report line.
#include "frame_profile.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "render_prof.h"
#include "runtime.h"

namespace fprof {

std::atomic<bool> g_on{false};

namespace {
constexpr uint64_t kWindow = 120;  // swaps per report

struct Sum {
    std::atomic<uint64_t> total{0}, self{0};
};
Sum g_sum[kParts];
std::atomic<uint64_t> g_frames{0};

// the scopes open on this thread, innermost last: each holds the time its children took, so a scope's
// self time is its own span minus them
struct Open {
    Part part;
    uint64_t children;
};
thread_local Open t_open[32];
thread_local int t_depth = 0;

std::mutex g_mutex;
std::string g_report;

const char* const kNames[kParts] = {
    "logic", "physics", "asset load", "shadow pass", "game wait", "base shape", "shading", "shadow draws",
    "render other", "present path", "gpu wait", "render wait", "gpu draw", "gpu clear", "gpu copy",
    "gpu present", "gpu post", "gpu other", "gpu idle"};
static_assert(sizeof kNames / sizeof kNames[0] == kParts, "a name per part");

void reset_window() {
    for (Sum& s : g_sum) {
        s.total.store(0, std::memory_order_relaxed);
        s.self.store(0, std::memory_order_relaxed);
    }
    g_frames.store(0, std::memory_order_relaxed);
}
}  // namespace

void start() {
    const char* e = getenv("WWHD_FRAME_PROFILE");
    const bool on = e && *e && strcmp(e, "0") != 0;
    g_on.store(on, std::memory_order_release);
    LOG("[fprof] frame profile %s%s", on ? "on" : "off", e ? " (WWHD_FRAME_PROFILE)" : "");
}

void set_enabled(bool on) {
    if (on == enabled()) return;
    if (!on) {
        g_on.store(false, std::memory_order_release);  // scopes still open add nothing after this
        reset_window();
        std::lock_guard<std::mutex> lk(g_mutex);
        g_report.clear();
    } else {
        reset_window();
        g_on.store(true, std::memory_order_release);
    }
    LOG("[fprof] frame profile %s (Dev tab)", on ? "on" : "off");
}

Scope::Scope(Part p) : part(p), started(0) {
    if (!enabled() || t_depth >= int(sizeof t_open / sizeof t_open[0])) return;
    if (t_depth && t_open[t_depth - 1].part == p) return;  // the same part is already being timed here
    started = rprof::now_ns();
    t_open[t_depth++] = {p, 0};
}

Scope::~Scope() {
    if (!started) return;
    const uint64_t elapsed = rprof::now_ns() - started;
    const Open open = t_open[--t_depth];
    if (!enabled()) return;
    const uint64_t self = elapsed > open.children ? elapsed - open.children : 0;
    g_sum[part].total.fetch_add(elapsed, std::memory_order_relaxed);
    g_sum[part].self.fetch_add(self, std::memory_order_relaxed);
    if (t_depth) t_open[t_depth - 1].children += elapsed;
}

void add(Part p, uint64_t ns) {
    if (!ns || !enabled()) return;
    if (t_depth && t_open[t_depth - 1].part == p) return;  // the open scope of this part already covers it
    g_sum[p].total.fetch_add(ns, std::memory_order_relaxed);
    g_sum[p].self.fetch_add(ns, std::memory_order_relaxed);
    if (t_depth) t_open[t_depth - 1].children += ns;
}

void frame_end() {
    if (!enabled()) return;
    // the first swap of a window drops what ran before it (boot, loading): the report is steady-state
    if (!g_frames.load(std::memory_order_relaxed)) reset_window();
    if ((g_frames.fetch_add(1, std::memory_order_relaxed) + 1) % kWindow) return;
    uint64_t total[kParts], self[kParts];
    for (int i = 0; i < kParts; i++) {
        total[i] = g_sum[i].total.exchange(0, std::memory_order_relaxed);
        self[i] = g_sum[i].self.exchange(0, std::memory_order_relaxed);
    }
    std::string out = "[fprof] " + std::to_string(kWindow) + " frames:";
    bool any = false;
    for (int i = 0; i < kParts; i++) {
        if (!total[i]) continue;
        char item[96];
        const double ms = double(total[i]) / 1e6 / double(kWindow);
        if (total[i] == self[i])
            snprintf(item, sizeof item, "%s %s %.2f", any ? ";" : "", kNames[i], ms);
        else
            snprintf(item, sizeof item, "%s %s %.2f (self %.2f)", any ? ";" : "", kNames[i], ms,
                     double(self[i]) / 1e6 / double(kWindow));
        out += item;
        any = true;
    }
    if (!any) return;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_report = out;
    }
    LOG("%s", out.c_str());
}

std::string latest_report() {
    std::lock_guard<std::mutex> lk(g_mutex);
    return g_report;
}

}  // namespace fprof
