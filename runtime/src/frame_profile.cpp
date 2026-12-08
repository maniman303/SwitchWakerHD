// Frame profile (frame_profile.h): the scopes, the pass tags, the counters, the in-memory window and
// its [fprof] report block.
#include "frame_profile.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "gx2/gx2_cmd.h"
#include "render_prof.h"
#include "runtime.h"

namespace fprof {

std::atomic<bool> g_on{false};

namespace detail {

thread_local Tag t_tag = kTagOther;
Counters g_counters;

}  // namespace detail

namespace {

constexpr uint64_t kWindow = 120;  // swaps per report

struct Sum {
    std::atomic<uint64_t> total{0}, self{0};
};
Sum g_sum[kParts];
std::atomic<uint64_t> g_frames{0};
std::atomic<uint64_t> g_rootNs{0};  // the sum of all parts' self time, by construction
std::atomic<uint64_t> g_wait[kWaitSites];

// the scopes open on this thread, innermost last: each holds the time its children took, so a scope's
// self time is its own span minus them
struct Open {
    Part part;
    uint64_t children;
};
thread_local Open t_open[32];
thread_local int t_depth = 0;
// the tag the commands carry now: process-wide, not per thread. The game records display lists on more than
// one thread and the scene's lists are replayed later, so a per-thread "last tag" made one thread's tag stick
// for everyone (every draw counted under the HUD once the first layout root was drawn).
std::atomic<int> g_emitTag{kTagOther};

std::mutex g_mutex;
std::string g_report;
std::atomic<int> g_enableRequest{-1};  // -1 none, 0 off, 1 on: applied by the render thread at a swap

const char* const kPartNames[kParts] = {
    "logic", "physics", "asset load", "shadow pass", "game wait", "base shape", "shading", "shadow draws",
    "render other", "present path", "gpu wait", "render wait", "gpu draw", "gpu clear", "gpu copy",
    "gpu present", "gpu post", "gpu other", "gpu idle"};
static_assert(sizeof kPartNames / sizeof kPartNames[0] == kParts, "a name per part");
const char* const kTagNames[kTagCount] = {"other", "shadow", "main", "hud", "post", "present", "overlay"};
static_assert(sizeof kTagNames / sizeof kTagNames[0] == kTagCount, "a name per tag");
const char* const kWaitNames[kWaitSites] = {"flip", "DrawDone", "CopySurface", "vsync", "save state", "other"};

// ---- counters: cumulative per tag (render thread), the window is a difference
uint64_t g_countBase[kTagCount][kCounters];

// ---- sampled draw cost: log2 histogram (us) and the slowest draws of the window
constexpr int kHistBuckets = 32;
uint64_t g_histDraw[kHistBuckets], g_histIndex[kHistBuckets], g_histDrawN = 0, g_histIndexN = 0;
struct TopDraw {
    uint64_t ns = 0;
    uint64_t stage[5]{};  // lookup, index, resource, state, submit (scaled as ns)
    uint32_t vs = 0, ps = 0, count = 0, indexBytes = 0;
    uint8_t prim = 0, tag = 0;
};
constexpr int kTopDraws = 8;
TopDraw g_top[kTopDraws];

int bucket(uint64_t v) {
    if (!v) return 0;
    return std::min(64 - __builtin_clzll(v), kHistBuckets - 1);
}
// the lower bound of a histogram bucket, in its unit
uint64_t percentile(const uint64_t* hist, uint64_t n, double p) {
    if (!n) return 0;
    const uint64_t want = std::max<uint64_t>(1, uint64_t(double(n) * p));
    uint64_t seen = 0;
    for (int b = 0; b < kHistBuckets; b++) {
        seen += hist[b];
        if (seen >= want) return b ? (1ull << (b - 1)) : 0;
    }
    return 0;
}

// ---- the frame history: a fixed ring, written only on request
constexpr uint32_t kHistory = 600;
struct History {
    uint32_t frame = 0, intervalUs = 0, draws = 0;
    uint16_t partMs100[kParts]{};  // 0.1 ms, saturated
    uint8_t tag = 0, hold = 0, pad[2]{};
};
History g_history[kHistory];
uint32_t g_historyNext = 0;  // records written (mod kHistory)
uint64_t g_historyFrame = 0, g_lastSwapNs = 0, g_lastPart[kParts]{}, g_lastDraws = 0;
std::atomic<bool> g_dumpRequested{false};

void reset_window() {
    for (Sum& s : g_sum) {
        s.total.store(0, std::memory_order_relaxed);
        s.self.store(0, std::memory_order_relaxed);
    }
    for (std::atomic<uint64_t>& w : g_wait) w.store(0, std::memory_order_relaxed);
    g_rootNs.store(0, std::memory_order_relaxed);
    g_frames.store(0, std::memory_order_relaxed);
}

// one record per swap, from the difference to the previous one (the window reset sets them back to 0)
void record_history(bool hold) {
    const uint64_t now = rprof::now_ns();
    History& h = g_history[g_historyNext % kHistory];
    ++g_historyNext;
    h.frame = uint32_t(g_historyFrame++);
    h.intervalUs = g_lastSwapNs && now > g_lastSwapNs ? uint32_t(std::min<uint64_t>((now - g_lastSwapNs) / 1000, UINT32_MAX)) : 0;
    g_lastSwapNs = now;
    for (int i = 0; i < kParts; i++) {
        const uint64_t cur = g_sum[i].total.load(std::memory_order_relaxed);
        const uint64_t delta = cur >= g_lastPart[i] ? cur - g_lastPart[i] : 0;
        g_lastPart[i] = cur;
        h.partMs100[i] = uint16_t(std::min<uint64_t>(delta / 100000, UINT16_MAX));  // 0.1 ms
    }
    uint64_t draws = 0;
    for (int t = 0; t < kTagCount; t++) draws += detail::g_counters.v[t][kCountDraws];
    h.draws = uint32_t(std::min<uint64_t>(draws >= g_lastDraws ? draws - g_lastDraws : 0, UINT32_MAX));
    g_lastDraws = draws;
    h.tag = uint8_t(detail::t_tag);
    h.hold = hold ? 1 : 0;
}

void write_history() {
    FILE* f = fopen(kHistoryPath, "w");
    if (!f) {
        LOG("[fprof] cannot write %s", kHistoryPath);
        return;
    }
    fprintf(f, "# frame interval_ms draws tag hold");
    for (const char* n : kPartNames) fprintf(f, " %s", n);
    fprintf(f, "\n");
    const uint32_t n = std::min(g_historyNext, kHistory);
    for (uint32_t k = g_historyNext - n; k < g_historyNext; k++) {
        const History& h = g_history[k % kHistory];
        fprintf(f, "%u %.2f %u %s %u", h.frame, h.intervalUs / 1000.0, h.draws, kTagNames[h.tag], unsigned(h.hold));
        for (uint16_t v : h.partMs100) fprintf(f, " %.1f", v / 10.0);
        fprintf(f, "\n");
    }
    fclose(f);
    LOG("[fprof] frame history: %u frames to %s", n, kHistoryPath);
}

}  // namespace

const char* tag_name(Tag t) { return t >= 0 && t < kTagCount ? kTagNames[t] : "?"; }
const char* wait_name(WaitSite s) { return s >= 0 && s < kWaitSites ? kWaitNames[s] : "?"; }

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
    // a new window starts from the counters as they are now (nothing from an earlier window leaks in)
    for (int t = 0; t < kTagCount; t++)
        for (int c = 0; c < kCounters; c++) g_countBase[t][c] = detail::g_counters.v[t][c];
    memset(g_histDraw, 0, sizeof g_histDraw);
    memset(g_histIndex, 0, sizeof g_histIndex);
    g_histDrawN = g_histIndexN = 0;
    for (TopDraw& d : g_top) d = TopDraw{};
    g_lastSwapNs = 0;  // the history's next interval starts here, not at the last enabled frame
    LOG("[fprof] frame profile %s (Dev tab)", on ? "on" : "off");
}

