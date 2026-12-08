// scene_report.h: the tables and the report's text. Render-thread tables are plain arrays (single writer);
// the file table is shared, so it has a lock (reads are rare next to a frame).
#include "scene_report.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "runtime.h"

namespace threads { std::string sched_text(); void sched_reset(); }  // threads.cpp

namespace scene_report {
namespace {
std::atomic<bool> g_on{false};

uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}

// ---- draws by object: the same program pair, vertex and index buffer, textures = one object
struct DrawEntry {
    uint32_t vs = 0, ps = 0, vb = 0, ib = 0, texCount = 0, instances = 0, vsSize = 0;
    bool grass = false;
    uint64_t tex = 0;
    uint32_t draws = 0, tris = 0, verts = 0;
    // (2026-12-08) this object's consecutive runs: a run of L draws could be one draw (instanced or merged)
    // without reordering anything. runs: how many there were, maxRun: the longest
    uint32_t runs = 0, maxRun = 0, runLen = 0;
    bool used = false;
};
constexpr size_t kDraws = 4096;
DrawEntry g_draws[kDraws];
uint64_t g_continued = 0, g_heldPieces = 0;  // draws the continuation path took; pieces of held runs
size_t g_lastDraw = SIZE_MAX;  // the entry of the previous draw: a run continues only into it

void add_draw(const DrawEntry& d) {
    uint64_t h = mix(mix(mix(d.vs, d.ps), mix(d.vb, d.ib)), d.tex);
    for (size_t i = 0; i < kDraws; ++i) {
        const size_t at = (h + i) & (kDraws - 1);
        DrawEntry& e = g_draws[at];
        if (!e.used) {
            e = d;
            e.used = true;
            e.draws = 1;
            e.runs = 1;
            e.runLen = 1;
            e.maxRun = 1;
            g_lastDraw = at;
            return;
        }
        if (e.vs == d.vs && e.ps == d.ps && e.vb == d.vb && e.ib == d.ib && e.tex == d.tex) {
            ++e.draws;
            e.tris += d.tris;
            e.verts += d.verts;
            if (g_lastDraw == at) {
                ++e.runLen;
                if (e.runLen > e.maxRun) e.maxRun = e.runLen;
            } else {
                ++e.runs;
                e.runLen = 1;
            }
            g_lastDraw = at;
            return;
        }
    }
}

// ---- textures: binds and uploads by surface address
struct TexEntry {
    uint32_t surface = 0, width = 0, height = 0, binds = 0, uploads = 0;
    bool used = false;
};
constexpr size_t kTextures = 2048;
TexEntry g_texBinds[kTextures], g_texUploads[kTextures];

template <size_t N>
TexEntry& tex_slot(TexEntry (&table)[N], uint32_t surface, uint32_t width, uint32_t height) {
    uint64_t h = mix(surface, 0x7E7E7E7E);
    for (size_t i = 0; i < N; ++i) {
        TexEntry& e = table[(h + i) & (N - 1)];
        if (!e.used) {
            e.used = true;
            e.surface = surface;
            e.width = width;
            e.height = height;
            return e;
        }
        if (e.surface == surface) return e;
    }
    return table[h & (N - 1)];  // full: the slot (approximate then)
}

// ---- shader translations by program address
struct ShaderEntry {
    uint32_t program = 0, size = 0, count = 0;
    bool used = false;
};
constexpr size_t kShaders = 1024;
ShaderEntry g_shaders[kShaders];

// ---- files read (any thread)
struct FileEntry {
    uint64_t reads = 0, bytes = 0;
};
std::mutex g_fileMutex;
std::unordered_map<std::string, FileEntry> g_files;
uint64_t g_fileReads = 0, g_fileBytes = 0;

std::string hex(uint32_t v) {
    char b[12];
    snprintf(b, sizeof b, "%08X", v);
    return b;
}
std::string kib(uint64_t bytes) {
    char b[32];
    snprintf(b, sizeof b, "%.1f KiB", double(bytes) / 1024.0);
    return b;
}
}  // namespace

bool on() { return g_on.load(std::memory_order_relaxed); }

void set_on(bool on) {
    if (on && !g_on.exchange(true)) {  // a new window
        g_continued = g_heldPieces = 0;
        g_lastDraw = SIZE_MAX;
        threads::sched_reset();  // the thread table measures from here
        memset(g_draws, 0, sizeof g_draws);
        memset(g_texBinds, 0, sizeof g_texBinds);
        memset(g_texUploads, 0, sizeof g_texUploads);
        memset(g_shaders, 0, sizeof g_shaders);
        std::lock_guard<std::mutex> lk(g_fileMutex);
        g_files.clear();
        g_fileReads = g_fileBytes = 0;
    } else if (!on) {
        g_on.store(false);
    }
}

