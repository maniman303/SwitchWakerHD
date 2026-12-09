"""Declared hook ABI (2026-12-09): what a hook body reads and writes of the guest registers, so calleeregs.py can
summarise a hooked function instead of treating every call to it as "unknown" (which made every caller store all
dirty volatile registers around it - the measured cost of a hook).

A declaration is a comment in the runtime sources, matched to the hook by its function name (the address in it):

    // hook-abi: 028766CC reads=r3 writes=r5 calls=orig

Options (all default to the conservative choice):
    reads=<list>   rN / fN, comma separated: the registers the hook may READ
    writes=<list>  the registers it may WRITE
    calls=orig     it (transitively) calls f_XXXXXXXX_orig, so the original's summary joins both sets (default)
    calls=none     it never reaches the original
    lr=no          it never touches c->lr (only with calls=none; caller LR stores are elided then)

Validation (this module): the text of hook_<addr> and of every Cpu-taking function it calls in the sources is
scanned for c->r[N] / c->f[N] mentions (a call with `c` as its first argument is followed, three levels deep, and
a function that is not found marks the hook dynamic, which requires calls=orig). A mention the declaration does not
cover rejects the declaration with a warning: the hook stays "unknown", exactly as before. A declaration can
therefore only be wider than the truth, never narrower.
"""
import re


class Decl:
    def __init__(self, reads, writes, calls_orig, lr_read):
        self.reads = reads
        self.writes = writes
        self.calls_orig = calls_orig
        self.lr_read = lr_read

    def __repr__(self):
        return "Decl(reads=%s writes=%s calls=%s lr=%s)" % (hex(self.reads), hex(self.writes),
                                                            "orig" if self.calls_orig else "none",
                                                            "read" if self.lr_read else "no")


_HDR = re.compile(r"//\s*hook-abi:\s*([0-9A-Fa-f]{8})\s+([^\n]*)")
_R = re.compile(r"\bc->r\[(\d+)\]")
_F = re.compile(r"\bc->f\[(\d+)\]")
_LR = re.compile(r"\bc->lr\b")
_ASSIGN = re.compile(r"\s*(?:[-+|&^]|<<|>>)?=(?!=)")
_DEF = re.compile(r"\b([\w:]*hook_[0-9A-Fa-f]{8})\s*\(\s*Cpu\s*\*\s*c\s*[,)]")
_CALL_C = re.compile(r"\b([\w:]+)\s*\(\s*c\s*[,)]")
_ORIG = re.compile(r"\bf_([0-9A-Fa-f]{8})_orig\b")


def _body(text, start):
    """the balanced { } body that follows `start` (the opening brace's index)"""
    i = text.find("{", start)
    if i < 0:
        return ""
    depth = 0
    for j in range(i, len(text)):
        if text[j] == "{":
            depth += 1
        elif text[j] == "}":
            depth -= 1
            if depth == 0:
                return text[i:j + 1]
    return text[i:]


def _registers(body):
    """(reads, writes) masks mentioned in a body: c->r[N] = ... is a write, &c->r[N] or a plain mention a read"""
    reads = writes = 0
    for m in _R.finditer(body):
        n = int(m.group(1))
        bit = 1 << n if n < 32 else 0
        if not bit:
            continue
        after = body[m.end():m.end() + 4]
        if _ASSIGN.match(after):
            writes |= bit
            if body[max(0, m.start() - 1)] == "&":
                reads |= bit
        else:
            reads |= bit
    for m in _F.finditer(body):
        n = int(m.group(1))
        bit = 1 << (32 + n) if n < 32 else 0
        if not bit:
            continue
        after = body[m.end():m.end() + 16].lstrip(".ps")
        # f[N].ps0/ps1 followed by an assignment: a write; a .psN store is the common write form
        if re.match(r"\s*(?:\.ps[01])?\s*(?:[-+|&^]|<<|>>)?=(?!=)", body[m.end():m.end() + 20]):
            writes |= bit
            if body[max(0, m.start() - 1)] == "&":
                reads |= bit
        else:
            reads |= bit
    return reads, writes