Scope::Scope(Part p, int waitSite) : part(p), started(0), site(waitSite) {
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
    if (t_depth)
        t_open[t_depth - 1].children += elapsed;
    else
        g_rootNs.fetch_add(elapsed, std::memory_order_relaxed);
    if (site >= 0) g_wait[site].fetch_add(elapsed, std::memory_order_relaxed);  // the outermost wait of this site
}

void add(Part p, uint64_t ns) {
    if (!ns || !enabled()) return;
    if (t_depth && t_open[t_depth - 1].part == p) return;  // the open scope of this part already covers it
    g_sum[p].total.fetch_add(ns, std::memory_order_relaxed);
    g_sum[p].self.fetch_add(ns, std::memory_order_relaxed);
    if (t_depth)
        t_open[t_depth - 1].children += ns;
    else
        g_rootNs.fetch_add(ns, std::memory_order_relaxed);
}

void wait_site(WaitSite s, uint64_t ns) {
    if (!ns || !enabled() || s < 0 || s >= kWaitSites) return;
    if (t_depth && t_open[t_depth - 1].part == kMainWait) return;  // the enclosing wait scope covers it
    g_wait[s].fetch_add(ns, std::memory_order_relaxed);
}

void set_tag(Tag t) {
    if (!enabled()) return;
    int was = g_emitTag.load(std::memory_order_relaxed);
    while (was != int(t) && !g_emitTag.compare_exchange_weak(was, int(t), std::memory_order_relaxed)) {}
    if (was == int(t)) return;               // already the tag: nothing to send
    gx2::profile_tag(uint32_t(t));  // host-only: a recorded tag would be replayed with its list, out of order
}

