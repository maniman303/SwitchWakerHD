"""Condition-register liveness for one recompiled function chunk.

Every PowerPC compare (and record form) writes four CR bits (lt, gt, eq, so), and ppc2c turns each
into four byte stores into the Cpu struct, which the C compiler cannot drop: the struct is visible
to every callee. Usually only one bit is ever read (by the next conditional branch). This pass finds
the bits that can still be read after each writer and rewrites cr_set_* / cr0_rc into the masked
forms (ppc.h: cr_set_s_m ...), which store only those.

Assumptions, from the PowerPC EABI the game's compiler follows:
- At a return (blr), only the callee-saved fields cr2-cr4 matter to the caller.
- A call may read cr1.eq (bit 6: "FP arguments in registers" for varargs functions); every other
  bit passes through the call unchanged (so a bit the caller reads after the call stays live).
Everything the analysis cannot see counts as reading all 32 bits: branches and tail calls out of
the chunk (a chunk can be part of a larger function), indirect jumps, traps, mfcr, unimplemented
instructions and instruction-level hooks.
"""
import re

ALL = 0xFFFFFFFF
NONVOLATILE = 0x000FFF00  # cr2, cr3, cr4 (bits 8-19)
CR1_EQ = 1 << 6

_WRITER = re.compile(r"\b(cr_set_s|cr_set_u|cr_set_f)\(c, (\d+), (.*?)\);|\bcr0_rc\(c, (.*?)\);")
_CR_READ = re.compile(r"(?<!&)c->cr\[(\d+)\](?!\s*=[^=])")


def field_bits(f):
    return 0xF << (4 * f)


def effects(addr, w, s):
    """CR bits read (before the instruction) and written by it, from the word and its C."""
    op = w >> 26
    reads = kills = 0
    if "ppc_unimplemented" in s or "ppc_trap" in s:
        reads = ALL
    if op == 16:  # bc
        bo, bi = (w >> 21) & 31, (w >> 16) & 31
        if not bo & 0x10:
            reads |= 1 << bi
    elif op == 19:
        xo = (w >> 1) & 0x3FF
        d, a, b = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
        if xo in (16, 528):  # bclr / bcctr
            if not d & 0x10:
                reads |= 1 << a
        elif xo in (257, 449, 193, 225, 33, 289, 129, 417):  # cr logical
            reads |= (1 << a) | (1 << b)
            kills |= 1 << d
        elif xo == 0:  # mcrf
            reads |= field_bits(a >> 2)
            kills |= field_bits(d >> 2)
    elif op == 31:
        xo = (w >> 1) & 0x3FF
        d = (w >> 21) & 31
        if xo == 19:  # mfcr
            reads = ALL
        elif xo == 144:  # mtcrf
            fxm = (w >> 12) & 0xFF
            for i in range(8):
                if fxm & (0x80 >> i):
                    kills |= field_bits(i)
        elif xo == 512:  # mcrxr
            kills |= field_bits(d >> 2)
        elif xo == 150:  # stwcx.
            kills |= field_bits(0)
        elif xo == 4:  # tw
            reads = ALL
    elif op == 63 and ((w >> 1) & 0x3FF) == 64:  # mcrfs
        kills |= field_bits(((w >> 21) & 31) >> 2)
    elif op in (3, 17):  # twi, sc
        reads = ALL
    if "c->cr[4] = c->cr[5] = c->cr[6] = c->cr[7] = 0;" in s:  # FP record form
        kills |= field_bits(1)
    m = _WRITER.search(s)
    field = None
    if m:
        field = int(m.group(2)) if m.group(1) else 0
        kills |= field_bits(field)
    return reads, kills, field