def _find_def(texts, name):
    """the body of the function `name` (a qualified name's last component is searched) in any source text"""
    short = name.split("::")[-1]
    pat = re.compile(r"\b[\w:]*%s\s*\(\s*(?:Cpu\s*\*\s*c|Cpu\s*\*\s*\w+)" % re.escape(short))
    for text in texts:
        m = pat.search(text)
        if m:
            return _body(text, m.end())
    return None


def _scan(texts, body, depth=3, seen=None):
    """(reads, writes, dynamic) reached from a hook body: mentions in it and in the Cpu-taking functions it calls"""
    seen = seen or set()
    reads, writes = _registers(body)
    dynamic = False
    if depth <= 0:
        return reads, writes, True
    for m in _CALL_C.finditer(body):
        name = m.group(1)
        if name.startswith("hook_"):
            continue
        if _ORIG.fullmatch(name):
            continue  # (the original: calls=orig puts its summary in the declaration; its source is not scanned)
        if name in seen:
            continue
        seen.add(name)
        sub = _find_def(texts, name)
        if sub is None:
            dynamic = True  # (a function pointer or a helper outside the scan: only safe with calls=orig)
            continue
        r, w, d = _scan(texts, sub, depth - 1, seen)
        reads |= r
        writes |= w
        dynamic = dynamic or d
    return reads, writes, dynamic


def _mask_list(spec):
    mask = 0
    for item in spec.split(","):
        item = item.strip()
        if not item:
            continue
        m = re.fullmatch(r"r(\d+)", item)
        if m:
            mask |= 1 << int(m.group(1))
            continue
        m = re.fullmatch(r"f(\d+)", item)
        if m:
            mask |= 1 << (32 + int(m.group(1)))
            continue
        raise ValueError(item)
    return mask


def parse(texts, warn=None):
    """{hook name -> Decl} for every declaration the sources carry and whose scan agrees with it"""
    out = {}
    for text in texts:
        for m in _HDR.finditer(text):
            addr, opts = m.group(1).upper(), m.group(2)
            name = "f_%s" % addr
            body = _find_def(texts, "hook_" + addr)
            if body is None:
                if warn:
                    warn("%s: hook-abi declared but hook_%s is not in the sources" % (name, addr))
                continue
            reads, writes, calls_orig, lr_no = 0, 0, True, False
            for opt in opts.split():
                k, _, v = opt.partition("=")
                try:
                    if k == "reads":
                        reads = _mask_list(v)
                    elif k == "writes":
                        writes = _mask_list(v)
                    elif k == "calls":
                        calls_orig = v != "none"
                    elif k == "lr":
                        lr_no = v == "no"
                    else:
                        raise ValueError(opt)
                except ValueError:
                    if warn:
                        warn("%s: hook-abi option %r not understood" % (name, opt))
                    reads = writes = -1
                    break
            if reads == -1:
                continue
            found_r, found_w, dynamic = _scan(texts, body)
            if dynamic and not calls_orig:
                if warn:
                    warn("%s: hook-abi: a call the scan cannot follow and calls=none" % name)
                continue
            if found_r & ~reads or found_w & ~writes:
                if warn:
                    warn("%s: hook-abi: the source mentions r/f %s (read) %s (written), not covered by the "
                         "declaration (reads=%s writes=%s)" % (name, _fmt(found_r), _fmt(found_w), _fmt(reads),
                                                               _fmt(writes)))
                continue
            if lr_no and calls_orig:
                if warn:
                    warn("%s: hook-abi: lr=no needs calls=none (the original reads the link register)" % name)
                continue
            out[name] = Decl(reads, writes, calls_orig, not lr_no)
    return out


def _fmt(mask):
    return ",".join(["r%d" % n for n in range(32) if mask >> n & 1] +
                    ["f%d" % n for n in range(32) if mask >> (32 + n) & 1]) or "-"