PassTag::PassTag(Tag t) : prev(Tag(g_emitTag.load(std::memory_order_relaxed))) { set_tag(t); }
PassTag::~PassTag() { set_tag(prev); }

void execute_tag(Tag t) { detail::t_tag = t >= 0 && t < kTagCount ? t : kTagOther; }

void draw_sample(uint64_t ns, uint32_t prim, uint32_t count, uint32_t vs, uint32_t ps, uint32_t indexBytes,
                 const uint64_t* stage) {
    if (!enabled() || !ns) return;
    g_histDraw[bucket(ns / 1000)]++;  // us
    if (indexBytes) {
        g_histIndex[bucket(indexBytes)]++;
        ++g_histIndexN;
    }
    ++g_histDrawN;
    if (ns <= g_top[kTopDraws - 1].ns) return;
    TopDraw v;
    v.ns = ns;
    v.vs = vs;
    v.ps = ps;
    v.count = count;
    v.indexBytes = indexBytes;
    v.prim = uint8_t(prim);
    v.tag = uint8_t(detail::t_tag);
    if (stage) memcpy(v.stage, stage, sizeof v.stage);
    int i = kTopDraws - 1;
    while (i > 0 && g_top[i - 1].ns < v.ns) {
        g_top[i] = g_top[i - 1];
        --i;
    }
    g_top[i] = v;
}

void request_history_dump() { g_dumpRequested.store(true, std::memory_order_relaxed); }

void request_enabled(bool on) { g_enableRequest.store(on ? 1 : 0, std::memory_order_relaxed); }

