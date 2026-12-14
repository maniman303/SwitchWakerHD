"""Register-effect summaries (LI/MD over the volatile registers) for the runtime's imp_* functions,
read off their C++ sources (worklog S3/S5, 2026-12-13).

calleeregs summarises the recompiled game functions from their translated statements; the imp_*
functions are host C++ and were "unknown" (every caller stored and reloaded everything). Their
bodies follow a tight idiom (arg(c, i) reads, ret(c, v) writes, direct c->r[N] accesses), so the
effects can be read off conservatively:

- arg/arg64/farg reads, ret/ret64 writes, direct c->r[N]/c->f[N] accesses (assignment = write);
- calls that receive the Cpu* as a whole argument are followed into their definitions (same
  sources, any file); a call that cannot be followed poisons the summary to all-volatile;
- the register arrays escaping (address taken other than a plain read/write slot, decayed to a
  pointer), a computed register index (arg(c, i), c->r[i]), or a name with two different
  definitions also poison: the caller then falls back to store-everything.

Only summaries whose writes touch no callee-saved register are returned (leaflocal's elision
trusts the EABI for those); the rest stay unknown. The result feeds calleeregs.Summaries(imp=...)
so a bare imp_ call statement takes the same LI/MD write-back path as a direct game call.

    python3 -I tools/recomp/imp_summaries.py   # stats + the summaries of the hot GX2 imports
"""
import os
import re
import sys

V_GPR = [0] + list(range(3, 13))
V_FPR = list(range(14))
VMASK = sum(1 << n for n in V_GPR) | sum(1 << (32 + n) for n in V_FPR)

BENIGN = set("""memcpy memmove memset memcmp strlen strncpy strcpy strcmp strncmp strcat strncat
sprintf snprintf printf fprintf vsnprintf log_msg LOG new delete free malloc realloc calloc
ppc_ptr ld8 ld16 ld32 ld64 st8 st16 st32 st64 ld32s ld64s psq_load psq_store psq_load_l psq_store_l
ldf64 stf64 ldf32 stf32 ldps psq_load_slow psq_store_slow ppc_mem_base
swap32 swap16 bswap32 bswap16 rev32 rev16 sign_extend sext zext
hash_bytes hash_str""".split())
SKIP_CALLS = BENIGN | {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'static_cast', 'reinterpret_cast',
                       'const_cast', 'dynamic_cast', 'alignof', 'arg', 'arg64', 'ret', 'ret64', 'farg'}

# Receiver-agnostic on purpose (2026-12-14 audit): imp bodies and their helpers reach the guest
# registers through c, cpu, differently-named Cpu& parameters and lambda captures alike. Matching
# any receiver over-approximates (a coincidental .r[...] on another struct only ever widens LI/MD
# or poisons), which is the sound direction.
ARG_RE = re.compile(r'\barg(?:64)?\s*\(\s*\w+\s*,\s*(\d+)\s*\)')
RET_RE = re.compile(r'\bret(?:64)?\s*\(\s*\w+\s*[,)]')
FARG_RE = re.compile(r'\bfarg\s*\(\s*\w+\s*,\s*(\d+)\s*\)')
REG_R = re.compile(r'\b\w+\s*(?:->|\.)\s*r\[(\d+)\]')
REG_F = re.compile(r'\b\w+\s*(?:->|\.)\s*f\[(\d+)\]')
ADDR_R = re.compile(r'&\s*\w+\s*(?:->|\.)\s*r\[(\d+)\]')
ADDR_F = re.compile(r'&\s*\w+\s*(?:->|\.)\s*f\[(\d+)\]')
DECAY_RE = re.compile(r'\b\w+\s*(?:->|\.)\s*[rf](?![\w\[\.])')
VARINDEX_RE = re.compile(r'\b\w+\s*(?:->|\.)\s*[rf]\[\s*(?!\d+\s*\])')  # any non-literal index (c->f[1+i], c->r[i])
VARARG_RE = re.compile(r'\barg(?:64)?\s*\(\s*\w+\s*,\s*[a-zA-Z_]')
VARFARG_RE = re.compile(r'\bfarg\s*\(\s*\w+\s*,\s*[a-zA-Z_]')
DISPATCH_RE = re.compile(r'\bppc_dispatch\s*\(|PPC_ICALL|PPC_ENTER|\(\s*\*\s*\w+\s*\)\s*\(')
PSQ_LOAD_RE = re.compile(r'\bpsq_load(?:_l|_slow_l)?\s*\(\s*\w+\s*,\s*(\d+)')   # writes f[N]
PSQ_STORE_RE = re.compile(r'\bpsq_store(?:_l|_slow_l)?\s*\(\s*\w+\s*,\s*(\d+)')  # reads f[N]
GLOBAL_CPU_RE = re.compile(r'\b(?:t_cpu|t_game|g_hold_child_cpu)\b')
MEMCPU_NAMES = {'memcpy', 'memmove', 'memset', 'memcmp', 'bcopy'}
CALL_RE = re.compile(r'\b([A-Za-z_]\w*)\s*\(')
HLE_RE = re.compile(r'HLE\(\s*(\w+)\s*,\s*(\w+)\s*\)\s*\{')
DEF_RE = re.compile(r'(?:^|\n)\s*(?:static\s+|inline\s+|extern\s+"C"\s+|__attribute__\([^)]*\)\s+)*'
                    r'[\w:<>,*&\[\]\s]+?\b(\w+)\s*\([^;{}]*\)\s*(?:const\s*)?\{')


