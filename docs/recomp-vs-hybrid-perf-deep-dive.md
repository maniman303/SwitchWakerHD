# Recomp vs hybrid decomp — where the main-thread time goes

A measurement-based comparison of the two game implementations in this port, at the title
screen (sea_T logo hold), stock clocks (CPU 1020 MHz, GPU 384 MHz):

| Build | fps | main thread | render thread | draws |
|---|---|---|---|---|
| Recomp (`build/switch-dk`) | 29.99 | **18.7 ms** | 13.2 ms | ~2400 |
| Hybrid EU fast (decomp bodies) | 25.15 | **39.4 ms** | 14.2 ms | ~2450 |

The gap to explain is **≈ 20.7 ms per frame on the main thread**, at essentially the same
draw count and the same runtime (renderer, HLE, audio are shared code — only the *game
functions* differ). This document accounts for it from disassembly and symbol evidence.

## Method and artifacts

Offline only (no console/Eden/builds). Binaries compared:

- Recomp: `build/switch-dk/wwhd.elf` (USA addressing, `f_<guestaddr>` symbols, 39,943 game functions).
- Decomp: `build/console-logs/wwhd-be2.elf` (EU hybrid fast, current best config; ~identical to the
  39.4 ms baseline except try #14's `be<>` fast path), with USA↔EU function pairing via
  `build/switch-decomp-fast/decomp/functions.tsv`.

Scripts (rerunnable): `build/analysis/deepdive_compare.py` (pairwise disassembly metrics),
`build/analysis/deepdive_followup.py`, `build/analysis/deepdive_census.py` (whole-text call census);
raw outputs in `build/deepdive-report.json`, `build/deepdive-out.txt`, `build/deepdive-followup.txt`,
`build/deepdive-census.txt`. Hot-function selection comes from the title-hold profiles
(`build/analysis/symbolize_profile.py` on `prof-title-afskip2.samples` / `prof-title-light2-hold.samples`).

Caveats, stated once: static instruction counts include cold tails (slow paths, EH landing pads,
AutoFrame fallbacks) that rarely execute, so per-function ratios overstate the *executed* gap for
bodies with large cold parts and understate it for tiny hot functions where entry cost dominates.
Recomp `_orig` bodies are the full un-hooked translation; recomp's executed hot copies are often the
`hook_*` wrappers or inlined leaves, which are smaller (see §9).

## 1. Binary scale: 5× the instructions, 8.5× the symbols

| Metric | Recomp | Decomp-be2 | Ratio |
|---|---|---|---|
| `.text` | 44,317,704 B | 226,858,184 B | 5.12× |
| Instructions in `.text` | 11,031,103 | 56,272,906 | 5.10× |
| `t/T` symbols | 65,362 | 557,869 | 8.54× |
| `bl` sites | 523,745 | 2,504,138 | 4.78× |
| `blr` sites | 34,028 | 101,119 | 2.97× |
| `bl __aarch64_read_tp` sites | 944 | **562,774** | 596× |
| `bl` to veneer stubs | 0 | **433,229** | — |
| EH data (`.gcc_except_table` + `.eh_frame`) | 3.42 MB | 23.07 MB (2.39 + 20.68) | 6.7× |

Decomp symbol census (demangled names): `lcall*` instantiations **83,591 symbols / 15.4 MB**,
`veneer` stubs 34,758 / 0.42 MB, `gabi::` 18,937 / 6.5 MB, `wwhd_ne_*` exports 6,882 / 1.18 MB,
`hook*` 39,106 / 1.09 MB, and still-recompiled `f_*` code 78,868 / 30.9 MB. That last line matters:
the hybrid build **contains** recompiled bodies for every function it does not natively run
(30.9 MB ≈ recomp's own 28.9 MB of `f_*` code) — identical cost there. The entire gap lives in the
decomp bodies proper (~165 MB of the 227 MB) plus the glue around them.

## 2. Entry cost: 3 instructions vs a TLS/scope negotiation

Every recomp game function starts with the scheduler preempt poll — three instructions:

```asm
ldrb  w1, [x0, #172]        ; Cpu+172 = preempt flag (x0 = Cpu*)
tst   w1, #0xff
b.ne  ppc_preempt_again     ; out of line
```

The same function's decomp body (`fl_data_ratio_set(f32,f32,f32)` — source: one `fmadds`) starts:

```asm
stp   x29, x30, [sp, #-32]!
bl    __aarch64_read_tp     ; TLS block lookup (the 562,774 sites above)
add   x1, x0, #0x4, lsl #12 ; slot pointer arithmetic
add   x1, x1, #0xa48
ldr   x3, [x1]              ; ThreadState*
cbz   x3, tp_miss           ; per-thread table miss path
ldr   w0, [x3, #8]          ; NativeInfo slot: depth/flags checks
cmp   w0, #0
b.le  cold
ldr   w0, [x3, #32]         ; refusal state
ldr   w4, [x3, #24]         ; Refusal/scope state…
… ~15 more instructions of slot/state checks, argument saving to the stack
  (stp s0,s1 / str s2 in cold paths), scope-object stores …
fsub/fcvt/fmul/fadd/fcvt    ; the actual work (see §6)
… scope restore stores, ret
… plus two duplicated cold tails repeating the FP math, and EH landing pads
```

Totals for this function: recomp **23 instructions (92 B)**, of which the math is ~8; decomp
**112 instructions (448 B)**, of which the math is ~6. The entry/exit negotiation, argument
spilling, duplicated cold copies and landing pads are the other ~106. This is the recurring
shape: decomp bodies pay a fixed per-entry toll (TLS lookup, slot checks, scope save/restore,
result hand-back through `wwhd_native_scope_.ret<T>()`) that recomp bodies do not have at all —
recomp's ABI *is* the guest register file in a `Cpu` struct, read/written in place.

At title scale this toll is paid per native entry. The upstream phone measurements give the
scale (Xiaomi 14, logic pass): full scope entries cost milliseconds; the landed fast switches
(PASS_TS, LEAN_ENTRY, SLIM_SCOPE, BARE_ENTRY…) already removed the worst of it in both builds.
What remains in ours is the residue visible above: even lean entries do a `read_tp` call
(not a load — a *call*, 562,774 sites), slot-field loads and compares, and argument/result
shuffling through memory in cold paths.

## 3. Memory access: the `be<>`/`ea()` round-trip is the uniform tax

Recomp loads a guest field as: EA (already a guest register value) + precomputed offsets in
ordinary registers, base in **x28** (the base-register convention), one indexed load, one `rev`:

```asm
add   w20, w4, #0x4         ; ea+4, ea+8, ea+0xc… precomputed once for all accesses
ldr   w6, [x28, w4, uxtw]   ; base + ea
ldr   w2, [x28, w0, uxtw]
rev   w2, w2                ; big-endian guest word
```

Decomp (pre-try-#14) loads the same field through `be<T>::get()` =
`load<T>(ea(this))`: subtract base, add 4 GiB, compare against the wrap bound, `csel`,
base-indexed load, `rev` — the compiler cannot merge `ea(p+4)` into `ea(p)+4`, so **every field
access re-derives the wrap recovery**:

```asm
sub   x1, x6, x3            ; p - base
add   x8, x1, x4            ; x4 = 0x100000000
cmp   x8, x0                ; bound (materialized)
csel  w6, w6, w1, hi        ; wrapped ea or raw pointer low bits
ldr   w1, [x3, w6, uxtw]    ; base + ea
rev   w1, w1
```

Try #14 (in be2) replaces the round-trip for true window pointers with
`sub/cmp/b.hi/ldr [this]/rev`. Measured on `PSMTXMultVec` it did **not** shrink the body
(872 B/218 insns → 1980 B/495 insns): the base global is reloaded (`adrp+ldr`) and the
`0xFFFFFFFF` bound rematerialized (`mov`) at nearly every access, and the slow-path tails are
inlined per site — while in other bodies (single accesses, better CSE) it saves. Net title
effect was ≈ −0.5 ms. The structural point stands either way: **upstream pays none of this**
because its `PPC_MEM_BASE` is a compile-time constant (0x1000000000 on arm64 Linux/Android),
so `load<T>(ea(this))` folds to a direct load; Switch's runtime-placed window makes the
round-trip unavoidable at the `be<>` level, and every guest struct field access in every
decomp body pays 3–7 extra instructions for it.

## 4. Calls: direct branches vs a veneer/lcall/AutoFrame economy

Recomp calls are plain `bl f_<addr>` (523,745 sites, 0 veneers). Decomp bodies call through
three extra layers, all visible in one body each:

- **Cross-unit native calls** go via per-site `lcall` instantiations (`gabi::lcall<ADDR,…>`):
  83,591 distinct symbols / 15.4 MB of thunks, reached through 433,229 `bl …veneer` sites.
  Even when the target is register-exact (`wwhd_ne_*`, 6,882 exports), the call passes a
  veneer or an `lcall` instantiation that re-derives the slot, checks refusal state and
  shuffles arguments — vs recomp's single `bl`.
- **Guest calls from decomp bodies** (`gabi::call`, virtuals, `call_ptr`) go through
  `do_call_g` with an `ArgPack` round-trip (registers → memory pack → guest registers) and
  AutoFrame enter/reload (`AutoFrame::by_lookup`, `reload_saved` appear in hot bodies).
- **`be<>` accessors sometimes don't inline** (the dual-path fast version made some bodies
  worse): `setLightTevColorType`'s decomp body contains **482 `bl`** — a large share to
  `gabi::be<u32>::get()` itself — against recomp's **38**. Each such call is call+ret plus
  caller-saved register spills around it, for what recomp does with one indexed load.

`setLightTevColorType` totals: recomp 2,587 insns / 10,348 B (bl=38, fp=329, ld/st=1066) vs
decomp 9,354 insns / 37,416 B (bl=482, fp=60, ld/st=1990, mov=1710, cmp=663, csel=272,
adrp=497). Note the FP count: the decomp *source* restructures the work (loops over material
tables, helper calls like `getMaterialTable`, `settingTevStruct`), so the bodies are not
instruction-corresponding at all — the decompilation is a C++ reconstruction, and its call
graph at source level is much more call-heavy than the original PPC code's.

## 5. Register model: locals + elided write-backs vs scope objects

Recomp's fork passes (this fork's `tools/recomp/fork_passes.py`) keep guest registers in host
locals across calls (`leaflocal`), elide callee-saved write-backs before direct calls
(`calleeregs` claim analysis), elide volatile write-backs the callee provably doesn't read,
inline small hot leaves (≤64 guest insns) into hot callers, remove dead tails, fuse
compare→branch (validate-only), track single-precision (so FPR moves don't round-trip through
double), and lay hot functions out first (`hot_functions.txt`). The decomp build gets none of
this: it is ordinary C++ compiled by GCC, where the equivalents (inlining, CSE) fight against
the RAII scope objects (`NativeScope`, `AutoFrame`, `Local<T>`) whose construction/destruction
sequences, stack slots and EH landing pads are interleaved with the happy path — §2's example
stores its FP arguments to the stack in cold paths and restores them, for a function whose
entire math is three registers.

## 6. Floating point: mostly shared cost, decomp pays call-outs on top

Both sides emulate PPC `fmadds` in double precision with a single rounding (recomp:
`fsub/fcvt/fmul/fadd/fcvt` sequences; decomp `gabi::fmadds` helpers likewise). That part is
**not** a differentiator. The decomp extra is abstraction leakage: hot bodies call FP helpers
out-of-line where recomp inlines (`sead::scaleColor` decomp body: fp=4 instructions, 44 `bl`,
1020 insns total vs recomp 92 insns with fp=21 inlined); profile leaves show
`call_hostrt_d*` (sqrt/sin ports) at ~1.6% of game-thread samples. And `fmadds` in some TUs is
a real call, not the inlined double sequence of §2.

## 7. Duplication: the same helper recompiled per unit

Unit isolation (`ld -r`, hidden→local) gives every unit its own copy of header-inline helpers.
Census of `PSMTXMultVec(`-named symbols in decomp-be2: **20 copies** (plus `PSMTXConcat(` 21,
`PSMTXCopy(` 21, `multVec` 15) — per-file wrappers (`mdExec_concatMtx`, `CbCreate_concatMtx`, …)
each compiled into their unit. Bytes are modest (~8 KB for MultVec copies) but every copy is a
separate call target with its own entry toll (§2), and the same effect multiplies across
`gabi::` template instantiations (lcall per call site, per signature: 83,591 symbols) and
per-unit string/scope machinery — the bulk of the 8.5× symbol count and much of the 5.1× text.

## 8. Code footprint and instruction cache

227 MB of `.text` against a switch-class L2 (1–2 MB): neither build's working set fits, but
the decomp build's *hot* set is diluted by cold tails inlined after every body (be slow paths,
EH pads, AutoFrame fallbacks, duplicated FP tails as in §2), veneer stubs scattered across
34,758 sites, and per-unit duplicate copies of the same helpers. Every executed veneer/lcall
transit touches a cold line. The EH metadata alone is 23.1 MB of data the decomp build carries
(20.68 MB `.eh_frame`) vs recomp's 3.4 MB — not executed, but it is load time and page-table
pressure, and its landing pads *are* in `.text` after bodies.