void frame_end(bool hold) {
    // a request from another thread (the debug server): the window's arrays belong to this one
    if (const int req = g_enableRequest.exchange(-1, std::memory_order_relaxed); req >= 0) set_enabled(req != 0);
    if (!enabled()) return;
    // the first swap of a window drops what ran before it (boot, loading): the report is steady-state
    if (!g_frames.load(std::memory_order_relaxed)) reset_window();
    record_history(hold);
    if (g_dumpRequested.exchange(false, std::memory_order_relaxed)) write_history();
    if ((g_frames.fetch_add(1, std::memory_order_relaxed) + 1) % kWindow) return;

    uint64_t total[kParts], self[kParts];
    for (int i = 0; i < kParts; i++) {
        total[i] = g_sum[i].total.exchange(0, std::memory_order_relaxed);
        self[i] = g_sum[i].self.exchange(0, std::memory_order_relaxed);
        g_lastPart[i] = 0;  // the window starts empty again
    }
    const uint64_t root = g_rootNs.exchange(0, std::memory_order_relaxed);
    uint64_t waits[kWaitSites];
    for (int i = 0; i < kWaitSites; i++) waits[i] = g_wait[i].exchange(0, std::memory_order_relaxed);

    std::string out;
    char line[1600];
    auto add_line = [&](const char* fmt, auto... args) {
        snprintf(line, sizeof line, fmt, args...);
        out += line;
        out += '\n';
    };

    // ---- parts
    std::string parts;
    bool any = false;
    for (int i = 0; i < kParts; i++) {
        if (!total[i]) continue;
        char item[128];
        const double ms = double(total[i]) / 1e6 / double(kWindow);
        if (total[i] == self[i])
            snprintf(item, sizeof item, "%s %s %.2f", any ? ";" : "", kPartNames[i], ms);
        else
            snprintf(item, sizeof item, "%s %s %.2f (self %.2f)", any ? ";" : "", kPartNames[i], ms,
                     double(self[i]) / 1e6 / double(kWindow));
        parts += item;
        any = true;
    }
    if (any) add_line("[fprof] %llu frames:%s", (unsigned long long)kWindow, parts.c_str());

    // ---- waits by site
    std::string waitText;
    for (int i = 0; i < kWaitSites; i++) {
        if (!waits[i]) continue;
        char item[64];
        snprintf(item, sizeof item, "%s %s %.2f", waitText.empty() ? "" : ";", kWaitNames[i], waits[i] / 1e6 / double(kWindow));
        waitText += item;
    }
    if (!waitText.empty()) add_line("[fprof] game waits ms/frame:%s", waitText.c_str());

    // ---- counters per pass tag
    for (int t = 0; t < kTagCount; t++) {
        uint64_t v[kCounters];
        bool tagAny = false;
        for (int c = 0; c < kCounters; c++) {
            v[c] = detail::g_counters.v[t][c] - g_countBase[t][c];
            g_countBase[t][c] = detail::g_counters.v[t][c];
            tagAny |= v[c] != 0;
        }
        if (!tagAny) continue;
        std::string s;
        auto item = [&](const char* name, uint64_t n, const char* unit = "") {
            if (!n) return;
            char b[48];
            snprintf(b, sizeof b, "%s %s %llu%s", s.empty() ? "" : ",", name, (unsigned long long)n, unit);
            s += b;
        };
        auto mib = [&](const char* name, uint64_t bytes) {
            if (!bytes) return;
            char b[48];
            snprintf(b, sizeof b, "%s %s %.2f MiB", s.empty() ? "" : ",", name, bytes / 1048576.0);
            s += b;
        };
        item("draws", v[kCountDraws]);
        item("inst", v[kCountInstanced]);
        item("tris", v[kCountTriangles]);
        item("verts", v[kCountVertices]);
        item("tex", v[kCountTextureBinds]);
        item("targets", v[kCountTargetChanges]);
        item("barriers", v[kCountBarriers]);
        item("full barriers", v[kCountFullBarriers]);
        item("clears", v[kCountClears]);
        item("copies", v[kCountCopies]);
        item("scans", v[kCountScans]);
        item("invalidates", v[kCountInvalidates]);
        item("submits", v[kCountSubmits]);
        item("uploads", v[kCountUploads]);
        item("shadow draws", v[kCountShadowDraws]);
        item("shader waits", v[kCountShaderWaits]);
        item("skipped for shaders", v[kCountSkippedShader]);
        item("shader translations", v[kCountShaderTranslations]);
        mib("index", v[kCountIndexBytes]);
        mib("uploaded", v[kCountUploadBytes]);
        auto ms = [&](const char* name, uint64_t ns) {
            if (!ns) return;
            char b[48];
            snprintf(b, sizeof b, "%s %s %.2f ms", s.empty() ? "" : ",", name, ns / 1e6 / double(kWindow));
            s += b;
        };
        ms("lookup", v[kCountLookupNs]);
        ms("indices", v[kCountIndexNs]);
        ms("resources", v[kCountResourceNs]);
        ms("state", v[kCountStateNs]);
        ms("submit", v[kCountSubmitNs]);
        add_line("[fprof] %s: %s", kTagNames[t], s.c_str());
    }

    // ---- sampled draw cost
    if (g_histDrawN) {
        char slowest[700] = "";
        int k = 0;
        for (int i = 0; i < kTopDraws && g_top[i].ns && k < int(sizeof slowest) - 100; i++)
            k += snprintf(slowest + k, sizeof slowest - k,
                          "%s %.0f us %s prim %u n %u idx %u vs %08X ps %08X [lookup %.0f index %.0f resource %.0f "
                          "state %.0f submit %.0f]",
                          i ? ";" : "", g_top[i].ns / 1e3, kTagNames[g_top[i].tag], unsigned(g_top[i].prim),
                          g_top[i].count, g_top[i].indexBytes, g_top[i].vs, g_top[i].ps, g_top[i].stage[0] / 1e3,
                          g_top[i].stage[1] / 1e3, g_top[i].stage[2] / 1e3, g_top[i].stage[3] / 1e3,
                          g_top[i].stage[4] / 1e3);
        add_line("[fprof] draw cost us (%llu sampled): ~p50 %llu ~p90 %llu ~p99 %llu; index bytes ~p50 %llu ~p90 %llu; slowest:%s",
                 (unsigned long long)g_histDrawN, (unsigned long long)percentile(g_histDraw, g_histDrawN, 0.50),
                 (unsigned long long)percentile(g_histDraw, g_histDrawN, 0.90),
                 (unsigned long long)percentile(g_histDraw, g_histDrawN, 0.99),
                 (unsigned long long)percentile(g_histIndex, g_histIndexN, 0.50),
                 (unsigned long long)percentile(g_histIndex, g_histIndexN, 0.90), slowest);
        memset(g_histDraw, 0, sizeof g_histDraw);
        memset(g_histIndex, 0, sizeof g_histIndex);
        g_histDrawN = g_histIndexN = 0;
        for (TopDraw& d : g_top) d = TopDraw{};
    }

    // ---- check: the parts' self times telescope to the root spans
    uint64_t selfSum = 0;
    for (int i = 0; i < kParts; i++) {
        selfSum += self[i];
        if (self[i] > total[i])
            LOG("[fprof check] %s self %.2f ms > total %.2f ms", kPartNames[i], self[i] / 1e6, total[i] / 1e6);
    }
    if (root && (selfSum > root ? selfSum - root : root - selfSum) > root / 100 + 1000000)
        LOG("[fprof check] sum of self %.2f ms != root spans %.2f ms", selfSum / 1e6, root / 1e6);

    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_report = out;
    }
    size_t p = 0;
    while (p < out.size()) {
        const size_t e = out.find('\n', p);
        LOG("%s", out.substr(p, e - p).c_str());
        p = e + 1;
    }
}

std::string latest_report() {
    std::lock_guard<std::mutex> lk(g_mutex);
    return g_report;
}

}  // namespace fprof