def _brace_body(text, open_idx):
    depth = 0
    for i in range(open_idx, len(text)):
        ch = text[i]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                return text[open_idx:i + 1]
    return text[open_idx:]


def _strip(s):
    s = re.sub(r'//[^\n]*', '', s)
    s = re.sub(r'/\*.*?\*/', '', s, flags=re.S)
    s = re.sub(r'"(?:\\.|[^"\\])*"', '""', s)
    s = re.sub(r"'(?:\\.|[^'\\])'", "'x'", s)
    return s


def _reg_bit(kind, n):
    if kind == 'r':
        return (1 << n) if n in V_GPR else 0
    return (1 << (32 + n)) if n in V_FPR else 0


def _is_write(tail):
    return bool(re.match(r'\s*(?:[-+|&^]?=|<<=|>>=|\+\+|--)', tail)) and not tail.lstrip().startswith('==')


def _analyze(body, funcs, collisions, gcpu_funcs, depth, seen):
    li = md = 0
    saved_md = False
    # (2026-12-14 audit after the imp2 crash entering gameplay: an address-taken register slot can be
    # written through by its callee beyond that one register, a computed index hides which register,
    # and a dispatch runs guest code that touches everything — all poison, never summarise.)
    poison = bool(DECAY_RE.search(body) or VARINDEX_RE.search(body) or VARARG_RE.search(body)
                  or VARFARG_RE.search(body) or DISPATCH_RE.search(body) or GLOBAL_CPU_RE.search(body)
                  or ADDR_R.search(body) or ADDR_F.search(body))
    for m in PSQ_LOAD_RE.finditer(body):
        md |= _reg_bit('f', int(m.group(1)))
    for m in PSQ_STORE_RE.finditer(body):
        li |= _reg_bit('f', int(m.group(1)))
    for m in ARG_RE.finditer(body):
        n = 3 + int(m.group(1))  # arg(c, i) reads c->r[3+i] (runtime.h)
        if '64' in m.group(0):
            li |= _reg_bit('r', n) | _reg_bit('r', n + 1)
        else:
            li |= _reg_bit('r', n)
    for m in FARG_RE.finditer(body):
        li |= _reg_bit('f', 1 + int(m.group(1)))
    for m in REG_R.finditer(body):
        n = int(m.group(1))
        b = _reg_bit('r', n)
        if _is_write(body[m.end():m.end() + 12]):
            md |= b
            if n == 1 or 14 <= n <= 31:
                saved_md = True
            if re.match(r'\s*[-+|&^<>]', body[m.end():m.end() + 12]):
                li |= b
        else:
            li |= b
    for m in REG_F.finditer(body):
        n = int(m.group(1))
        b = _reg_bit('f', n)
        if _is_write(body[m.end():m.end() + 12]):
            md |= b
            if 14 <= n <= 31:
                saved_md = True
        else:
            li |= b
    for m in RET_RE.finditer(body):
        md |= _reg_bit('r', 3) | (_reg_bit('r', 4) if '64' in m.group(0) else 0)
    for m in CALL_RE.finditer(body):
        nm = m.group(1)
        if nm in ('COVERAGE_DRAW', 'NATIVE_COVERAGE'):
            continue  # macro invocations: no-ops in this build, their argument text is not a call
        if nm in SKIP_CALLS and nm not in MEMCPU_NAMES:
            continue
        args, depth_parens, start = [], 0, m.end()
        for i in range(m.end(), min(len(body), m.end() + 400)):
            ch = body[i]
            if ch in '([{':
                depth_parens += 1
            elif ch in ')]':
                if depth_parens == 0:
                    args.append(body[start:i])
                    break
                depth_parens -= 1
            elif ch == '}' and depth_parens == 0:
                break
            elif ch == ',' and depth_parens == 0:
                args.append(body[start:i])
                start = i + 1
        def _receives_cpu(a):
            t = a.strip()
            return t in ('c', 'cpu') or bool(re.match(r'(?:c|cpu)\s*(?:->|\.)', t))
        if not any(_receives_cpu(a) for a in args):
            continue  # does not receive the Cpu*: cannot touch guest registers through it
        if nm in MEMCPU_NAMES or nm in gcpu_funcs:
            poison = True  # a whole-Cpu memcpy/memset, or a callee that reaches registers via a global
            continue
        if depth > 4 or nm in seen or nm in collisions or nm not in funcs:
            poison = True
            continue
        cli, cmd, csaved, cpoison = _analyze(funcs[nm], funcs, collisions, gcpu_funcs, depth + 1, seen | {nm})
        li |= cli
        md |= cmd
        saved_md = saved_md or csaved
        poison = poison or cpoison
    return li, md, saved_md, poison