void draw(uint32_t vsProgram, uint32_t psProgram, uint32_t vb, uint32_t ib, uint32_t vertices,
          uint32_t triangles, uint32_t instances, uint64_t textures, uint32_t textureCount, uint32_t vsSize,
          bool grass) {
    if (!on()) return;
    DrawEntry d;
    d.vs = vsProgram, d.ps = psProgram, d.vb = vb, d.ib = ib;
    d.verts = vertices, d.tris = triangles, d.instances = instances;
    d.tex = textures, d.texCount = textureCount;
    d.vsSize = vsSize, d.grass = grass;
    add_draw(d);
}

void continued() {
    if (on()) ++g_continued;
}

void held_pieces(uint32_t pieces) {
    if (on()) g_heldPieces += pieces;
}

void texture_bind(uint32_t surface, uint32_t width, uint32_t height) {
    if (!on()) return;
    ++tex_slot(g_texBinds, surface, width, height).binds;
}

void texture_upload(uint32_t surface, uint32_t width, uint32_t height) {
    if (!on()) return;
    ++tex_slot(g_texUploads, surface, width, height).uploads;
}

void shader_translate(uint32_t program, uint32_t size) {
    if (!on()) return;
    uint64_t h = mix(program, size);
    for (size_t i = 0; i < kShaders; ++i) {
        ShaderEntry& e = g_shaders[(h + i) & (kShaders - 1)];
        if (!e.used) {
            e.used = true;
            e.program = program;
            e.size = size;
            e.count = 1;
            return;
        }
        if (e.program == program && e.size == size) {
            ++e.count;
            return;
        }
    }
}

void file_read(const char* path, uint64_t bytes) {
    if (!on() || !path) return;
    std::lock_guard<std::mutex> lk(g_fileMutex);
    FileEntry& e = g_files[path];
    ++e.reads;
    e.bytes += bytes;
    ++g_fileReads;
    g_fileBytes += bytes;
}

