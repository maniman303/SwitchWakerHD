#!/usr/bin/env python3
"""Decomp build (CMake WWHD_DECOMP=ON, docs/decomp-build.md): which game functions run as compiled
decompiled source, and the generated glue for them.

usage: gen.py DECOMP_DIR OUT_DIR [--game RPX | --no-game] [--jobs N] [--game-build] [--hook-shard N]

DECOMP_DIR is the decompilation (the `decomp` submodule): DECOMP_DIR/wwhd_src (the source),
DECOMP_DIR/tools/verify/{include,src,units}. Every output goes to OUT_DIR (the CMake build directory,
never the source tree or the submodule) and is rewritten only when it changes:

  decomp_hooks.txt  the decompiled functions (canonical addresses). recomp.py --decomp-hooks routes
                    them through the runtime (hook_X); setup passes the same list to the recompiler.
  hooks.cpp         one slot per listed function and its hook_X entry point
                    (runtime/src/decomp/decomp.h: decompiled code or the recompiled f_X_orig)
  hooks_K.cpp       --hook-shard N: the hook_X entry points, N per file (K = 1, 2, ...), hooks.cpp then holds the
                    tables only. Each entry point compiles to the same code either way (g_slots is reached through
                    the GOT / an external symbol in both); one file of ~39000 entry points and the slot table takes
                    17-37 min at -O3 (the inliner's cost grows with the table and entry points together), the shards
                    seconds each, in parallel. units.cmake lists the files (WWHD_DECOMP_HOOK_SOURCES)
  guest_hooked.txt  --guest-hooks (fast mode): the decompiled functions code mods hook, for native_rules.py
  units.cmake       the game units and their source files, for CMakeLists.txt
  units.json        the same for setup (tools/installer/setup.py builds the decomp version)
  glue/N.cpp        per unit: tools/decomp_build/glue.cpp with the unit's name
  functions.tsv     address, unit, name of every listed function
  frame_exact.txt   the listed functions a unit spec marks frame-exact (`framexact FUNC RET`): the runtime
                    keeps the dispatch table for calls into and from them (runtime/src/decomp/decomp.h)
  excluded.txt      decompiled functions that stay recompiled, with the reason
  skipped.txt       verify units that are not game code (a harness control/companion source, or a source
                    that is not in the tree), with the reason
  glued/PATH        GameCube-style sources (a `/* WWHD glue` block) as the decompilation's harness compiles
                    them: rewritten by its tools/verify/autoglue.py (function entry glue, VERIFY marks, guest
                    views of static tables, guest copies of string literals)
  include/assets/   the model data headers of tools/verify/assets.txt (tools/verify/assets.py; a decompilation
                    without assets.py has none)
  verify/image.bin  the loaded sections of the game's code (tools/verify/mkimage.py)
  hinc/             --hcall / --ptr-ic (fast mode only): wwhd_src/include with every call by constant address
                    written as gabi::hcall and call_ptr / tail_ptr as call_ptr_ic / tail_ptr_ic (the sources' own
                    calls too, in their glued copies)

The last three are made from your own copy of the game (--game, cking.rpx of the USA game): the
decompilation does not contain the game's model data, and autoglue reads the content of the strings
and checks the tables against the game's code. They are game data: they stay in OUT_DIR. Sources
without a glue block need nothing from the game; a decompilation without any needs no --game.
--no-game (tools/decomp_build/windows_compile_check.py, CI): the same outputs without the game, for compiling only:
placeholder strings, model data of zeros, autoglue's checks against the game skipped (Glue.load_no_game).

Game units: verify units (tools/verify/units/*.txt; with the decompilation's tools/verify/specfile.py: the
specs its own gates run, sub-folders and `include` lines too) that share source files with VERIFY marks form one
game unit (connected components), named after its shortest verify-unit name. A shared source without
marks (support code: guest-call stubs, the translation unit's gc_tu) is compiled into each game unit
that lists it, as each verify unit is its own program in the decompilation's harness. Every
`VERIFY(0xADDR, fn)` in its sources is a candidate for ADDR. Excluded here: addresses the runtime already hooks (hooks*.txt, decomp_only_hooks_*.txt; the
decompiled function would bypass that hook) and addresses verified in more than one game unit (the
first unit by name keeps it). recomp.py excludes the rest, which needs the game's code: an address
that is not a function entry, or a function containing an instruction-level hook ("@ADDR").
"""
import argparse
import collections
import concurrent.futures
import glob
import json
import os
import re
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "recomp"))
import builds as game_builds  # noqa: E402
sys.path.insert(0, HERE)
import native_returns  # noqa: E402
import port_sites  # noqa: E402


def unit_specs(src):
    """the verify-unit specs of the decompilation -> [(unit name, [spec lines])]. A decompilation with
    tools/verify/specfile.py (unit specs with `include` lines and specs in sub-folders) is read as its own
    gates read it: specfile.gated_specs (which leaves out units/shared/ and the units/_NAME/ self-tests and
    diagnosis specs) and specfile.expanded_lines. Without it: units/*.txt, line by line. A spec in a
    sub-folder is named with `__` for each `/` (game unit names become file names)."""
    vdir = os.path.join(src, "tools", "verify")
    if os.path.isfile(os.path.join(vdir, "specfile.py")):
        import importlib.util
        spec = importlib.util.spec_from_file_location("decomp_specfile", os.path.join(vdir, "specfile.py"))
        specfile = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(specfile)
        udir = os.path.join(vdir, "units")
        return [(name.replace("\\", "/").replace("/", "__"), specfile.expanded_lines(os.path.join(udir, name + ".txt")))
                for name in specfile.gated_specs(udir)]
    out = []
    for f in sorted(glob.glob(os.path.join(vdir, "units", "*.txt"))):
        with open(f, encoding="utf-8", errors="replace") as fh:
            out.append((os.path.basename(f)[:-4], fh.read().splitlines()))
    return out


def spec_files(src):
    """every spec file (include fragments too): CMake configures again when one of them changes"""
    return [p for p in glob.glob(os.path.join(src, "tools", "verify", "units", "**", "*.txt"), recursive=True)]


VERIFY_ONLY = "tools/verify/units/"  # sources of the harness's control and companion variants


FRAMEXACT = re.compile(r"^\s*framexact\s+([0-9A-Fa-f]{8})\b")


def frame_exact(src):
    """the functions any gated unit spec marks frame-exact (`framexact FUNC RET`, the harness checks the
    original's frame bytes, LR and callee-saved registers for them) -> {addr}"""
    return {int(m.group(1), 16) for _, lines in unit_specs(src) for line in lines
            for m in [FRAMEXACT.match(line.split("#")[0])] if m}


def read_units(src):
    """-> (units: name -> [sources], skipped: [(name, why)]). A spec is not game code when it compiles a source
    of the verification harness itself (tools/verify/units/...: control and companion variants that define a
    game function a second time) or when one of its sources is not in the tree (a spec of generated
    sources); both are skipped and listed in skipped.txt."""
    units, skipped = {}, []
    for u, lines in unit_specs(src):
        srcs = []
        for line in lines:
            t = line.split("#")[0].split()
            if t and t[0] == "src":
                srcs += [x for x in t[1:] if x not in srcs]
        if not srcs:
            continue
        own = [x for x in srcs if x.replace("\\", "/").startswith(VERIFY_ONLY)]
        missing = [x for x in srcs if not os.path.isfile(os.path.join(src, x))]
        if own:
            skipped.append((u, "verify-only source %s" % " ".join(own)))
        elif missing:
            skipped.append((u, "source not in the tree: %s" % " ".join(missing)))
        else:
            units[u] = srcs
    return units, skipped


def components(units, joins=None):
    """game units: verify units connected by shared sources; only sources in `joins` (when given) connect
    (a shared support source without VERIFY marks, e.g. a `_pending.cpp` of guest-call stubs or one that
    defines its translation unit's gc_tu, is compiled into each game unit that lists it instead)"""
    parent = {}

    def find(x):
        while parent.setdefault(x, x) != x:
            parent[x] = parent[parent[x]]
            x = parent[x]
        return x

    for u, srcs in units.items():
        find("u:" + u)
        for s in srcs:
            if joins is None or s in joins:
                parent[find("u:" + u)] = find("s:" + s)
    groups = collections.defaultdict(lambda: ([], set()))
    for u, srcs in units.items():
        g = groups[find("u:" + u)]
        g[0].append(u)
        g[1].update(srcs)
    out = {}
    for us, srcs in groups.values():
        name = min(us, key=lambda x: (len(x), x))
        out[name] = (sorted(us), sorted(srcs))
    return out


GLUE_MARK = "/* WWHD glue"


def verify_marks_text(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)   # commented-out VERIFY lines do not count
    text = re.sub(r"//[^\n]*", "", text)
    marks = [(m.start(), int(m.group(1), 16), m.group(2).strip())
             for m in re.finditer(r"\bVERIFY\(\s*(0x[0-9A-Fa-f]+)\s*,\s*([^)]*)\)", text)]
    # autoglue names an overloaded method by a typed cast: VERIFY_NAMED(0xADDR, static_cast<...>(&C::f), "name")
    marks += [(m.start(), int(m.group(1), 16), m.group(2))
              for m in re.finditer(r'\bVERIFY_NAMED\(\s*(0x[0-9A-Fa-f]+)\s*,.*?,\s*"((?:[^"\\]|\\.)*)"\s*\)\s*;', text)]
    return [(a, n) for _, a, n in sorted(marks)]


FILE_SCOPE_VIEW = re.compile(r"^((?:const\s+)?[A-Za-z_][^\n=;]*?(?:&\s*(\w+)|\(&(\w+)\)(?:\[\d+\])+)\s*=\s*"
                             r"gabi::(?:object_at|local_static)<)", re.M)
EXT_STUB = re.compile(r"^(?!static\b|inline\b)(\S[^\n]*/\* other unit \(ext\) \*/)$", re.M)
EXTERN_NAME = re.compile(r"\bextern\s+[^;{]*?(\w+)\s*\)?\s*(?:\[[^\]]*\]\s*)*;")
LEAN_CALL = re.compile(r"\bgabi::call<(.+?)>\(0x([0-9A-Fa-f]{8})(\s*,\s*|\s*\))")


def lean_call(m):
    """gabi::call<R>(0xADDR, args) -> gabi::lcall<0xADDR, R>(args)"""
    return "gabi::lcall<0x%s, %s>(%s" % (m.group(2), m.group(1), "" if "," in m.group(3) else ")")


def header_call(m):
    """fast mode (--hcall): gabi::call<R>(0xADDR, args) -> gabi::hcall<0xADDR, R>(args) (gabi.h: the callee's exported
    native entry when it is register-exact in another unit and takes this call's registers, else gabi::call)"""
    return "gabi::hcall<0x%s, %s>(%s" % (m.group(2), m.group(1), "" if "," in m.group(3) else ")")


PTR_CALL = re.compile(r"(?<![\w:.>])(?:gabi::)?(call_ptr|tail_ptr)\s*([<(])")


def ptr_call(m):
    """fast mode (--ptr-ic): call_ptr<R>(fn, args) / tail_ptr<R>(fn, args) -> gabi::call_ptr_ic<decltype([]{}), R>(fn,
    args): a closure type of its own per call site (gabi.h GABI_PTR_IC: one cached target per site)"""
    if m.group(2) == "<":
        return "gabi::%s_ic<decltype([]{}), " % m.group(1)
    return "gabi::%s_ic<decltype([]{})>(" % m.group(1)