The `-Os` experiment (try #13) bounds this factor from the other side: shrinking text 23%
(257→197 MB NRO) *lost* 31 ms because `-Os` also gave up unrolling/inlining the hot loops.
Footprint is a real but secondary cost; instruction count on the executed path is primary.

## 9. Honest counterpoints: where recomp is not smaller

- `wave_move`: recomp `_orig` body is **28,184 B / 7,046 insns** vs decomp 11,684 B / 2,921 insns.
  `drawVrkumo`: recomp `_orig` 25,468 B / 6,375 insns vs decomp 36,008 B / 9,002 insns.
  Recomp's executed copies are the `hook_*` wrappers / inlined-leaf variants, not `_orig`;
  statically, per-function size comparisons cut both ways for the largest bodies.
- Both sides pay double-precision FP rounding (§6) and `rev` per guest word (decomp rev counts
  are comparable: setLight 239 vs 239).
- The decomp build's still-recompiled 30.9 MB (§1) runs at recomp speed; the measured gap is
  entirely decomp bodies + glue, so per-decomp-body overhead is worse than the binary-wide
  5.1× ratio suggests.

## 10. Budget: decomposing the ≈20.7 ms

Estimates anchored to the measurements above and the title-hold profiles (machinery leaves
≈4–5% of game-thread samples ≈ 1.6–2 ms of decomp main time appear as leaves; the rest is
in-body overhead that profile leaves attribute to the bodies themselves). Ranges overlap;
the total is anchored at the measured 20.7 ms.

| Cause | Evidence | Est. share |
|---|---|---|
| Entry/exit negotiation per native call (read_tp call, TLS slot checks, scope save/restore, result hand-back, arg spills) | §2 disasm; 562,774 read_tp sites; fl_data_ratio 112 vs 23 insns | 3–5 ms |
| `be<>`/`ea()` access tax per guest field access (wrap recovery or window test + base reload + const materialization, per access) | §3 disasm; paired bodies: decomp ld/st = 19.2% of insns vs recomp 36.1% (decomp insns are overhead-dominated, accesses included) | 3–5 ms |
| Call machinery: veneer/lcall transits, `do_call_g` ArgPack round-trips, AutoFrame enter/reload, out-of-line `be::get`/helper calls (482 bl in one body) | §4; 433k veneer bl sites; 83,591 lcall syms; profile leaves for call_to/do_call_g/call_hostrt | 3–5 ms |
| Source-level call density & less unrolling (decompilation calls helpers where PPC code inlines: scaleColor, setLight fp 60 vs 329) | §4, §6 pair counts | 2–4 ms |
| Code footprint / icache (227 MB text, cold tails interleaved, duplicate copies, veneer scatter) | §1, §7, §8; bounded by try #13 | 2–4 ms |
| Function-entry duplication of FP tails & EH pads in bodies | §2, §8 | 0.5–1.5 ms |
| **Total** | | **≈20.7 ms (measured)** |

## 11. What would have to change (evidence-ranked)

1. **Eliminate the per-access `ea()` round-trip structurally** — the single largest uniform
   tax (§3). Upstream gets it free from a constant base; Switch cannot. Options in order of
   decreasing risk: keep/extend try #14 where it wins (inlined single-access sites), hoist
   `ea()` at hot-body level (matrix helpers), or — the real fix — make window pointers the
   only form by construction so `be::get` can be a plain load (needs a proof that raw tokens
   never reach `be<>`, which today they may).
2. **Cut entry toll further**: BARE_ENTRY-class direct entries for lease/exact bodies already
   landed upstream and are on; the remaining 562k `read_tp` sites are mostly *in-body* TLS
   block loads (`GABI_TLS_`), where PASS_TS-style threading already helps on clang but measured
   worse under GCC downstream.
3. **Reclaim call density**: inline the be accessors that GCC leaves out-of-line in large
   bodies (force-inline variants), and hoist `ea()` out of per-element loops in matrix helpers.
4. **ThinLTO across units** (upstream: −1.69 ms phone) would attack duplication (§7) and
   cross-unit call overhead (§4) together — but it is clang-only upstream and GCC ICEs on
   dozens of units here (try #11); no upstream GCC path exists.
5. **Footprint**: function-section GC / dead-copy elimination could remove a slice of the
   227 MB, but try #13 shows size alone is not the binding constraint.

No single item closes 20.7 ms; the gap is the product of a C++ reconstruction's call density,
a variable-base memory model, and per-entry safety machinery that recomp's register-file ABI
does not need. Items 1+3+4 together are the only identified path that plausibly reaches the
required ~7 ms (39.4 → ≤32.4 ms for a stable 30 fps at title draws).