def build(src_root):
    """src_root: the runtime/src folder. Returns {imp_name: (LI, MD)} for the usable summaries."""
    funcs = {}
    collisions = set()
    for dp, _, fns in os.walk(src_root):
        for fn in fns:
            if not fn.endswith((".cpp", ".c", ".h")):
                continue
            try:
                t = _strip(open(os.path.join(dp, fn), errors="replace").read())
            except OSError:
                continue
            for m in HLE_RE.finditer(t):
                name = "imp_%s_%s" % (m.group(1), m.group(2))
                funcs[name] = _brace_body(t, t.index('{', m.start()))
            for m in DEF_RE.finditer(t):
                nm = m.group(1)
                if nm in ("if", "for", "while", "switch", "catch", "return", "sizeof"):
                    continue
                body = _brace_body(t, t.index('{', m.start()))
                if nm in funcs and funcs[nm] != body:
                    collisions.add(nm)
                funcs.setdefault(nm, body)
    gcpu_funcs = {nm for nm, b in funcs.items() if GLOBAL_CPU_RE.search(b)}
    # (2026-12-14) whitelist after the imp2/imp4 crashes entering gameplay: only the GX2 record/draw/set
    # family and the cache/memory coreinit functions — hand-audited bodies (arg/ret/emit idiom, helpers
    # receiving values only) and the overwhelming majority of dynamic imp_ calls. Everything else
    # (OS, FS, AX, nn_*, snd, ...) stays unknown: its calls are rare per frame next to GX2's ~70k.
    coreinit_ok = {"imp_coreinit_DCFlushRange", "imp_coreinit_DCFlushRangeNoSync", "imp_coreinit_DCInvalidateRange",
                   "imp_coreinit_DCStoreRange", "imp_coreinit_DCStoreRangeNoSync", "imp_coreinit_DCZeroRange",
                   "imp_coreinit_memcpy", "imp_coreinit_memmove", "imp_coreinit_memset"}
    # (2026-12-14 bisect imp6a) display-list core only; setters split out until the crash site is found
    gx2_core_ok = {"imp_gx2_GX2DrawEx", "imp_gx2_GX2DrawIndexedEx", "imp_gx2_GX2CallDisplayList",
                   "imp_gx2_GX2DirectCallDisplayList", "imp_gx2_GX2BeginDisplayListEx", "imp_gx2_GX2EndDisplayList",
                   "imp_gx2_GX2Flush", "imp_gx2_GX2DrawDone", "imp_gx2_GX2SetContextState",
                   "imp_gx2_GX2SetupContextStateEx", "imp_gx2_GX2Invalidate", "imp_gx2_GX2CopySurface",
                   "imp_gx2_GX2CopyColorBufferToScanBuffer", "imp_gx2_GX2ClearBuffersEx",
                   "imp_gx2_GX2ClearDepthStencilEx", "imp_gx2_GX2ClearColor"}
    gx2_draw_ok = {"imp_gx2_GX2DrawEx", "imp_gx2_GX2DrawIndexedEx", "imp_gx2_GX2CallDisplayList",
                   "imp_gx2_GX2DirectCallDisplayList", "imp_gx2_GX2BeginDisplayListEx", "imp_gx2_GX2EndDisplayList",
                   "imp_gx2_GX2Flush", "imp_gx2_GX2DrawDone"}  # (2026-12-14 bisect imp6c) + DC/mem above
    gx2_state4 = {"imp_gx2_GX2CopySurface", "imp_gx2_GX2SetContextState", "imp_gx2_GX2SetupContextStateEx",
                  "imp_gx2_GX2Invalidate"}  # (imp6j: confirm Invalidate)
    out = {}
    for name, body in sorted(funcs.items()):
        if not (name in gx2_draw_ok or name in gx2_state4 or name in coreinit_ok):
            continue
        li, md, saved_md, poison = _analyze(body, funcs, collisions, gcpu_funcs, 0, {name})
        if poison or saved_md:
            continue
        out[name] = (li & VMASK, md & VMASK)
    return out


def main():
    root = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    summ = build(os.path.join(root, "runtime", "src"))
    print("imp summaries: %d usable" % len(summ))
    if summ:
        print("avg LI %.1f MD %.1f (of 25)" % (
            sum(bin(v[0]).count('1') for v in summ.values()) / len(summ),
            sum(bin(v[1]).count('1') for v in summ.values()) / len(summ)))
    for k in ("imp_gx2_GX2DrawEx", "imp_gx2_GX2CallDisplayList", "imp_gx2_GX2SetContextState",
              "imp_coreinit_memmove"):
        if k in summ:
            li, md = summ[k]
            print("%s LI=0x%x MD=0x%x" % (k, li, md))
    return 0


if __name__ == "__main__":
    sys.exit(main())