# --stackarg (fast mode, cmake WWHD_DECOMP_FAST_STACKARG): the constant-address do_call sites of the stack-argument
# callees native_rules.py --stackarg may make native (its STACKARG_NATIVE) as gabi::do_call_sa<ADDR> (gabi.h
# GABI_STACKARG: the native call when the callee's unit made it one, else the same do_call)
SA_CALL = re.compile(r"\bgabi::do_call\(\s*gabi::cpu\s*,\s*(\w+)\s*,\s*0x(02011D2C|025580FC)\s*,\s*(\d)\s*\)")


def sa_call(m):
    return "gabi::do_call_sa<0x%s>(gabi::cpu, %s, %s)" % (m.group(2), m.group(1), m.group(3))


def fast_rewrite(text, hcall, ptr_ic):
    """the fast-mode rewrites of a source or header (--hcall, --ptr-ic) -> (text, count)"""
    n = 0
    if hcall:
        text, k = LEAN_CALL.subn(header_call, text)
        n += k
    if ptr_ic:
        text, k = PTR_CALL.subn(ptr_call, text)
        n += k
    return text, n


NO_GAME_STR = "wwhd-placeholder-"  # --no-game: the text every `str ADDR` line reads (Glue.load_no_game)
HCALL_DIR = "hinc"  # OUT_DIR/hinc: the decompilation's wwhd_src/include with header_call applied (--hcall)


def header_calls(src, out, hcall=True, ptr_ic=False, eu=False, build=None):
    """--hcall / --ptr-ic (cmake WWHD_DECOMP_FAST_HCALL / _PTR_IC): OUT/hinc mirrors DECOMP_DIR/wwhd_src/include
    (every file, so "..." includes between headers stay inside the copy) with fast_rewrite applied (calls by constant
    address as gabi::hcall, call_ptr / tail_ptr as their per-site cached forms); cmake puts it before
    wwhd_src/include. On EU the fast-rewritten copy also gets the canonical->EU address rewrite, so the
    hcall/lcall keys are EU addresses like everywhere else. Gabifix-provided headers are skipped (the
    gabifix copies shadow them, as in eu_headers: two copies of a guard-less header re-define it).
    Returns (files, rewritten files, rewrites)."""
    base = os.path.join(src, "wwhd_src", "include")
    skip = {rel[len("wwhd_src/include/"):] for rel, _ in GABIFIX_PATCHES if rel.startswith("wwhd_src/include/")}
    n = nfiles = ncalls = 0
    for d, _, fs in os.walk(base):
        for f in fs:
            p = os.path.join(d, f)
            if os.path.relpath(p, base).replace(os.sep, "/") in skip:
                stale = os.path.join(out, HCALL_DIR, os.path.relpath(p, base))
                if os.path.isfile(stale):
                    os.remove(stale)
                continue
            dst = os.path.join(out, HCALL_DIR, os.path.relpath(p, base))
            with open(p, encoding="utf-8", errors="surrogateescape") as fh:
                text = fh.read()
            new, k = fast_rewrite(text, hcall, ptr_ic)
            if eu:
                new, k2 = eu_rewrite(new, build, bare=True)
                k += k2
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            write_if_changed(dst, new, errors="surrogateescape")
            n += 1
            nfiles += 1 if k else 0
            ncalls += k
    return n, nfiles, ncalls


GABIFIX_PATCHES = [
    ("tools/verify/include/gabi.h", [
        ("be& operator=(const be& o) { set(o.get()); return *this; }", "be& operator=(const be&) = default;"),
        ("gptr& operator=(const gptr& o) { v.set(o.v.get()); return *this; }", "gptr& operator=(const gptr&) = default;"),
        # __ehdr_start is not provided by the Switch link (custom specs): bound null_based by
        # _start instead (the entry point sits at the image base, like the ELF header); without a
        # bound every host pointer below 4 GB looks guest-based (gabi.h #178: __construct_array)
        ("#ifdef __ELF__\nextern \"C\" __attribute__((visibility(\"hidden\"))) const char __ehdr_start[];\ninline bool null_based(uintptr_t a) { return a < 0x100000000ull && a < (uintptr_t)__ehdr_start; }\n#else\ninline bool null_based(uintptr_t a) { return a < 0x100000000ull; }\n#endif",
         "#if defined(__SWITCH__)\nextern \"C\" const char _start[];\ninline bool null_based(uintptr_t a) { return a < 0x100000000ull && a < (uintptr_t)_start; }\n#elif defined(__ELF__)\nextern \"C\" __attribute__((visibility(\"hidden\"))) const char __ehdr_start[];\ninline bool null_based(uintptr_t a) { return a < 0x100000000ull && a < (uintptr_t)__ehdr_start; }\n#else\ninline bool null_based(uintptr_t a) { return a < 0x100000000ull; }\n#endif"),
        # ea() must not subtract the window base from null-based pointers: desktop bases are
        # multiples of 2^32 so the subtraction wrapped harmlessly there, but the Switch/Eden
        # window base is a runtime ASLR address with low bits set, which corrupted numeric guest
        # addresses assigned through gptr (TEXTURE_TRANSFORM_VTABLE 0x1016EFC4 stored as 7D2EEFC4,
        # then RenderUniformPair::prepare branched to 0). Window pointers convert by subtraction;
        # anything else already carries the guest address.
        # Guest pointer arithmetic wraps in 32 bits, so a native pointer computed from a guest
        # pointer can sit one wrap (2^32) either side of the window: sort's
        # reinterpret_cast<be<u8>*>(node) - (u32)offset with offset -8 subtracts 0xFFFFFFF8 in
        # 64-bit (node - 4GB + 8), and an INT_MIN atan-table index adds 2^32. Accept that range
        # and wrap back to the guest address instead of truncating the host pointer (the EU
        # plain hybrid crashed in compareParameterBlendEntries on exactly those slots).
        ("inline u32 ea(const void* p) { return p ? (u32)((const uint8_t*)p - PPC_MEM_BASE) : 0u; }",
         "inline u32 ea(const void* p) {\n    if (!p) return 0u;\n    const intptr_t d = (intptr_t)((uintptr_t)p - (uintptr_t)PPC_MEM_BASE);\n    if ((uint64_t)(d + (intptr_t)0x100000000ll) < 0x300100000ull) return (u32)d;\n    return (u32)(uintptr_t)p;\n}"),
        # GABI_PASS_TS: cache the thread block pointer in an inline thread_local instead of the
        # out-of-line gabi_ts_pass() call (which re-ran the tp-table search per call; the block is
        # the thread's for its life, per gabi.h). Switch has no fork, so no atfork invalidation is
        # needed here; the out-of-line gabi_ts_pass (glue.cpp) keeps its own cache for direct callers.
        # (A static slot table keyed by an inline-mrs thread pointer measured worse at title:
        # acquire loads per call plus slot collisions across threads; the thread_local access
        # itself is one __aarch64_read_tp call, cheaper than both.)
        ("extern \"C\" [[gnu::const]] __attribute__((visibility(\"default\"))) ThreadState* gabi_ts_pass();\n#define GABI_TLS_ (*::gabi::gabi_ts_pass())\n#define GABI_BODY_TS_ (*::gabi::gabi_ts_pass())",
         "extern \"C\" [[gnu::const]] __attribute__((visibility(\"default\"))) ThreadState* gabi_ts_pass();\n"
         "inline thread_local ThreadState* gabi_ts_cached = nullptr;\n"
         "[[gnu::always_inline]] inline ThreadState* gabi_ts_fast() {\n"
         "    if (__builtin_expect(!gabi_ts_cached, 0)) gabi_ts_cached = &tls_fast();\n"
         "    return gabi_ts_cached;\n"
         "}\n"
         "#define GABI_TLS_ (*::gabi::gabi_ts_fast())\n#define GABI_BODY_TS_ (*::gabi::gabi_ts_fast())"),
        # PPC NaN propagation off on Switch (parity with the recompiled build, NAN_PROPAGATION=False
        # in tools/recomp/ppc2c.py): ppc_nan2/ppc_nan3 become the plain host result. The verify
        # harness (desktop) keeps the submodule semantics; only this GCC/Switch copy changes.
        ("template <class T> inline T ppc_nan2(T x, T y, T r, T dflt) {\n    if (x != x) return ppc_qnan(x); if (y != y) return ppc_qnan(y); return r != r ? dflt : r; }",
         "template <class T> inline T ppc_nan2(T, T, T r, T) { return r; }"),
        ("template <class T> inline T ppc_nan3(T a, T b, T c, T r, T dflt) {\n    if (a != a) return ppc_qnan(a); if (b != b) return ppc_qnan(b); if (c != c) return ppc_qnan(c); return r != r ? dflt : r; }",
         "template <class T> inline T ppc_nan3(T, T, T, T r, T) { return r; }"),
        # light scope (NativeInfo bit 25, native_rules.py): a register-exact body with no frame,
        # Local, Cpu or guest/indirect-call feature keeps its caller's current/frame_ctx/
        # decomp_running/native_depth (nothing in it reads the saved state; its outgoing calls
        # are all native with full arguments). TP_CACHE NativeScope only (the Switch build's).
        ("    bool exact = false; /* a register-exact native entry: C++ arguments and result only (no ArgPack, no store_ret) */",
         "    bool exact = false; /* a register-exact native entry: C++ arguments and result only (no ArgPack, no store_ret) */\n    bool light = false; /* bit 25: no frame/local/guest-call state to keep */"),
        ("        saved_current = t.current;\n        saved_fc = t.frame_ctx;\n        t.frame_ctx = nullptr; /* the callee's guest calls take do_call's plain path (no automatic frame of its own) */",
         "        light = (ni.flags >> 25) & 1;\n        saved_current = t.current;\n        saved_fc = t.frame_ctx;\n        if (!light) t.frame_ctx = nullptr; /* the callee's guest calls take do_call's plain path (no automatic frame of its own) */"),
        ("        saved_running = c->decomp_running;\n        c->decomp_running = (u16)(ni.slot + 1); /* its guest calls get its own call_lr answers */\n        saved_depth = c->native_depth;          /* the runtime's park guard (saturating) */\n        c->native_depth = (u8)(saved_depth + (saved_depth != 255));",
         "        saved_running = c->decomp_running;\n        if (!light) c->decomp_running = (u16)(ni.slot + 1); /* its guest calls get its own call_lr answers */\n        saved_depth = c->native_depth;          /* the runtime's park guard (saturating) */\n        if (!light) c->native_depth = (u8)(saved_depth + (saved_depth != 255));"),
        ("            c->native_depth = saved_depth;\n            c->decomp_running = saved_running;",
         "            if (!light) {\n                c->native_depth = saved_depth;\n                c->decomp_running = saved_running;\n            }"),
        ("#ifdef GABI_LEAN_ENTRY\n            if (!exact) {\n#endif\n            c->lr = entry_lr;\n            c->r[1] = saved_r1;\n#ifdef GABI_LEAN_ENTRY\n            }\n#endif\n            t.frame_ctx = saved_fc;\n            t.current = saved_current;",
         "#ifdef GABI_LEAN_ENTRY\n            if (!exact) {\n#endif\n            c->lr = entry_lr;\n            c->r[1] = saved_r1;\n#ifdef GABI_LEAN_ENTRY\n            }\n#endif\n            if (!light) {\n                t.frame_ctx = saved_fc;\n                t.current = saved_current;\n            }"),
        # be<T> field access fast path (try #14): get()/set() paid load<T>(ea(this)) per access -- the ea()
        # wrap recovery (sub/add/cmp/csel) plus a base-indexed load, ~7 instructions where a direct load
        # needs none. When this is a true window pointer (this - PPC_MEM_BASE < 4 GiB unsigned) the ea()
        # round-trip is the identity, so load/store this directly, byteswapped exactly as load<T>/store<T>
        # do through gmem. Every other pointer form (raw 32-bit token, ea()'s second acceptance zone at
        # base+4 GiB..base+0x200100000, host pointer) keeps the old addr() path unchanged -- v1 tested
        # this >= 4 GiB instead and misread zone-2 pointers (Eden OSPanic isnan assert in cM3dGSph::SetC).
        ("    T get() const { return load<T>(addr()); }",
         "    T get() const {\n        if (__builtin_expect((uintptr_t)this - (uintptr_t)PPC_MEM_BASE < 0x100000000ull, 1)) {\n            if constexpr (std::is_same_v<T, f32>) { u32 v; memcpy(&v, this, 4); return f32_from_bits(__builtin_bswap32(v)); }\n            else if constexpr (sizeof(T) == 1) { return *(const T*)this; }\n            else if constexpr (sizeof(T) == 2) { u16 v; memcpy(&v, this, 2); v = __builtin_bswap16(v); T r; memcpy(&r, &v, 2); return r; }\n            else if constexpr (sizeof(T) == 4) { u32 v; memcpy(&v, this, 4); v = __builtin_bswap32(v); T r; memcpy(&r, &v, 4); return r; }\n            else { static_assert(sizeof(T) == 8); u64 v; memcpy(&v, this, 8); v = __builtin_bswap64(v); T r; memcpy(&r, &v, 8); return r; }\n        }\n        return load<T>(addr());\n    }"),
        ("    void set(T v) { store<T>(addr(), v); }",
         "    void set(T v) {\n        if (__builtin_expect((uintptr_t)this - (uintptr_t)PPC_MEM_BASE < 0x100000000ull, 1)) {\n            if constexpr (std::is_same_v<T, f32>) { u32 b = __builtin_bswap32(f32_bits(v)); memcpy((void*)this, &b, 4); }\n            else if constexpr (sizeof(T) == 1) { *(T*)this = v; }\n            else if constexpr (sizeof(T) == 2) { u16 b = __builtin_bswap16((u16)(T)v); memcpy((void*)this, &b, 2); }\n            else if constexpr (sizeof(T) == 4) { u32 b = __builtin_bswap32((u32)(T)v); memcpy((void*)this, &b, 4); }\n            else { static_assert(sizeof(T) == 8); u64 b; memcpy(&b, &v, 8); b = __builtin_bswap64(b); memcpy((void*)this, &b, 8); }\n            return;\n        }\n        store<T>(addr(), v);\n    }"),
    ]),
    ("wwhd_src/include/SSystem/SComponent/c_lib_callsig_t60.h", [
        ("#if !defined(_WIN32)\n#include <dlfcn.h>\n#else\n",
         "#if defined(__SWITCH__)\n/* Switch: no <dlfcn.h>/dladdr; t60cs_off is a debug-log offset only */\n#elif !defined(_WIN32)\n#include <dlfcn.h>\n#else\n"),
        ("#else\n    Dl_info i;\n",
         "#elif defined(__SWITCH__)\n    (void)p;\n    return 0ul;\n#else\n    Dl_info i;\n"),
    ]),
    # math/libjpeg types with a user-defined copy assignment of pure word copies: GCC rejects
    # them as members of anonymous aggregates (clang accepts); defaulted is memberwise-identical
    ("wwhd_src/include/SSystem/SComponent/c_xyz.h", [
        ("DEFAULT-ASSIGN", r"cXyz& operator=\(const cXyz& o\)"),
    ]),
    ("wwhd_src/include/SSystem/SComponent/c_m2d_g_box.h", [
        ("DEFAULT-ASSIGN", r"cXy& operator=\(const cXy& other\)"),
    ]),
    ("wwhd_src/include/c/c_damagereaction.h", [
        ("DEFAULT-ASSIGN", r"DamageAngle& operator=\(const DamageAngle& x\)"),
    ]),
    ("wwhd_src/include/wwhd.h", [
        ("DEFAULT-ASSIGN", r"Quaternion& operator=\(const Quaternion& o\)"),
    ]),
    ("wwhd_src/include/libjpeg/jpeglib.h", [
        ("DEFAULT-ASSIGN", r"jpeg_method &operator=\(const jpeg_method &rhs\)"),
    ]),
    ("wwhd_src/include/libjpeg/jdhuff.h", [
        ("DEFAULT-ASSIGN", r"savable_state& operator=\(const savable_state& rhs\)"),
    ]),
    # hdUiFrameController::play/playAlternate drop the rate their callers (playAnimationEntry/
    # playAnimationEntryAlternate) pass in f1: the originals tail-call the animator's startPlayback
    # with f1 forwarded, the decomp header calls it with (this, loop) only, so the animator reads
    # its speed from whatever f1 happens to hold (the title logo played backwards at speed -1 when
    # the fast build's codegen left -1.0f there). Take the rate and forward it; gen.py patches the
    # two call sites in hd_ui_020032F4.cpp to pass it.
    ("wwhd_src/include/hd/hd_ui_020032F4.h", [
        ("    u32 play() {\n        u32 target = mVtable->mPlay.get();\n        u32 loop = mResource->mLoopMode == 1 ? 1 : 0;\n        return gabi::call_ptr<u32>(target, this, loop);",
         "    u32 play(f32 rate) {\n        u32 target = mVtable->mPlay.get();\n        u32 loop = mResource->mLoopMode == 1 ? 1 : 0;\n        return gabi::call_ptr<u32>(target, this, loop, rate);"),
        ("    u32 playAlternate() {\n        u32 target = mVtable->mPlayAlternate.get();\n        u32 loop = mResource->mLoopMode == 1 ? 1 : 0;\n        return gabi::call_ptr<u32>(target, this, loop);",
         "    u32 playAlternate(f32 rate) {\n        u32 target = mVtable->mPlayAlternate.get();\n        u32 loop = mResource->mLoopMode == 1 ? 1 : 0;\n        return gabi::call_ptr<u32>(target, this, loop, rate);"),
    ]),
]


