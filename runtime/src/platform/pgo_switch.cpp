// (this fork) Training builds only (cmake -DWWHD_PGO=GEN, docs/pgo.md): the debug server's "pgo" command.
//
// The hot game files and the runtime's frame-thread code are instrumented (-fprofile-generate); libgcov keeps the
// counters in memory. "pgo dump" writes them to sdmc:/switch/wwhd/pgo/*.gcda, adding to what an earlier dump of
// the same session left there (libgcov merges), and then zeroes them, so every scene's training is dumped once
// and counted once. tools/switch/pgo_train.py visits scenes and fetches the files.
#ifdef WWHD_PGO_GEN
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "debug_server.h"

extern "C" {
void __gcov_dump(void);
void __gcov_reset(void);
}

// The gcov_info list libgcov maintains (libgcc/libgcov.h, GCC 15): only the fields the name patch below touches.
struct GcovInfoView {
    unsigned version;                // 0
    struct GcovInfoView* next;       // 8
    unsigned stamp;                  // 16
    unsigned checksum;               // 20
    const char* filename;            // 24
};
struct GcovRootView {
    GcovInfoView* list;              // 0
};
static_assert(offsetof(GcovInfoView, filename) == 24, "gcov_info layout (GCC 15.2, aarch64)");
extern "C" { extern GcovRootView __gcov_root; }
#if __has_include("pgo_dirs.h")
#include "pgo_dirs.h"  // the mangled gcda subdirectories (cmake/SwitchPgo.cmake, GEN builds)
#define WWHD_PGO_DIRS 1
#endif

namespace pgo {
namespace {
constexpr const char* kPrefix = "sdmc:/switch/wwhd";
constexpr const char* kDir = "sdmc:/switch/wwhd/pgo";

int g_dumps = 0;

// (2026-12-10) A Windows-built training build embeds a backslash in every gcov aux name ("/pgo\CMakeFiles#..."):
// GCC joins the profile dir to the mangled object path with its host separator. libgcov on this target splits
// paths on '/' only (IS_DIR_SEPARATOR), cannot create the implied directories (create_file_directory returns -1
// without TARGET_POSIX_IO), and the FS rejects the backslash - so every dump silently wrote nothing (26 scenes
// trained, 0 files fetched). Point each info's filename at a sanitized copy ('\' -> '/') before dumping; the
// mangled subdirectories themselves are created in prepare_dir from the configure-time list.
void sanitize_gcov_names() {
    for (GcovInfoView* info = __gcov_root.list; info; info = info->next) {
        const char* fn = info->filename;
        if (!fn || !strchr(fn, '\\')) continue;
        const size_t len = strlen(fn);
        char* copy = (char*)malloc(len + 1);
        if (!copy) continue;
        memcpy(copy, fn, len + 1);
        for (char* p = copy; *p; p++)
            if (*p == '\\') *p = '/';
        info->filename = copy;
    }
}

// the folder libgcov writes into must exist: its own mkdir does not cope with the "sdmc:" device
void prepare_dir() {
    setenv("GCOV_PREFIX", kPrefix, 1);
    setenv("GCOV_PREFIX_STRIP", "0", 1);
    mkdir(kDir, 0777);
    // (2026-12-10) libgcov also cannot create the mangled object subdirectories (/pgo\CMakeFiles#wwhd.dir#... on a
    // Windows-built training build), so the dumps silently went nowhere (26 scenes trained, 0 files fetched):
    // create them from the configure-time list (cmake/SwitchPgo.cmake).
#ifdef WWHD_PGO_DIRS
    for (const char* d : kPgoDirs) mkdir((std::string(kDir) + "/" + d).c_str(), 0777);
#endif
}

debugsrv::Reply command(const debugsrv::Args& a) {
    const std::string what = a.empty() ? "status" : a[0];
    if (what == "reset") {
        __gcov_reset();
        return debugsrv::ok("pgo: counters zeroed");
    }
    if (what == "dump") {
        prepare_dir();
        sanitize_gcov_names();
        __gcov_dump();  // adds to the files already in sdmc:/switch/wwhd/pgo/
        __gcov_reset();
        ++g_dumps;
        return debugsrv::ok("pgo: dumped to " + std::string(kDir) + " (dump " + std::to_string(g_dumps) +
                            " of this session); counters zeroed");
    }
    if (what == "status") return debugsrv::ok("pgo: training build, " + std::to_string(g_dumps) + " dumps this session; files in " + kDir);
    return debugsrv::err("pgo dump | reset | status");
}
}  // namespace

void register_commands() {
    prepare_dir();
    debugsrv::add_command("pgo", "pgo dump | reset | status   (training build) write / zero the profile counters (gcda in pgo/)",
                          command);
}
}  // namespace pgo
#endif  // WWHD_PGO_GEN