std::string report() {
    std::string out;
    char line[256];
    out += "== scene report " + std::string(on() ? "(collecting)" : "(stopped)") + "\n";

    // draws by object
    std::vector<const DrawEntry*> draws;
    uint64_t totalDraws = 0, totalTris = 0, totalRuns = 0, grassDraws = 0, grassTris = 0;
    for (const DrawEntry& e : g_draws)
        if (e.used) {
            draws.push_back(&e);
            totalDraws += e.draws;
            totalTris += e.tris;
            totalRuns += e.runs;
            if (e.grass) grassDraws += e.draws, grassTris += e.tris;
        }
    std::sort(draws.begin(), draws.end(), [](const DrawEntry* a, const DrawEntry* b) { return a->draws > b->draws; });
    snprintf(line, sizeof line,
             "-- full-path draws: %llu in %zu distinct objects (%.0f%% repeats), %llu triangles; the continuation "
             "took %llu draws, held runs replayed %llu pieces\n",
             (unsigned long long)totalDraws, draws.size(),
             totalDraws ? 100.0 * double(totalDraws - draws.size()) / double(totalDraws) : 0.0,
             (unsigned long long)totalTris, (unsigned long long)g_continued, (unsigned long long)g_heldPieces);
    out += line;
    snprintf(line, sizeof line,
             "-- consecutive runs: %llu runs; %llu draws merge without reordering (%.0f%%), %llu more repeats "
             "would need reordering\n",
             (unsigned long long)totalRuns, (unsigned long long)(totalDraws - totalRuns),
             totalDraws ? 100.0 * double(totalDraws - totalRuns) / double(totalDraws) : 0.0,
             (unsigned long long)(totalDraws - draws.size() - (totalDraws - totalRuns)));
    out += line;
    snprintf(line, sizeof line, "-- grass (deko_batch::grass_program): %llu draws (%.0f%% of the full path), %llu triangles\n",
             (unsigned long long)grassDraws, totalDraws ? 100.0 * double(grassDraws) / double(totalDraws) : 0.0,
             (unsigned long long)grassTris);
    out += line;
    for (size_t i = 0; i < draws.size() && i < 12; ++i) {
        const DrawEntry& e = *draws[i];
        snprintf(line, sizeof line,
                 "   %5ux  %4u runs (max %3u)  %7u tris  vs %s (%u B%s) ps %s  vb %s ib %s  %u tex (%016llx)%s\n",
                 e.draws, e.runs, e.maxRun, e.tris, hex(e.vs).c_str(), e.vsSize, e.grass ? ", grass" : "",
                 hex(e.ps).c_str(), hex(e.vb).c_str(), hex(e.ib).c_str(), e.texCount, (unsigned long long)e.tex,
                 e.instances > 1 ? " (instanced)" : "");
        out += line;
    }
    std::sort(draws.begin(), draws.end(), [](const DrawEntry* a, const DrawEntry* b) { return a->tris > b->tris; });
    out += "-- the most triangles:\n";
    for (size_t i = 0; i < draws.size() && i < 6; ++i) {
        const DrawEntry& e = *draws[i];
        snprintf(line, sizeof line, "   %7u tris  %5ux  vs %s ps %s  vb %s\n", e.tris, e.draws, hex(e.vs).c_str(),
                 hex(e.ps).c_str(), hex(e.vb).c_str());
        out += line;
    }

    // textures
    uint64_t binds = 0, uploads = 0;
    size_t distinctBinds = 0, distinctUploads = 0, reuploaded = 0;
    std::vector<const TexEntry*> bound, uploaded;
    for (const TexEntry& e : g_texBinds)
        if (e.used) bound.push_back(&e), binds += e.binds, ++distinctBinds;
    for (const TexEntry& e : g_texUploads)
        if (e.used) {
            uploaded.push_back(&e);
            uploads += e.uploads;
            ++distinctUploads;
            if (e.uploads > 1) ++reuploaded;
        }
    std::sort(bound.begin(), bound.end(), [](const TexEntry* a, const TexEntry* b) { return a->binds > b->binds; });
    std::sort(uploaded.begin(), uploaded.end(), [](const TexEntry* a, const TexEntry* b) { return a->uploads > b->uploads; });
    snprintf(line, sizeof line, "-- textures: %llu binds of %zu surfaces; %llu uploads of %zu surfaces (%zu uploaded again)\n",
             (unsigned long long)binds, distinctBinds, (unsigned long long)uploads, distinctUploads, reuploaded);
    out += line;
    for (size_t i = 0; i < bound.size() && i < 6; ++i)
        out += "   bound " + std::to_string(bound[i]->binds) + "x  " + hex(bound[i]->surface) + "  " +
               std::to_string(bound[i]->width) + "x" + std::to_string(bound[i]->height) + "\n";
    for (size_t i = 0; i < uploaded.size() && i < 6; ++i)
        out += "   uploaded " + std::to_string(uploaded[i]->uploads) + "x  " + hex(uploaded[i]->surface) + "  " +
               std::to_string(uploaded[i]->width) + "x" + std::to_string(uploaded[i]->height) + "\n";

    // shaders
    std::vector<const ShaderEntry*> shaders;
    uint64_t translations = 0;
    for (const ShaderEntry& e : g_shaders)
        if (e.used) shaders.push_back(&e), translations += e.count;
    std::sort(shaders.begin(), shaders.end(), [](const ShaderEntry* a, const ShaderEntry* b) { return a->count > b->count; });
    out += "-- shader translations: " + std::to_string(translations) + "\n";
    for (size_t i = 0; i < shaders.size() && i < 6; ++i)
        out += "   " + std::to_string(shaders[i]->count) + "x  program " + hex(shaders[i]->program) + "  size " +
               std::to_string(shaders[i]->size) + "\n";

    // files
    {
        std::lock_guard<std::mutex> lk(g_fileMutex);
        std::vector<std::pair<const std::string*, const FileEntry*>> files;
        for (const auto& [path, e] : g_files) files.push_back({&path, &e});
        std::sort(files.begin(), files.end(),
                  [](const auto& a, const auto& b) { return a.second->bytes > b.second->bytes; });
        out += "-- files: " + std::to_string(g_fileReads) + " reads, " + kib(g_fileBytes) + ", " +
               std::to_string(files.size()) + " distinct\n";
        for (size_t i = 0; i < files.size() && i < 8; ++i)
            out += "   " + std::to_string(files[i].second->reads) + "x  " + kib(files[i].second->bytes) + "  " +
                   files[i].first->substr(0, 90) + "\n";
    }

    // threads: the port's own per-thread table (it logs a [sched] line; its text comes back here too)
    out += "-- threads (run: share of wall time holding its core; cpu: real CPU; wait: waiting for the core)\n";
    out += threads::sched_text() + "\n";
    return out;
}
}  // namespace scene_report