def _default_copy_assign(text, sig_pattern, rel):
    """Replace the (single) copy-assignment definition matching sig_pattern with `= default;`:
    GCC will not put a type with a user-defined copy assignment in an anonymous union/struct
    (clang accepts it). The bodies patched this way are pure word copies, so the defaulted
    memberwise assignment is identical. Brace matching skips strings and comments."""
    ms = list(re.finditer(sig_pattern, text))
    if len(ms) != 1:
        sys.exit("gen.py: gabifix: expected exactly one %r in %s (the header changed? update gen.py)"
                 % (sig_pattern, rel))
    m = ms[0]
    i = text.index("{", m.end())
    depth, j, n = 0, i, len(text)
    while j < n:
        c = text[j]
        if c == '"' or c == "'":
            j += 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
        elif c == "/" and j + 1 < n and text[j + 1] == "/":
            j = text.find("\n", j)
            if j < 0:
                break
            continue
        elif c == "/" and j + 1 < n and text[j + 1] == "*":
            j = text.find("*/", j + 2)
            if j < 0:
                break
            j += 2
            continue
        elif c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return text[:m.start()] + m.group(0).rstrip() + " = default;" + text[j + 1:]
        j += 1
    sys.exit("gen.py: gabifix: unbalanced braces in %s at %r" % (rel, sig_pattern))


def gabi_fix(src, out, build=None, eu=False):
    """OUT/gabifix: copies of decompilation headers with GCC/Switch fixes (the originals stay in
    the submodule untouched; cmake puts gabifix first only where the compiler is GCC — Switch):

    - gabi.h: be<>/gptr<> copy assignment defaulted. GCC rejects a member with a non-trivial copy
      assignment operator in an anonymous union/struct (clang, which upstream builds with,
      accepts it); the decompiled headers use be<>/gptr<> fields in anonymous aggregates all over
      (J3DModel, JAudio vtables). A defaulted copy assignment copies the raw bytes, which is
      exactly what the get/set round trip of the originals does for a full-width assignment.
    - SSystem/SComponent/c_lib_callsig_t60.h: no <dlfcn.h>/dladdr on the Switch (its only use is
      a debug-log module offset, which reports 0 there).
    On EU the copies also get the canonical->EU address rewrite. Returns files written."""
    written = 0
    patches = GABIFIX_PATCHES
    for rel, subs in patches:
        p = os.path.join(src, *rel.split("/"))
        if not os.path.isfile(p):
            continue
        with open(p, encoding="utf-8", errors="surrogateescape") as fh:
            text = fh.read()
        for old, new in subs:
            if old == "DEFAULT-ASSIGN":
                text = _default_copy_assign(text, new, rel)
            elif text.count(old) == 1:
                text = text.replace(old, new)
            else:
                sys.exit("gen.py: gabifix: expected exactly one %r in %s (the header changed? update gen.py)" % (old, rel))
        if eu:
            text, _ = eu_rewrite(text, build, bare=True)
        dst = os.path.join(out, "gabifix", *rel.split("/")[2:]) if rel.startswith("wwhd_src/") \
            else os.path.join(out, "gabifix", os.path.basename(rel))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        write_if_changed(dst, text, errors="surrogateescape")
        written += 1
    return written


def eu_headers(src, out, build, eu=True):
    """OUT/euinc mirrors DECOMP_DIR/wwhd_src/include; on EU canonical addresses are rewritten to
    EU ones (headers are binding declarations: pattern positions plus bare in-bounds literals,
    whose address-shaped constants are addresses). Mirroring on USA too (plain copies) keeps one
    resolution path for every header: the gabifix copies then shadow the originals consistently
    instead of a TU pulling both copies of a guard-less header (wwhd.h double-inclusion).
    cmake puts euinc before wwhd_src/include (except behind fast mode's hinc).
    On EU the headers beside the sources (outside include/) are mirrored the same way, both to
    euinc (wwhd_src-relative, for "dir/name.h" spellings) and into the glued tree (for bare
    same-directory spellings, which the current-file search finds first): none is included by a
    game unit today, and mirroring keeps a future unit from leaking canonical literals on EU.
    Returns (files, rewrites)."""
    base = os.path.join(src, "wwhd_src", "include")
    skip = {rel[len("wwhd_src/include/"):] for rel, _ in GABIFIX_PATCHES if rel.startswith("wwhd_src/include/")}
    nfiles = ncalls = 0
    for d, _, fs in os.walk(base):
        for f in fs:
            p = os.path.join(d, f)
            if os.path.relpath(p, base).replace(os.sep, "/") in skip:
                stale = os.path.join(out, "euinc", os.path.relpath(p, base))
                if os.path.isfile(stale):
                    os.remove(stale)  # our own earlier mirror of a now-gabifix header
                continue  # gabifix provides this header (patched); a second copy here would double-include
            dst = os.path.join(out, "euinc", os.path.relpath(p, base))
            with open(p, encoding="utf-8", errors="surrogateescape") as fh:
                text = fh.read()
            new, k = eu_rewrite(text, build, bare=True) if eu else (text, 0)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            write_if_changed(dst, new, errors="surrogateescape")
            nfiles += 1
            ncalls += k
    if not eu:
        return nfiles, ncalls
    base2 = os.path.join(src, "wwhd_src")
    for d, _, fs in os.walk(base2):
        if os.path.relpath(d, base2).split(os.sep)[0] == "include":
            continue
        for f in fs:
            if not f.endswith(".h"):
                continue
            p = os.path.join(d, f)
            rel = os.path.relpath(p, base2)
            with open(p, encoding="utf-8", errors="surrogateescape") as fh:
                text = fh.read()
            new, k = eu_rewrite(text, build, bare=True)
            for dst in (os.path.join(out, "euinc", rel), os.path.join(out, "glued", "wwhd_src", rel)):
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                write_if_changed(dst, new, errors="surrogateescape")
            nfiles += 1
            ncalls += k
    return nfiles, ncalls