def analyze(insns, cur_start, cur_end, jump_tables, branch_target, sites):
    """insns: list of (addr, word, c_source). Returns the bits live after each instruction."""
    n = len(insns)
    index = {a: i for i, (a, _, _) in enumerate(insns)}
    reads, kills, succ, exits, is_call = [0] * n, [0] * n, [None] * n, [0] * n, [False] * n
    fields = [None] * n
    for i, (a, w, s) in enumerate(insns):
        r, k, f = effects(a, w, s)
        if a in sites:
            r = ALL
        reads[i], kills[i], fields[i] = r, k, f
        op = w >> 26
        nxt = [i + 1] if i + 1 < n else []
        ex = 0 if i + 1 < n else ALL  # falling off the chunk continues in the next one
        targets = []
        if op == 18 or op == 16:  # b, bc
            conditional = op == 16 and ((w >> 21) & 0x14) != 0x14
            if w & 1:
                is_call[i] = True
            else:
                t = branch_target(a, w)
                inside = t is not None and cur_start <= t < cur_end and t in index
                if inside:
                    targets.append(index[t])
                taken = 0 if inside else ALL  # out of the chunk: a tail call or another chunk
                if conditional:
                    ex |= taken
                else:
                    nxt, ex = [], taken
        elif op == 19 and ((w >> 1) & 0x3FF) in (16, 528):  # bclr, bcctr
            xo = (w >> 1) & 0x3FF
            conditional = ((w >> 21) & 0x14) != 0x14
            if w & 1:
                is_call[i] = True
            else:
                if xo == 16:
                    taken = NONVOLATILE  # return
                else:
                    taken = ALL  # indirect jump: jump-table cases inside the chunk, or dispatch
                    jt = jump_tables.get(a)
                    if jt:
                        base, count = jt
                        for j in range(count):
                            slot = base + 4 * j
                            if cur_start <= slot < cur_end and slot in index:
                                targets.append(index[slot])
                if conditional:
                    ex |= taken
                else:
                    nxt, ex = [], taken
        if is_call[i]:
            reads[i] |= CR1_EQ
        succ[i] = nxt + targets
        exits[i] = ex
    live_out = [0] * n
    live_in = [0] * n
    changed = True
    while changed:
        changed = False
        for i in range(n - 1, -1, -1):
            out = exits[i]
            for j in succ[i]:
                out |= live_in[j]
            lin = reads[i] | (out & ~kills[i])
            if out != live_out[i] or lin != live_in[i]:
                live_out[i], live_in[i] = out, lin
                changed = True
    return live_out, fields


def _fuse_operand_names(args):
    """Identifiers whose values the fused branch expression reads from the compare's operands."""
    names = set()
    for a in args:
        names.update(re.findall(r"c->[rf]\[\d+\](?:\.ps[01])?", a))
        names.update(re.findall(r"\b[rf]\d+(?:_[01])?\b", a))
    return names


def _fuse_mentions(s, names):
    for n in names:
        if n.startswith("c->"):
            if n in s:
                return True
        elif re.search(r"\b%s\b" % re.escape(n), s):
            return True
    return False


def _fuse_crossable(addr, w, s, labels, sites, names):
    """A straight-line instruction the fusion may move the CR test across: no alternate entry,
    CR effect, control flow, call/hook, or write to the compare's operands."""
    if addr in labels or addr in sites:
        return False
    op = w >> 26
    if op in (16, 17, 18, 19):  # branches, sc, bclr/bcctr/calls
        return False
    r, k, _ = effects(addr, w, s)
    if r or k:  # any CR read or write (including record forms)
        return False
    if any(t in s for t in ("c->cr", "cr_set_", "cr0_rc", "ppc_mfcr", "ppc_mtcrf", "ppc_mtcr", "ppc_cr_",
                            "return", "goto ", "MUSTTAIL", "PPC_", "ppc_dispatch", "ppc_unimplemented",
                            "ppc_trap", "hook_", "site_", "imp_")):
        return False
    if re.search(r"\bf_[0-9A-F]{8}", s):
        return False
    return not _fuse_mentions(s, names)