STATIC_DECL = re.compile(r"^static\s+[^;(=\n]*?\b(\w+)\s*(?:\[[^\]\n]*\]\s*)*[;=({]", re.M)


def usa_only_registry():
    """tools/decomp_build/source_usa_only.txt -> (recomp addresses, adapt-nocheck addresses), canonical.

    The EU build's list of decompiled functions/data whose USA form does not hold on EU
    (docs/no-recomp-build-plan.md, "Regions"): `recomp` functions are excluded from the EU decomp
    list (they join the recompiled remainder), `adapt-nocheck` data tables keep their bodies but
    skip the glue check against the EU image. An unknown disposition is a hard error."""
    recomp, nocheck = set(), set()
    path = os.path.join(HERE, "source_usa_only.txt")
    if os.path.isfile(path):
        for line in open(path, encoding="utf-8"):
            t = line.split("#")[0].split()
            if len(t) < 2:
                continue
            addr, disp = int(t[0], 16), t[1]
            if disp == "recomp":
                recomp.add(addr)
            elif disp == "adapt-nocheck":
                nocheck.add(addr)
            else:
                sys.exit("gen.py: source_usa_only.txt: unknown disposition %r (want recomp or adapt-nocheck)" % disp)
    return recomp, nocheck


def _shift_runs(steps):
    """[(build_lo, build_hi|None, canon_lo)] placement runs of a piecewise shift map (tools/recomp/builds.py)"""
    runs = []
    for i, (cs, sh) in enumerate(steps):
        ce = steps[i + 1][0] if i + 1 < len(steps) else None
        runs.append((cs + sh, (ce + sh) if ce is not None else None, cs))
    return runs


def _canon_of(runs, a):
    for lo, hi, clo in runs:
        if a >= lo and (hi is None or a < hi):
            return clo + (a - lo)
    return None


def _canon_image(rpx_path, build):
    """(regs, bss) of an EU RPX's sections placed at canonical addresses, relocated pointer words
    translated to canonical targets: what autoglue/assets check against in EU mode (the glued
    sources are canonical; the build rewrites their addresses to EU ones afterwards). The
    EU-native image.bin file (mkimage's) is untouched: native_rules.py reads that one.
    Differing functions' EU ranges are left out (their sizes differ between the builds)."""
    from rpx import Rpx, SHT_NOBITS
    r = Rpx(rpx_path)
    druns, cruns = _shift_runs(build.data_steps()), _shift_runs(build.code_steps())
    ptr = {}
    for sec, addr, typ, sym, add in r.relocs:
        if typ != 1:  # R_PPC_ADDR32
            continue
        tgt = (sym.value + add) & 0xFFFFFFFF
        if 0x02000000 <= tgt < 0x03000000:
            if build.build_only(tgt):
                continue
            try:
                tgt = build.canon_code(tgt)
            except Exception:
                continue
        else:
            tgt = _canon_of(druns, tgt)
            if tgt is None:
                continue
        da = _canon_of(druns, addr)
        if da is not None:
            ptr[da] = tgt
    differing = [(b, b + s) for _, _, b, s in build.differing]

    def runs_of(lo, hi, runs):
        for elo, ehi, clo in runs:
            a, b = max(lo, elo), hi if ehi is None else min(hi, ehi)
            if a < b:
                yield clo + (a - elo), a, b - a

    def without_differing(lo, hi):
        spans = [(lo, hi)]
        for dlo, dhi in differing:
            spans = [(a, min(b, dlo)) if a < dlo else None for a, b in spans] + \
                    [(max(a, dhi), b) if b > dhi else None for a, b in spans]
            spans = [x for x in spans if x and x[0] < x[1]]
        return spans

    regs, bss = [], []
    for s in r.sections:
        if s.type == SHT_NOBITS and s.addr:
            for clo, elo, ln in runs_of(s.addr, s.addr + s.file_size, druns):
                bss.append((clo, ln))
            continue
        if not s.data or s.name not in (".syscall", ".text", ".rodata", ".data", ".module_id", ".sdata"):
            continue
        code = s.name in (".text", ".syscall")
        spans = without_differing(s.addr, s.addr + len(s.data)) if code else [(s.addr, s.addr + len(s.data))]
        for slo, shi in spans:
            for clo, elo, ln in runs_of(slo, shi, cruns if code else druns):
                buf = bytearray(s.data[elo - s.addr: elo - s.addr + ln])
                if not code:
                    for k in range(0, ln - 3, 4):
                        t = ptr.get(clo + k)
                        if t is not None:
                            buf[k:k + 4] = t.to_bytes(4, "big")
                regs.append((clo, bytes(buf)))
    return regs, bss


_TPL = r"<(?:[^<>]|<[^<>]*>)*>"
# 7 or 8 hex digits: decomp sources also write guest addresses short (0x24EFE94u for 0x024EFE94);
# an 8-digit-only match left those canonical on EU (branch to an unmapped address in daPy_lk_ct).
_EU_PATTERNS = [
    r"\b(WWHD_GLUE_FUNC(?:_R)?\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"\b(VERIFY_NAMED\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"\b(VERIFY\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"(gabi::call" + _TPL + r"\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"(gabi::hcall" + _TPL + r"\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"(gabi::lcall<)0x([0-9A-Fa-f]{7,8})(\s*,)",
    r"(gabi::hcall<)0x([0-9A-Fa-f]{7,8})(\s*,)",
    r"(callWithLinkage" + _TPL + r"\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"(gabi::object_at" + _TPL + r"\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"(gabi::at" + _TPL + r"\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"(gabi::local_static" + _TPL + r"\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"\b(wwhd_str_\d+\(\s*)0x([0-9A-Fa-f]{7,8})",
    r"\b(PORT_\w+\(\s*)0x([0-9A-Fa-f]{7,8})",
]


def eu_rewrite(text, build, bare=False):
    """Canonical (USA) guest addresses in glued source text -> this build's, in the syntactic
    positions that carry addresses (function entries, call targets, guest views of statics,
    string registrations, port-site arguments). Range decides code vs data; import slots
    (0xC000xxxx, identical in USA and EU at symbol level) and non-address constants are left
    alone. With bare=True, every remaining in-bounds literal outside strings/comments is also
    rewritten (bodies and headers carry addresses as plain call arguments and in procedure
    tables; verified against the corpus: in-bounds literals are addresses there). Returns
    (text, rewrites)."""
    n = [0]
    clo, chi = build.bounds["code"]
    dlo, dhi = build.bounds["data"]

    def conv(a):
        return _eu_conv(build, a)

    def sub1(m):
        a = int(m.group(2), 16)
        na = conv(a)
        if na != a:
            n[0] += 1
        tail = m.group(3) if len(m.groups()) >= 3 and m.group(3) else ""
        return m.group(1) + "0x%08X" % na + tail

    spans = []
    if bare:
        # bare literals first, but never the ones the pattern passes below own (an EU address is
        # itself in canonical bounds, so a second conversion would corrupt it)
        for p in _EU_PATTERNS:
            spans += [m.span() for m in re.finditer(p, text)]
        spans += [m.span() for m in re.finditer(r"sinit_header_statics\([^)]*\)", text)]
        spans.sort()
    if bare:
        # bare literals first, but never the ones the pattern passes below own (an EU address is
        # itself in canonical bounds, so a second conversion would corrupt it)
        for p in _EU_PATTERNS:
            spans += [m.span() for m in re.finditer(p, text)]
        spans += [m.span() for m in re.finditer(r"sinit_header_statics\([^)]*\)", text)]
        spans.sort()
    for p in _EU_PATTERNS:
        text = re.sub(p, sub1, text)

    def sinit(m):
        def one(mm):
            a = int(mm.group(1), 16)
            na = conv(a)
            if na != a:
                n[0] += 1
            return "0x%08X" % na
        return "sinit_header_statics(" + re.sub(r"0x([0-9A-Fa-f]{7,8})", one, m.group(1)) + ")"

    text = re.sub(r"sinit_header_statics\(([^)]*)\)", sinit, text)
    if bare:
        # every remaining in-bounds literal is an address in practice (procedure tables, call
        # arguments, cast addresses): rewrite all of them, but never inside strings or comments
        out = []
        i = 0
        hexre = re.compile(r"0x([0-9A-Fa-f]{7,8})")
        while i < len(text):
            c = text[i]
            if c == '"' or c == "'":
                j = i + 1
                while j < len(text) and text[j] != c:
                    j += 2 if text[j] == "\\" else 1
                out.append(text[i:j + 1])
                i = j + 1
            elif c == "/" and i + 1 < len(text) and text[i + 1] == "/":
                j = text.find("\n", i)
                if j < 0: j = len(text)
                out.append(text[i:j]); i = j
            elif c == "/" and i + 1 < len(text) and text[i + 1] == "*":
                j = text.find("*/", i + 2)
                j = len(text) if j < 0 else j + 2
                out.append(text[i:j]); i = j
            elif c == "0":
                m = hexre.match(text, i)
                if m:
                    a = int(m.group(1), 16)
                    in_span = any(s0 <= i < s1 for s0, s1 in spans)
                    na = a if in_span else (conv(a) if (clo <= a < chi or dlo <= a < dhi) else a)
                    if na != a:
                        n[0] += 1
                    out.append("0x%08X" % na)
                    i = m.end()
                else:
                    out.append(c); i += 1
            else:
                out.append(c); i += 1
        text = "".join(out)
    return text, n[0]


def _eu_unmappable(build, a):
    """EU: canonical address a has no EU mapping (inside a differently-compiled function, removed)"""
    if build.body_differs(a):
        return True
    try:
        build.code(a)
        return False
    except ValueError:
        return True


# Canonical entries the EU build map cannot place (the canonical address falls inside a
# differently-compiled EU function, so builds.py has no mapping), with their EU entries
# verified by body comparison against the USA recompiled original:
# - 025FC444 hdTextUnit_c::putPlayerName: inside canonical putCharacters (025FC3D0, USA-only);
#   the EU entry is the EU-only function at 025FC700 (identical body). Glue stubs calling it
#   by the canonical address dispatched to an unmapped address on EU hardware.
EU_ADDR_OVERRIDES = {
    0x025FC444: 0x025FC700,
}


def _eu_conv(build, a):
    if getattr(build, "name", None) == "EU" and a in EU_ADDR_OVERRIDES:
        return EU_ADDR_OVERRIDES[a]
    clo, chi = build.bounds["code"]
    dlo, dhi = build.bounds["data"]
    if clo <= a < chi:
        try:
            return build.code(a)
        except ValueError:
            return a
    if dlo <= a < dhi:
        return build.data(a)
    return a


def eu_residue(before, after, build):
    """canonical addresses the rewrite missed, as a before/after multiset comparison per pattern:
    every pattern literal in `before`, converted, must appear in `after` (EU addresses are
    themselves in the canonical range, so a value-only rescan cannot tell them apart)."""
    out = []
    for p in _EU_PATTERNS:
        want = sorted(_eu_conv(build, int(m.group(2), 16)) for m in re.finditer(p, before))
        got = sorted(int(m.group(2), 16) for m in re.finditer(p, after))
        if want != got:
            for a in want:
                if a in got:
                    got.remove(a)
                else:
                    out.append(a)
    return out


class Glue:
    """The decompilation's own source rewriter (tools/verify/autoglue.py) and model data headers
    (tools/verify/assets.py), with every output and the game image in OUT_DIR instead of its build/."""

    def __init__(self, src, out, rpx, no_game=False):
        self.src, self.out, self.rpx, self.no_game = src, out, rpx, no_game
        self.image = os.path.join(out, "verify", "image.bin")
        self.include = os.path.join(out, "include")
        self.mods = None
        self.build = game_builds.canonical_build()  # the identified game build (set in load)
        self.eu = False  # EU game: glue against a canonical-remapped image, rewrite addresses after
        _, self.nocheck_addrs = usa_only_registry()

    def load(self):
        if self.mods:
            return self.mods
        if self.no_game:
            return self.load_no_game()
        if not self.rpx or not os.path.isfile(self.rpx):
            sys.exit("gen.py: the decompilation's GameCube-style sources need your own copy of the game (model "
                     "data, string and table glue): no game code at %s (CMake: -DWWHD_DECOMP_GAME=<game "
                     "folder with code/cking.rpx>)" % (self.rpx or "(none given; --game)"))
        if not os.path.exists(self.image) or os.path.getmtime(self.image) < os.path.getmtime(self.rpx):
            os.makedirs(os.path.dirname(self.image), exist_ok=True)
            # mkimage.py reads the RPX with this repository's tools/rpx.py
            env = dict(os.environ, PYTHONPATH=os.pathsep.join(
                [os.path.join(ROOT, "tools")] + ([os.environ["PYTHONPATH"]] if os.environ.get("PYTHONPATH") else [])))
            # (through -c: an isolated Python, such as the Windows installer's embedded one, ignores PYTHONPATH)
            boot = ("import os, runpy, sys; "
                    "sys.path[:0] = [p for p in os.environ['PYTHONPATH'].split(os.pathsep) if p]; "
                    "sys.argv = sys.argv[1:]; runpy.run_path(sys.argv[0], run_name='__main__')")
            r = subprocess.run([sys.executable, "-c", boot, os.path.join(self.src, "tools", "verify", "mkimage.py"),
                                self.rpx, self.image + ".tmp"], env=env, capture_output=True, text=True)
            if r.returncode:
                sys.exit("gen.py: mkimage.py failed:\n%s%s" % (r.stdout, r.stderr))
            os.replace(self.image + ".tmp", self.image)
        sys.path.insert(0, os.path.join(self.src, "tools", "verify"))
        # autoglue reads the game's sections with rpx.py: the decompilation's own tools/rpx.py where it has one, else
        # this repository's (the public decompilation does not carry it)
        if os.path.join(ROOT, "tools") not in sys.path:
            sys.path.append(os.path.join(ROOT, "tools"))
        # the public snapshot has tools/verify/assets.py (model data headers from the game); a decompilation
        # without it keeps that data in its sources and needs no headers
        assets = None
        if os.path.isfile(os.path.join(self.src, "tools", "verify", "assets.py")):
            import assets
        import autoglue
        with open(self.image, "rb") as fh:
            d = fh.read()
        regs, i = [], 0
        while i < len(d):
            a, n = struct.unpack_from("<II", d, i)
            i += 8
            regs.append((a, d[i:i + n]))
            i += n
        # the game build this RPX is (gen.py's lists are canonical USA addresses; EU is remapped)
        try:
            self.build = game_builds.identify(self.rpx)
        except Exception:
            sys.exit("gen.py: cannot identify the game build of %s (expected the USA or EU cking.rpx)" % self.rpx)
        if self.build.name == "JP":
            sys.exit("gen.py: the decomp build is not made for the JP game (USA and EU only; "
                     "tools/decomp_build/source_usa_only.txt)")
        self.eu = self.build.name == "EU"
        bss = None
        if self.eu:
            # glue checks against the EU bytes placed at canonical addresses (image.bin itself stays
            # EU-native for native_rules.py, which keys everything by build address)
            regs, bss = _canon_image(self.rpx, self.build)
            # decl_lint (fast mode) reads this image file directly with canonical addresses from the
            # sources: give it the canonical-remapped copy (CMake picks it when present)
            with open(os.path.join(os.path.dirname(self.image), "image_canon.bin"), "wb") as fh:
                for a, d in regs:
                    fh.write(struct.pack("<II", a, len(d)) + d)
        if assets:
            assets.IMAGE, assets.OUT, assets._image = self.image, os.path.join(self.include, "assets"), regs
            assets.RPX = self.rpx  # (its own default: the decompilation's game/code/cking.rpx)
        autoglue._image = regs
        # autoglue's bss_ranges() (the zero-filled sections, for initialised views there) reads the RPX at the
        # decompilation's own game/code/cking.rpx, a link the decompilation as it ships does not have: its sections
        # from the RPX given here instead
        if bss is not None:
            autoglue._bss = bss
        elif hasattr(autoglue, "bss_ranges"):
            from rpx import Rpx, SHT_NOBITS
            autoglue._bss = [(s.addr, s.file_size) for s in Rpx(self.rpx).sections
                             if s.type == SHT_NOBITS and s.addr]
        self.mods = (assets, autoglue)
        return self.mods

    def load_no_game(self):
        """--no-game (tools/decomp_build/windows_compile_check.py: a compile check without the game): autoglue and assets
        with an image of zeros. Every `str` line reads a placeholder text of its own (wwhd-placeholder-ADDR, which also
        stands for the source's literal), the table and assert-text checks against the game are skipped, the model data
        headers hold zeros. The glued sources compile as with the game (same declarations, same glue); their data is
        not the game's, so nothing built from them may be run."""
        sys.path.insert(0, os.path.join(self.src, "tools", "verify"))
        if os.path.join(ROOT, "tools") not in sys.path:
            sys.path.append(os.path.join(ROOT, "tools"))
        assets = None
        if os.path.isfile(os.path.join(self.src, "tools", "verify", "assets.py")):
            import assets
            assets.OUT = os.path.join(self.include, "assets")
            assets.img_read = lambda a, n: bytes(n)
            assets.stale = lambda path: True  # (never one made from the game)
        import autoglue
        same_text, source_spelling = autoglue.same_text, autoglue.source_spelling

        def placeholder(content):
            return isinstance(content, str) and content.startswith(NO_GAME_STR)
        autoglue._image, autoglue._bss = [], []
        autoglue.img_read = lambda a, n: bytes(n)
        autoglue.img_cstr = lambda a: "%s%08X" % (NO_GAME_STR, a)
        autoglue.same_text = lambda host, content: placeholder(content) or same_text(host, content)
        autoglue.source_spelling = lambda text, pos, content: (content if placeholder(content)
                                                               else source_spelling(text, pos, content))
        autoglue.assert_text_use = lambda *a, **k: False
        autoglue.check_table = lambda *a, **k: (0, 0)
        self.mods = (assets, autoglue)
        return self.mods

    def assets(self):
        """every header of tools/verify/assets.txt (as verify.py prepare_shared does)"""
        assets, _ = self.load()
        if not assets:
            return 0
        try:
            man = assets.manifest()
            for h in man:
                assets.generate(h, man)
        except assets.AssetError as e:
            sys.exit("gen.py: assets: %s" % e)
        return len(man)

    def transform(self, rel):
        """source `rel` (relative to DECOMP_DIR) as autoglue rewrites it -> (text, statics, externs):
        `statics` the names of its file-scope statics, `externs` the names it and its headers declare
        extern (both for link_statics)"""
        _, autoglue = self.load()
        with open(os.path.join(self.src, rel), encoding="utf-8", errors="replace") as fh:
            text = fh.read()
        if self.eu and self.nocheck_addrs:
            # source_usa_only.txt `adapt-nocheck` tables: the EU bytes are the correct EU data
            # (read at runtime from the EU image as views), only the USA initializer check fails
            for addr in self.nocheck_addrs:
                text = re.sub(r"(?mi)^(data\s+\w+\s+%08X(?:\s+guard\s+[0-9A-Fa-f]{8})?)(?:\s+nocheck)?(\s*(?:#.*)?)$" % addr,
                              r"\1 nocheck\2", text)
        try:
            res = autoglue.transform(text, rel)
        except autoglue.GlueError as e:
            sys.exit("gen.py: autoglue: %s" % e)
        # GCC rejects a duplicated `static` specifier that clang accepts (one source in the
        # decompilation has it: d_a_obj_htetu1.cpp's __sinit); collapse it in the glued text
        res = re.sub(r"(?m)^static\s+static\s+", "static ", res)
        headers = [text] + [t for _, t in autoglue.include_closure(text, rel)]
        externs = set()
        for t in headers:
            externs.update(EXTERN_NAME.findall(t))

        # an `ext` glue line defines a guest-call stub for a function of another verify unit. A game unit can
        # join both, or two sources with the same stub: the stub is made weak, so the real definition wins
        # and stubs merge. Inside decompiled code both reach the function through the guest anyway
        # (WWHD_GLUE_FUNC calls nested decompiled code by its address). A stub of a function the source or
        # one of its headers declares `static` is its own (and cannot be weak).
        def weak_stub(m):
            name = re.match(r"[^(]*?((?:\w+::)*~?\w+)\s*\(", m.group(1))
            if name and "::" not in name.group(1):
                decl = re.compile(r"\bstatic\b[^;{}]*\b%s\s*\(" % re.escape(name.group(1)))
                if any(decl.search(t) for t in headers):
                    return m.group(1)
            return "__attribute__((weak)) " + m.group(1)
        res = EXT_STUB.sub(weak_stub, res)
        # native calls (form N): results reach the guest registers as on the guest path (native_returns.py)
        res = native_returns.rewrite(res)[0]
        # lean calls (form L): an ext stub enters a decompiled callee by its slot (gabi.h lcall; a callee that is not
        # decompiled in this build keeps gabi::call there)
        res = EXT_STUB.sub(lambda m: LEAN_CALL.sub(lean_call, m.group(0)), res)
        return res, set(STATIC_DECL.findall(text)), externs


_AF_DECL = re.compile(r"gabi::AutoFrame\s+(\w+)\s*\{[^}]*\};")
_AF_LOCAL = re.compile(r"LocalOf<|gabi::Local<|FrameLocal<|Stack<")
_AF_INDIRECT = re.compile(r"gabi::(?:call_ptr(?:_ic)?|tail_ptr(?:_ic)?|call_site|call|hcall)\s*[<(]|->\*")
_FUNC_MARK = re.compile(r"WWHD_(?:GLUE_)?FUNC(?:_R)?\(\s*0x([0-9A-Fa-f]{8})\s*,")


def _blank_comments_strings(t):
    """t with comments and literals blanked to spaces (newlines and offsets kept)"""
    return re.sub(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'", lambda m: re.sub(r"[^\n]", " ", m.group(0)), t, flags=re.S)


def strip_unused_autoframes(text):
    """fast mode: drop `gabi::AutoFrame` declarations a body never uses (the frame object is not
    referenced again, the body has no Local/FrameLocal/Stack and makes no indirect or guest call):
    the constructor's slot lookup and FrameCtx writes per entry are dead work there (a native
    entry nulls frame_ctx anyway, and guest calls without a frame place theirs at r1-16 as
    do_call_g does for frameless callers). Returns (text, removals). Conservative: any other
    AutoFrame form, a second declaration, or a mention of the variable keeps the declaration."""
    bt = _blank_comments_strings(text)
    spans = []
    for m in _FUNC_MARK.finditer(bt):
        o = bt.rfind("{", 0, m.start())
        if o < 0:
            continue
        depth, j = 0, o
        while j < len(bt):
            depth += {"{": 1, "}": -1}.get(bt[j], 0)
            if depth == 0:
                break
            j += 1
        spans.append((o, j))
    removals = []
    for o, j in spans:
        body = bt[o:j]
        decls = list(_AF_DECL.finditer(body))
        if len(decls) != 1:
            continue
        d = decls[0]
        rest = body[:d.start()] + body[d.end():]
        if re.search(r"\b%s\b" % re.escape(d.group(1)), rest):
            continue
        if _AF_LOCAL.search(body) or _AF_INDIRECT.search(body):
            continue
        removals.append((o + d.start(), o + d.end()))
    if not removals:
        return text, 0
    parts, last = [], 0
    for a, b in removals:
        parts.append(text[last:a])
        parts.append(" " * (b - a))
        last = b
    parts.append(text[last:])
    return "".join(parts), len(removals)


def link_statics(text, statics):
    """autoglue writes a file-scope `static T x;` as `T& x = gabi::object_at<T>(ADDR);` without the
    `static`. In the harness every verify unit is its own program, but a game unit here can join several
    verify units' sources (d_a_npc_ji1_*.cpp, each with its own `static ... l_hio`): the views of
    `statics` get the internal linkage of the statics they stand for back."""
    def _link(m):
        # autoglue keeps the `static` of the source declaration in its view at this pin, so strip an
        # existing one before re-adding it (instead of `static static`)
        body = m.group(1)
        if body.startswith("static "):
            body = body[len("static "):]
        return ("static " if (m.group(2) or m.group(3)) in statics else "") + body
    return FILE_SCOPE_VIEW.sub(_link, text)


TU_DATA = re.compile(r"^const gc_tu_data gc_tu\s*=\s*\{", re.M)


def tu_data_fields(text):
    """the designated initialisers of a source's `const gc_tu_data gc_tu = {...};` as {field: value}"""
    m = TU_DATA.search(text)
    depth, i = 1, m.end()
    while depth:
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        i += 1
    body = re.sub(r"/\*.*?\*/|//[^\n]*", " ", text[m.end():i - 1], flags=re.S)
    fields, depth, cur = {}, 0, ""
    for ch in body + ",":
        if ch == "," and depth == 0:
            if cur.strip():
                k, _, v = cur.strip().partition("=")
                fields[k.strip()] = " ".join(v.split())
            cur = ""
            continue
        depth += {"{": 1, "}": -1}.get(ch, 0)
        cur += ch
    return fields


def shared_tu_data(comps, texts):
    """gc_api's per-translation-unit data (`gc_tu`, gc_api/tu.h): the sources of one original translation
    unit (d_a_player_main_06/07/08.cpp, joined in one game unit through d_a_player_main.cpp) each define
    it with what they use. In a game unit the definition that holds all the others' fields is kept and
    the others become weak (texts[s] rewritten); sources that disagree stop the build."""
    weak = {}
    for c, (_, srcs) in comps.items():
        defs = [(s, tu_data_fields(texts[s])) for s in srcs if TU_DATA.search(texts[s])]
        if len(defs) < 2:
            continue
        best = max(defs, key=lambda d: len(d[1]))
        for s, f in defs:
            bad = [k for k, v in f.items() if best[1].get(k) != v]
            if bad:
                sys.exit("gen.py: game unit %s: gc_tu of %s and %s differ in %s" % (c, s, best[0], ", ".join(bad)))
            if s != best[0]:
                weak.setdefault(s, set()).add(c)
            elif weak.get(s):
                sys.exit("gen.py: %s: gc_tu is needed strong in %s and weak in %s" % (s, c, ", ".join(weak[s])))
    for s in weak:
        # extern: a namespace-scope const has internal linkage, and GCC rejects a weak declaration
        # with internal linkage (clang accepts it); the weak definition must be public to be overridden
        texts[s] = TU_DATA.sub(lambda m: "__attribute__((weak)) extern " + m.group(0), texts[s], count=1)
    return set(weak)


_worker_glue = None


def _glue_worker_init(src, out, rpx, no_game=False):
    global _worker_glue
    _worker_glue = Glue(src, out, rpx, no_game)


def _glue_worker(rel):
    return _worker_glue.transform(rel)


def runtime_hooks():
    """The functions the runtime hooks itself (canonical addresses; instruction sites are left to recomp.py)."""
    d = os.path.join(ROOT, "tools", "recomp")
    entries, _ = game_builds.read_hooks(game_builds.hook_files(d) + game_builds.decomp_only_hook_files(d),
                                        game_builds.canonical_build())
    return {canon for site, canon, _, _ in entries if not site}


def runtime_hook_symbols():
    """hook_<ADDR> defined in the runtime sources (runtime/src/**/*.cpp), canonical addresses.

    gen.py must not generate its own (strong) slot entry for those: a few weak probe hooks
    (model_probe.cpp, interp_fx.cpp) define symbols the hooks lists do not name -- dead in the
    recompiled build, but a generated strong definition collides with them at link. The weak
    pass-through probes themselves (interp.cpp/interp_fx.cpp) do not count as hooks either:
    they only keep an older translation linking, and recomp.py rejects them as hooked bodies."""
    out, weak = set(), set()
    for p in glob.glob(os.path.join(ROOT, "runtime", "src", "**", "*.cpp"), recursive=True):
        t = open(p, encoding="utf-8", errors="replace").read()
        for pat in (r"__attribute__\(\(weak\)\)\s*void\s+hook_([0-9A-F]{8})\s*\(",
                    r"void\s+__attribute__\(\(weak\)\)\s*hook_([0-9A-F]{8})\s*\("):
            weak.update(int(x, 16) for x in re.findall(pat, t))
        out.update(int(x, 16) for x in re.findall(r"\bhook_([0-9A-F]{8})\s*\([^)]*\)\s*\{", t))
    return out - weak  # global: a weak pass-through in one file wins over a strong probe twin (model_probe.cpp)


def write_if_changed(path, text, errors=None):
    try:
        with open(path, encoding="utf-8", errors=errors) as fh:
            if fh.read() == text:
                return
    except (OSError, UnicodeDecodeError):
        pass
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n", errors=errors) as fh:
        fh.write(text)
    os.replace(tmp, path)


def c_string(s):
    return '"%s"' % s.replace("\\", "\\\\").replace('"', '\\"')


def cmake_path(p):
    return p.replace("\\", "/")


def decomp_revision(src):
    try:
        r = subprocess.run(["git", "-C", src, "rev-parse", "HEAD"], capture_output=True, text=True, timeout=30)
        if r.returncode == 0 and r.stdout.strip():
            return r.stdout.strip()
    except (OSError, subprocess.SubprocessError):
        pass
    # no git on PATH (the Switch build runs with a cleaned environment): read the gitdir directly
    try:
        gd = open(os.path.join(src, ".git"), encoding="utf-8").read().strip()
        if gd.startswith("gitdir:"):
            gd = gd[len("gitdir:"):].strip()
        if not os.path.isabs(gd):
            gd = os.path.normpath(os.path.join(src, gd))
        head = open(os.path.join(gd, "HEAD"), encoding="utf-8").read().strip()
        if head.startswith("ref:"):
            ref = head[len("ref:"):].strip()
            p = os.path.join(gd, ref)
            if os.path.isfile(p):
                return open(p, encoding="utf-8").read().strip()
            for line in open(os.path.join(gd, "packed-refs"), encoding="utf-8"):
                if line.rstrip("\n").endswith(" " + ref):
                    return line.split()[0]
            return ""
        return head
    except OSError:
        return ""


def hidden(name):
    """names no tool reads that the system writes on its own (Finder's .DS_Store, ._ files, __pycache__)"""
    return name.startswith(".") or name == "__pycache__"


def inputs_stamp(argv, src, out, game):
    """a hash of everything gen.py reads: its arguments, the decompilation (wwhd_src, tools/verify) and its revision,
    the game's RPX, this directory's and tools/recomp's files, tools/rpx.py, PYTHONPATH and the Python version"""
    import hashlib
    h = hashlib.sha256(b"gen-1\n")
    h.update(("%r\n%s\n%s\n%s\n%s\n" % (argv, src, out, os.environ.get("PYTHONPATH", ""), sys.version)).encode())
    h.update((decomp_revision(src) + "\n").encode())
    files = []
    for top in (os.path.join(src, "wwhd_src"), os.path.join(src, "tools", "verify")):
        for dp, ds, fs in os.walk(top):
            ds[:] = sorted(d for d in ds if not hidden(d))
            files += [os.path.join(dp, f) for f in sorted(fs) if not hidden(f)]
    for d in (HERE, os.path.join(ROOT, "tools", "recomp")):
        files += [os.path.join(d, f) for f in sorted(os.listdir(d)) if os.path.isfile(os.path.join(d, f)) and not hidden(f)]
    files += sorted(glob.glob(os.path.join(ROOT, "runtime", "src", "**", "*.cpp"), recursive=True))  # runtime_hook_symbols
    files += [os.path.join(ROOT, "tools", "rpx.py")] + ([game] if game else [])
    if "--guest-hooks" in argv[:-1]:  # (its content: a code-mod set change regenerates hooks.cpp and the rules)
        files.append(os.path.abspath(argv[argv.index("--guest-hooks") + 1]))
    for p in files:
        h.update(p.encode() + b"\0")
        try:
            with open(p, "rb") as fh:
                for chunk in iter(lambda: fh.read(1 << 20), b""):
                    h.update(chunk)
        except OSError:
            h.update(b"-")
        h.update(b"\n")
    return h.hexdigest()


def guest_hooks(path):
    """--guest-hooks FILE: hex addresses, one per line (# comments, blank lines)"""
    with open(path, encoding="utf-8") as fh:
        return {int(l.split("#")[0].strip(), 16) for l in fh if l.split("#")[0].strip()}


HOOK_SHARD = re.compile(r"hooks_(\d+)\.cpp$")


def write_hooks(out, head, entries, shard):
    """hooks.cpp: HEAD (the declarations and tables, ending inside extern "C" {) with ENTRIES (the hook_X lines); with
    SHARD > 0 the entries go to hooks_1.cpp, hooks_2.cpp, ... SHARD each and hooks.cpp keeps only HEAD. Shard files of
    an earlier run beyond the new count are removed (this script's own outputs). Returns the files, hooks.cpp first."""
    files = [os.path.join(out, "hooks.cpp")]
    if shard <= 0:
        write_if_changed(files[0], "\n".join(head + entries + ["}", ""]))
        n = 0
    else:
        write_if_changed(files[0], "\n".join(head + ["}", ""]))
        n = (len(entries) + shard - 1) // shard
        for k in range(n):
            files.append(os.path.join(out, "hooks_%d.cpp" % (k + 1)))
            write_if_changed(files[-1], "\n".join(["// generated by tools/decomp_build/gen.py", '#include "decomp/decomp.h"',
                                                   "", 'extern "C" {'] + entries[k * shard:(k + 1) * shard] + ["}", ""]))
    for f in os.listdir(out):
        m = HOOK_SHARD.match(f)
        if m and int(m.group(1)) > n:
            os.remove(os.path.join(out, f))
    return files


# outputs whose presence the skip checks (the rest are written with them)
STAMPED = ("decomp_hooks.txt", "hooks.cpp", "units.cmake", "units.json", "functions.tsv", "excluded.txt", "skipped.txt")


def main():
    """gen.py, skipped when OUT_DIR/gen.inputs.sha256 records the same inputs (inputs_stamp) and its outputs are there:
    it then prints what the run that made them printed"""
    import io
    argv = sys.argv[1:]
    pos = [x for x in argv if not x.startswith("-")]
    stamp = None
    if len(pos) >= 2 and "-h" not in argv and "--help" not in argv:
        src, out = os.path.abspath(pos[0]), os.path.abspath(pos[1])
        game = argv[argv.index("--game") + 1] if "--game" in argv[:-1] else None
        stamp = os.path.join(out, "gen.inputs.sha256")
        said = os.path.join(out, "gen.stdout")
        key = inputs_stamp(argv, src, out, os.path.abspath(game) if game else None)
        try:
            same = open(stamp).read().strip() == key and all(os.path.isfile(os.path.join(out, f)) for f in STAMPED)
        except OSError:
            same = False
        if same:
            with open(said, encoding="utf-8") as fh:
                sys.stdout.write(fh.read())
            return
        if os.path.exists(stamp):
            os.remove(stamp)  # (this script's own stamp: a failed run must not leave the old one)

    class Tee(io.StringIO):
        def write(self, x):
            sys.__stdout__.write(x)
            return super().write(x)
    tee = Tee()
    old, sys.stdout = sys.stdout, tee
    try:
        _main()
    finally:
        sys.stdout = old
    if stamp:
        write_if_changed(said, tee.getvalue())
        write_if_changed(stamp, key + "\n")


def _main():
    ap = argparse.ArgumentParser(usage=__doc__.strip().splitlines()[3][7:])
    ap.add_argument("src")
    ap.add_argument("out")
    ap.add_argument("--game", help="cking.rpx of your own copy of the game (USA or EU)")
    ap.add_argument("--no-game", action="store_true",
                    help="compile checks only (windows_compile_check.py): no game; the glue reads placeholder strings "
                         "and zeros, the checks against the game are skipped; the result must not be built into a game")
    ap.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1), help="parallel autoglue processes")
    ap.add_argument("--hooked-bodies", action="store_true",
                    help="fast mode: functions the runtime hooks run their decompiled body behind the hook")
    ap.add_argument("--hcall", action="store_true",
                    help="fast mode: calls by constant address outside the ext stubs as gabi::hcall (OUT_DIR/hinc)")
    ap.add_argument("--ptr-ic", action="store_true",
                    help="fast mode: call_ptr / tail_ptr with a cached target per call site (OUT_DIR/hinc)")
    ap.add_argument("--stackarg", action="store_true",
                    help="fast mode: constant-address do_call sites of the stack-argument callees as gabi::do_call_sa")
    ap.add_argument("--anim-rate-fix", action="store_true",
                    help="Switch (gabifix headers): hdUiFrameController::play forwards the rate its "
                         "callers pass (see the gabifix patch for hd_ui_020032F4.h)")
    ap.add_argument("--guest-hooks", metavar="FILE",
                    help="fast mode: the game functions the code mods hook (one hex address per line, # comments): "
                         "never entered natively (native_rules.py: callee=guest), listed in hooks.cpp (kGuestHooked)")
    ap.add_argument("--hook-shard", type=int, default=0, metavar="N",
                    help="hook_X entry points in files of N (hooks_1.cpp, ...; hooks.cpp keeps the tables); 0: all in "
                         "hooks.cpp")
    ap.add_argument("--game-build", action="store_true",
                    help="the units are compiled with GABI_GAME_BUILD (the decompilation's port_hooks.h points call the "
                         "port): list their sites as moved (port_sites.py)")
    a = ap.parse_args()
    if a.no_game and a.game:
        sys.exit("gen.py: --no-game and --game exclude each other")
    src = os.path.abspath(a.src)
    out = os.path.abspath(a.out)
    for need in ("wwhd_src", "tools/verify/include/gabi.h", "tools/verify/units"):
        if not os.path.exists(os.path.join(src, need)):
            sys.exit("gen.py: %s has no %s (run: git submodule update --init decomp)" % (src, need))
    os.makedirs(os.path.join(out, "glue"), exist_ok=True)

    units, skipped = read_units(src)
    write_if_changed(os.path.join(out, "skipped.txt"), "".join("%-40s %s\n" % x for x in skipped))
    hooks = runtime_hooks() | runtime_hook_symbols()
    recomp_only, _ = usa_only_registry()  # EU only: functions that stay recompiled on EU
    gluer = Glue(src, out, os.path.abspath(a.game) if a.game else None, a.no_game)
    texts = {}          # source (relative) -> its text as compiled
    glued = {}          # glued source -> (file-scope statics, extern names of it and its headers)
    n_assets = 0
    to_glue = []
    for s in sorted({s for srcs in units.values() for s in srcs}):
        with open(os.path.join(src, s), encoding="utf-8", errors="replace") as fh:
            texts[s] = fh.read()
        if GLUE_MARK in texts[s]:
            to_glue.append(s)
    if to_glue:
        n_assets = gluer.assets()  # also the game image, before the workers read it
    write_if_changed(os.path.join(out, "region.txt"), gluer.build.name + "\n")
    # EU fast mode was refused here for hanging in hdPartsLayout_c::prepare during load on Switch
    # (both regions). The gabifix ea() wrap fix (guest pointer arithmetic wrapping by 2^32 in
    # native code) may have been that hang's cause; EU fast is allowed again to test it.
    if to_glue:
        # autoglue takes most of the time: the sources in parallel (each worker loads the image once)
        with concurrent.futures.ProcessPoolExecutor(max_workers=max(1, a.jobs), initializer=_glue_worker_init,
                                                    initargs=(src, out, gluer.rpx, a.no_game)) as ex:
            for s, (text, statics, externs) in zip(to_glue, ex.map(_glue_worker, to_glue, chunksize=8)):
                texts[s] = text
                glued[s] = (statics, externs)
    # fast mode: port instruction hooks moved into the decompiled source (fast_hooks.py)
    moved_sites = []
    if a.hooked_bodies:
        import fast_hooks
        for s in list(texts):
            texts[s], done = fast_hooks.apply(s, texts[s])
            if done:
                glued.setdefault(s, (set(), set()))
                moved_sites += [(h["site"], h["func"]) for h in done]
    marked = {s for s, t in texts.items() if verify_marks_text(t)}
    comps = components(units, marked)
    alias = {u: c for c, (us, _) in comps.items() for u in us}
    # file-scope statics keep internal linkage, except names another source of the same game unit (or its
    # headers) declares extern: d_a_player_main.cpp's `static ... mAnmDataTable[]` is used by the other
    # parts through d_a_player_main_01.h, JAIZelBasic.cpp's statics through JAIZelBasic.h
    unit_externs = collections.defaultdict(set)
    for c, (_, srcs) in comps.items():
        for t in srcs:
            if t in glued:
                unit_externs[c] |= glued[t][1]
    in_units = collections.defaultdict(list)
    for c, (_, srcs) in comps.items():
        for t in srcs:
            in_units[t].append(c)
    for s, (statics, _) in glued.items():
        keep = statics - set().union(*(unit_externs[c] for c in in_units[s]))
        if keep:
            texts[s] = link_statics(texts[s], keep)
    rewritten = set(glued) | shared_tu_data(comps, texts)
    # --hcall (fast mode): the sources' own calls by constant address (the ext stubs are lcall already) as gabi::hcall
    n_hcall = 0
    if a.hcall or a.ptr_ic:
        for s in sorted(texts):
            texts[s], k = fast_rewrite(texts[s], a.hcall, a.ptr_ic)
            if k:
                rewritten.add(s)
                n_hcall += k
    n_sa = 0
    if a.stackarg:
        for s in sorted(texts):
            texts[s], k = SA_CALL.subn(sa_call, texts[s])
            if k:
                rewritten.add(s)
                n_sa += k
        print("decomp: fast mode (stackarg): %d do_call sites as do_call_sa" % n_sa)
    # hdUiFrameController::play/playAlternate forward the rate (gabifix header patch above):
    # pass playAnimationEntry's rate argument through instead of dropping it (Switch builds only:
    # the gabifix header they compile against carries the new signature)
    for s in sorted(texts) if a.anim_rate_fix else []:
        if s.endswith("hd/hd_ui_020032F4.cpp"):
            texts[s], k1 = re.subn(r"controller->play\(\)", "controller->play(rate)", texts[s])
            texts[s], k2 = re.subn(r"controller->playAlternate\(\)", "controller->playAlternate(rate)", texts[s])
            if k1 + k2:
                rewritten.add(s)
                print("decomp: anim play rate forwarded in %s (%d sites)" % (s, k1 + k2))
    # fast mode: AutoFrame declarations no body uses (strip_unused_autoframes above)
    if a.hooked_bodies:
        n_af = 0
        for s in sorted(texts):
            texts[s], k = strip_unused_autoframes(texts[s])
            if k:
                rewritten.add(s)
                n_af += k
        if n_af:
            print("decomp: fast mode: %d unused AutoFrames removed" % n_af)
    n_glued = len(glued)  # (the glued copies are written below, after the EU rewrite)

    owner = {}          # addr -> (unit, name, used)
    excluded = []       # (addr, unit, name, why)
    eu_recomp = set()   # EU: addresses whose USA body must not run at all (registry + unmappable)
    for c in sorted(comps):
        for s in comps[c][1]:
            for addr, name in verify_marks_text(texts[s]):
                if addr in owner:
                    if owner[addr][0] != c:
                        excluded.append((addr, c, name, "also verified in %s (kept there)" % owner[addr][0]))
                    continue
                if gluer.eu and addr in recomp_only:
                    excluded.append((addr, c, name, "USA-only on EU (source_usa_only.txt): recompiled there"))
                    eu_recomp.add(addr)
                    owner[addr] = (c, name, False)
                elif gluer.eu and _eu_unmappable(gluer.build, addr):
                    # an entry inside (or at the start of) a function EU compiled differently has no
                    # EU address mapping and cannot run its USA body on EU: recompiled there
                    excluded.append((addr, c, name, "inside a function whose EU body differs: recompiled there"))
                    eu_recomp.add(addr)
                    owner[addr] = (c, name, False)
                elif addr in hooks and not a.hooked_bodies:
                    excluded.append((addr, c, name, "already a runtime hook"))
                    owner[addr] = (c, name, False)
                else:
                    owner[addr] = (c, name, True)
    listed = sorted(x for x, v in owner.items() if v[2])
    if gluer.eu:
        stale = sorted(recomp_only - set(owner))
        if stale:
            sys.exit("gen.py: source_usa_only.txt `recomp` entries are not decompiled at this pin: %s "
                     "(update or remove them)" % ", ".join("%08X" % x for x in stale))
        missing = [a for a in sorted(gluer.nocheck_addrs)
                   if not any(re.search(r"(?mi)^data\s+\w+\s+%08X\b.*nocheck" % a, t) for t in texts.values())]
        if missing:
            sys.exit("gen.py: source_usa_only.txt `adapt-nocheck` entries not found as data lines: %s"
                     % ", ".join("%08X" % x for x in missing))
    units_used = sorted({owner[x][0] for x in listed})
    uidx = {u: i for i, u in enumerate(units_used)}
    rev = decomp_revision(src)

    # --hooked-bodies (cmake WWHD_DECOMP_FAST): a function the runtime hooks (hooks*.txt) keeps its hook_X; the hook's
    # f_X_orig runs the decompiled body (recomp.py renames the recompiled one f_X_orig_rc, the slot's original). Listed
    # as `# hooked-body ADDR` comment lines, which only recomp.py reads (the runtime's hook stays the guest entry).
    hooked = sorted(x for x in listed if x in hooks)
    if gluer.eu:
        # canonical addresses -> EU addresses in the glued texts (the lists above stay canonical;
        # recomp.py resolves them, the tables below carry build addresses where the runtime keys by them)
        # An excluded function's body stays in its glued source (same-TU direct calls compile), but its
        # VERIFY/HostFn registrations must go: autoglue emits them for every VERIFY mark, and a gabi call
        # by address would find the USA body and run it on EU (0202EABC __sinit_hd_sound_paths_cpp set the
        # US/ path part on EU, so JaiInit.aaf was looked up under Cafe/US/ and JAISoundTable::init never ran).
        if eu_recomp:
            alt = "|".join("%08X" % a for a in sorted(eu_recomp))
            strip = re.compile(r"(?m)^[^\S\n]*(?:VERIFY(?:_NAMED)?\(\s*0x(?i:%s)\b.*|static\s+gabi::HostFn\s+wwhd_fn_(?i:%s)\b.*);\s*$\n?" % (alt, alt))
            n_stripped = 0
            for s in sorted(texts):
                texts[s], k = strip.subn("", texts[s])
                n_stripped += k
            print("decomp: EU build: %d VERIFY/HostFn registrations stripped for %d excluded functions (they stay recompiled)"
                  % (n_stripped, len(eu_recomp)))
        changed, total = set(), 0
        residue = []
        for s in sorted(texts):
            before = texts[s]
            texts[s], k = eu_rewrite(before, gluer.build, bare=True)
            if k:
                changed.add(s)
                total += k
            residue += [(s, a) for a in eu_residue(before, texts[s], gluer.build)]
        rewritten |= changed
        residue = residue[:10]
        if residue:
            sys.exit("gen.py: EU address rewrite left canonical addresses in patterns: %s"
                     % ", ".join("%s %08X" % r for r in residue))
        print("decomp: EU build: %d canonical addresses rewritten to EU addresses in %d sources" % (total, len(changed)))
    compiled = {}       # source (relative) -> the file that is compiled: itself or its rewritten copy
    for s in texts:
        if s in rewritten:
            compiled[s] = os.path.join(out, "glued", s)
            os.makedirs(os.path.dirname(compiled[s]), exist_ok=True)
            write_if_changed(compiled[s], texts[s])
        else:
            compiled[s] = os.path.join(src, s)
    def baddr(x):
        if not gluer.eu:
            return x
        try:
            return gluer.build.code(x)
        except ValueError:  # subtracted above on EU; unreachable unless the registry changed mid-run
            return x
    lines = ["# generated by tools/decomp_build/gen.py: the decompiled functions of the decomp build",
             "# (canonical addresses; recomp.py --decomp-hooks)%s" % (" from decomp %s" % rev if rev else "")]
    if gluer.eu:
        lines.append("# region EU")
    lines += ["%08X  # %s %s" % (x, owner[x][0], owner[x][1]) for x in listed if x not in hooks]
    lines += ["# hooked-body %08X  # %s %s" % (x, owner[x][0], owner[x][1]) for x in hooked]
    lines += ["# moved-site %08X  # in %08X (tools/decomp_build/fast_hooks.py)" % x for x in sorted(moved_sites)]
    # port hooks the decompiled source carries itself (port_sites.py; game build only): recomp.py keeps no function for
    # these sites
    if a.game_build:
        lines += ["# moved-site %08X  # in %08X (%s)" % (m["site"], m["func"], m["path"])
                  for m in port_sites.moved(set(listed), texts)]
    write_if_changed(os.path.join(out, "decomp_hooks.txt"), "\n".join(lines) + "\n")
    write_if_changed(os.path.join(out, "excluded.txt"), "".join(
        "%08X %-28s %-40s %s\n" % e for e in sorted(excluded)))
    # build addresses, like guest_hooked.txt below: native_rules.py compares them against the build's
    # (EU) declaration keys; canonical keys left every EU hooked function native-enterable, bypassing
    # its runtime hook (the port's true60/interp/aspect gates in hook_X) on decompiled call paths
    write_if_changed(os.path.join(out, "hooked.txt"), "".join("%08X\n" % baddr(x) for x in hooked))
    write_if_changed(os.path.join(out, "functions.tsv"), "".join(
        "%08X\t%s\t%s\n" % (baddr(x), owner[x][0], owner[x][1]) for x in listed))

    h = ["// generated by tools/decomp_build/gen.py", '#include "decomp/decomp.h"', "", 'extern "C" {']
    h += ["void f_%08X_orig%s(Cpu*);" % (x, "_rc" if x in hooks else "") for x in listed]
    h += ["}", "", "namespace decomp {", "const char* const kUnits[] = {"]
    h += ["    %s," % c_string(u) for u in units_used]
    h += ["};", "const unsigned kNumUnits = %d;" % len(units_used), "const UnitAlias kAliases[] = {"]
    al = sorted((u, c) for u, c in alias.items() if c in uidx)
    h += ["    {%s, %d}," % (c_string(u), uidx[c]) for u, c in al]
    h += ["};", "const unsigned kNumAliases = %d;" % len(al), "Slot g_slots[] = {"]
    h += ["    {0x%08Xu, %d, %s, f_%08X_orig%s%s}," % (baddr(x), uidx[owner[x][0]], c_string(owner[x][1]), x,
          "_rc, nullptr, nullptr, 0, 0, 0, 1" if x in hooks else "", "") for x in listed]
    fx = sorted(frame_exact(src) & set(listed))
    write_if_changed(os.path.join(out, "frame_exact.txt"), "".join("%08X  # %s %s\n" % (baddr(x), owner[x][0], owner[x][1]) for x in fx))
    h += ["};", "const unsigned kNumSlots = %d;" % len(listed)]
    # --guest-hooks (fast mode): the decompiled functions code mods hook; native_rules.py reads guest_hooked.txt, the
    # runtime kGuestHooked (decomp_mods.cpp: a hook outside it means this build binds its callers natively)
    gh = sorted(guest_hooks(a.guest_hooks) & set(listed)) if a.guest_hooks else []
    write_if_changed(os.path.join(out, "guest_hooked.txt"), "".join("%08X\n" % baddr(x) for x in gh))
    h += ["const uint32_t kGuestHooked[] = {%s};" % ", ".join(["0x%08Xu" % baddr(x) for x in gh] or ["0u"]),
          "const unsigned kNumGuestHooked = %d;" % len(gh)]
    h += ["const uint32_t kFrameExact[] = {%s};" % ", ".join(["0x%08Xu" % baddr(x) for x in fx] or ["0u"]),
          "const unsigned kNumFrameExact = %d;" % len(fx), "}  // namespace decomp", "", 'extern "C" {']
    entries = ["void hook_%08X(Cpu* c) { decomp::call(c, %d); }" % (x, i) for i, x in enumerate(listed) if x not in hooks]
    # a hooked function's original (recomp.py: f_X_orig calls hookorig_X): the decompiled body, else f_X_orig_rc
    entries += ["void hookorig_%08X(Cpu* c) { decomp::call(c, %d); }" % (x, i) for i, x in enumerate(listed) if x in hooks]
    hook_sources = write_hooks(out, h, entries, a.hook_shard)

    glue = cmake_path(os.path.join(HERE, "glue.cpp"))
    cm = ["# generated by tools/decomp_build/gen.py", "set(WWHD_DECOMP_UNIT_COUNT %d)" % len(units_used)]
    deps, quoted = set(), set()
    uj = []
    for i, u in enumerate(units_used):
        uj.append({"name": u, "glue": os.path.join(out, "glue", "%d.cpp" % i), "sources": [
            {"path": compiled[s], "quote": os.path.dirname(os.path.join(src, s))
             if compiled[s] != os.path.join(src, s) else None} for s in comps[u][1]]})
        gp = os.path.join(out, "glue", "%d.cpp" % i)
        # unit 0's glue defines the game units' shared thread-local block (glue.cpp, gabi.h GABI_SHARED_TLS)
        write_if_changed(gp, "// generated by tools/decomp_build/gen.py\n#define DECOMP_UNIT %s\n%s#include \"%s\"\n"
                         % (c_string(u), "#define GABI_TLS_OWNER 1\n" if i == 0 else "", glue))
        srcs = [cmake_path(compiled[s]) for s in comps[u][1]]
        deps.update(cmake_path(os.path.join(src, s)) for s in comps[u][1])
        cm.append('set(WWHD_DECOMP_UNIT_%d_NAME "%s")' % (i, u))
        cm.append("set(WWHD_DECOMP_UNIT_%d_SOURCES\n  %s)" % (i, "\n  ".join('"%s"' % s for s in srcs)))
        # a glued copy includes the headers next to its original ("..." includes)
        for s in comps[u][1]:
            if compiled[s] != os.path.join(src, s) and s not in quoted:
                quoted.add(s)
                cm.append('set_property(SOURCE "%s" APPEND PROPERTY COMPILE_OPTIONS -iquote "%s")' % (
                    cmake_path(compiled[s]), cmake_path(os.path.dirname(os.path.join(src, s)))))
    # what the lists above depend on: CMake configures again when one of these changes
    deps.update(cmake_path(p) for p in spec_files(src))
    if os.path.isfile(os.path.join(src, "tools", "verify", "specfile.py")):
        deps.add(cmake_path(os.path.join(src, "tools", "verify", "specfile.py")))
    deps.update(cmake_path(p) for p in game_builds.hook_files(os.path.join(ROOT, "tools", "recomp")))
    deps.update(cmake_path(p) for p in game_builds.decomp_only_hook_files(os.path.join(ROOT, "tools", "recomp")))
    deps.add(cmake_path(os.path.abspath(__file__)))
    deps.add(cmake_path(os.path.join(HERE, "native_returns.py")))
    deps.add(cmake_path(os.path.join(HERE, "fast_hooks.py")))
    deps.add(cmake_path(os.path.join(HERE, "port_sites.py")))
    if n_glued:
        deps.update(cmake_path(os.path.join(src, "tools", "verify", f)) for f in ("autoglue.py", "assets.py", "assets.txt")
                    if os.path.isfile(os.path.join(src, "tools", "verify", f)))
        if gluer.rpx:
            deps.add(cmake_path(gluer.rpx))
    cm.append("set(WWHD_DECOMP_GEN_DEPENDS\n  %s)" % "\n  ".join('"%s"' % d for d in sorted(deps)))
    cm.append("set(WWHD_DECOMP_HOOK_SOURCES\n  %s)" % "\n  ".join('"%s"' % cmake_path(p) for p in hook_sources))
    write_if_changed(os.path.join(out, "units.cmake"), "\n".join(cm) + "\n")
    write_if_changed(os.path.join(out, "units.json"), json.dumps(
        {"revision": rev, "functions": len(listed), "units": uj}, indent=1) + "\n")
    print("decomp: %d game units, %d functions decompiled, %d excluded (%s); %d of %d sources glued, %d model "
          "data headers" % (len(units_used), len(listed), len(excluded), os.path.join(out, "excluded.txt"),
                            n_glued, len(compiled), n_assets))
    if a.hcall or a.ptr_ic:
        nh, nf, nc = header_calls(src, out, a.hcall, a.ptr_ic, gluer.eu, gluer.build)
        print("decomp: fast mode (%s): %d calls rewritten in the sources and %d in %d of %d headers (%s)" % (
            "+".join(x for x, on in (("hcall", a.hcall), ("ptr-ic", a.ptr_ic)) if on), n_hcall, nc, nf, nh,
            os.path.join(out, HCALL_DIR)))
    nh, nc = eu_headers(src, out, gluer.build, gluer.eu)
    print("decomp: %s build: %d headers mirrored to euinc, %d addresses rewritten"
          % ("EU" if gluer.eu else "USA", nh, nc))
    if gabi_fix(src, out, gluer.build, gluer.eu):
        print("decomp: gabifix headers written (GCC/Switch fixes)")
    if skipped:
        print("decomp: %d verify units skipped (not game code: %s)" % (len(skipped), os.path.join(out, "skipped.txt")))


if __name__ == "__main__":
    main()