def fuse_branches(insns, live_after, fields, labels=(), sites=(), check=False, verify=False):
    """(2026-12-09; 2026-12-16 across straight-line instructions) Compare -> branch fusion: a compare
    whose field is read only by a later conditional branch (and is dead after it) is not stored at all
    - the branch tests the comparison itself. Runs after rewrite(), so the writer is the plain form
    (cr_set_s(c, F, A, B);) or its masked one (cr_set_s_m(c, F, A, B, m);); the store is dropped only
    when the mask holds nothing but the branch's bit, so no other reader loses a value. FP compares use
    the same comparisons cr_set_f does. Crossing intervening instructions is allowed only when they are
    straight-line, have no CR effect, are not labels/sites, and do not mention the compare operands; the
    branch address itself must not be a label (an alternate entry could skip the compare).

    A branch that uses CTR is left alone (cond_expr rebuilds its condition). With check
    (WWHD_RECOMP_CR_CHECK) nothing is fused: the branch would read a poisoned bit, which is exactly what
    validates the deadness decision at run time.

    With verify (WWHD_RECOMP_CR_VERIFY, used together with CR_FUSE for a validation build) the compare's
    store is KEPT and the branch condition is wrapped in ppc_cr_agree(fused, c->cr[bit], ...): a fusion that
    disagreed with the hardware comparison aborts and logs the address, so a whole scene proves or refutes
    the mask/field/bit mapping the fusion uses."""
    _WRITER = re.compile(r"^\s*(cr_set_s|cr_set_u|cr_set_f)(_m)?\(c, ([^;]*)\);\s*$")
    _BRANCH_BIT = re.compile(r"c->cr\[(\d+)\]")
    out = []
    i = 0
    n = len(insns)
    while i < n:
        a, w, s = insns[i]
        if not check:
            m = _WRITER.match(s)
            if m:
                args = m.group(3).split(", ")
                if len(args) in (3, 4):
                    field = int(args[0])
                    lo, hi = args[1], args[2]
                    mask = int(args[3]) if len(args) == 4 else 0xF
                    names = _fuse_operand_names([lo, hi])
                    # Find the first branch after only crossable straight-line instructions.
                    j = i + 1
                    while j < n:
                        na, nw, ns = insns[j]
                        if (nw >> 26) in (16, 17, 18, 19):
                            break
                        if not _fuse_crossable(na, nw, ns, labels, sites, names):
                            break
                        j += 1
                    if j < n:
                        na, nw, ns = insns[j]
                        if (nw >> 26) == 16 and not (nw & 1) and na not in labels and na not in sites:
                            bo, bi = (nw >> 21) & 31, (nw >> 16) & 31
                            bit_field, bit = bi >> 2, bi & 3
                            bit_on = 1 << bit  # (the C mask is field-relative: 1 lt, 2 gt, 4 eq, 8 so)
                            if bit_field == field and (live_after[j] & (1 << bi)) == 0 and (mask & ~bit_on) == 0 \
                                    and (bo & 0x04) and _BRANCH_BIT.search(ns):
                                if m.group(1) == "cr_set_f":
                                    expr = ["(%s < %s)" % (lo, hi), "(%s > %s)" % (lo, hi),
                                            "(%s == %s)" % (lo, hi),
                                            "__builtin_isunordered(%s, %s)" % (lo, hi)][bit]
                                else:
                                    expr = ["(%s < %s)" % (lo, hi), "(%s > %s)" % (lo, hi),
                                            "(%s == %s)" % (lo, hi), "c->xer_so"][bit]
                                if verify:
                                    cond = "ppc_cr_agree(%s, c->cr[%d], c, 0x%08Xu)" % (expr, bi, na)
                                    new_branch = ns.replace("c->cr[%d]" % bi, cond)
                                    if new_branch != ns:
                                        out.append((a, w, s))  # (the store stays: what the check compares against)
                                        out.extend(insns[i + 1:j])
                                        out.append((na, nw, new_branch))
                                        i = j + 1
                                        continue
                                else:
                                    new_branch = ns.replace("c->cr[%d]" % bi, expr)
                                    if new_branch != ns:
                                        out.append((a, w, ";"))  # the compare stores nothing
                                        out.extend(insns[i + 1:j])
                                        out.append((na, nw, new_branch))
                                        i = j + 1
                                        continue
        out.append((a, w, s))
        i += 1
    return out


def rewrite(s, field, live_after, check=False, addr=0):
    """The instruction's C with its CR writer reduced to the live bits."""
    if field is not None:
        m = (live_after >> (4 * field)) & 0xF

        def repl(mo):
            if m == 0xF:
                return mo.group(0)
            if mo.group(1):
                kind, f, args = mo.group(1), mo.group(2), mo.group(3)
                if m == 0 and kind != "cr_set_f" and not check:
                    return ";"
                return "%s_m(c, %s, %s, %d);" % (kind, f, args, m)
            if m == 0 and not check:
                return ";"
            return "cr0_rc_m(c, %s, %d);" % (mo.group(4), m)
        s = _WRITER.sub(repl, s, count=1)
    if check:
        s = _CR_READ.sub(lambda mo: "ppc_cr_read(c, %s, 0x%08Xu)" % (mo.group(1), addr), s)
    return s
