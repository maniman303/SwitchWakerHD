use # Recomp at 30 fps in the demanding scenes – without PGO

> Status note (2026-12-16): points 1–9 of `docs/recomp-optimization-opportunities.md`
> followed up this plan. Hot TLS removal + runtime `-O3`, extended CR compare→branch
> fusion, full call-count hot list/inline caps (point 8) and native lighting hooks are
> kept; LTO and CR locals were tested and reverted.
> Current build: `build/wl/hotref.nro` (~29.3 fps in the demanding sea scene at stock
> clocks, no PGO). See the opportunities doc for measurements and the next recommendation.

Research plan (2026-12-12), from the recomp source tree and disassembly of
`build/switch-dk/wwhd.elf`. No console/builds were used; every proposal below is
implementable offline and validatable with the existing lockstep gametest +
`tools/switch/perf_test.py` scenes before any deploy.

## Where recomp stands today

Passes already on (tools/recomp/fork_passes.py — all measured on console in
docs/pgo-progress.md): frame-free leaves + hidden visibility (Round A2, main −2–4%),
write-back elision before calls (Round B, main −2–4% more), CR liveness, guest registers
in locals for leaves *and* non-leaves (leaflocal), single-precision tracking, static GQRs,
jump-site caches (PPC_IJUMP), dead-tail removal, helper inlining (save/restore helpers),
hooked-function locals, inline copies of small hot leaves (≤64 guest insns, +0.2–0.7 fps),
hot layout (`hot_functions.txt`, 3,736 entries). Game code compiles `-O3 -ffp-contract=off
-fno-strict-aliasing -fwrapv`, no LTO.

PGO-full (game+runtime profile) measured **−5–6% main-thread** on CPU-bound scenes on top
of A2+B (lava 33.51→31.72 ms, village 36.44→34.27 ms, dragonroost −6.1%, windfall −4.7%);
cumulative vs the pre-rounds main ≈ −7–9%. That is the prize to capture statically:
**≈5% from layout/inlining decisions PGO makes with counts, plus whatever else is left.**
Demanding scenes (stock clocks, GPU 384 MHz now): outset_village-class scenes sit at
main ≈ 34–36 ms → need ≈ −15% main for a locked 30 fps. PGO alone (−5–6%) is not enough
either; the proposals below target ≈ −8–15% combined.

## Remaining overhead inventory (evidence)

Whole-text census of the recomp ELF (build/analysis/recomp_call_census.py):
11,031,103 instructions; 523,745 `bl` sites; **47,176 preempt-check sites**
(`ldrb [x0,#172]` + tst + branch at function entries); 24,410 `bl ppc_preempt` +
5,204 `bl ppc_preempt_again` slow paths; 14,249 `bl ppc_icall_miss` sites;
1,787 `ppc_ijump_resolve`; hot helpers still out-of-line: `ppc_frsqrte` (113 sites),
`ppc_fres` (93), `ppc_fctiwz` (123).

Generated-code census (`build/gen/code_*.c`, 79 files): **120,437 `cr_set_*` statements**,
115,344 of them within two statements of a `c->cr[` branch read (loose pattern; the strict
fusion conditions — single-bit mask, field dead after, plain `bc` — accept a subset);
14,652 `PPC_LOOP` sites; 14,965 `PPC_ICALL` sites; 1,849 `PPC_IJUMP` sites.

Per-call write-backs (calleeregs.py measurement): were 8% of hot instructions (7.0 stores/call);
Round B elided 33% → 5.3 stores/call remain. The residual stores are the ones calleeregs could
not prove dead (callee reads the register, or callee may write it and caller still needs it).

## Proposals (ranked)

### P1 — Enable CR compare→branch fusion (exists, off by default)

`tools/recomp/crlive.py:fuse_branches` already implements it: a `cr_set_*` whose field is read
only by the immediately following conditional branch (and dead after) is dropped; the branch
tests the comparison directly. Gate: `WWHD_RECOMP_CR_FUSE=1`. It is **off** because the first
build crashed shortly after the shader-cache load (cause never isolated — could be a fusion
bug or an unrelated order-dependent crash). The validator exists: `WWHD_RECOMP_CR_VERIFY=1`
keeps the store and aborts via `ppc_cr_agree` if the fused condition ever disagrees with the
stored CR bit, logging the guest address.

- Evidence of headroom: 120k `cr_set` sites; each is ~4 bit-stores (or local equivalents)
  plus the branch's reload. Even a 25% strict-fusion rate removes tens of thousands of
  store sequences from hot code. CR-dense code (collision, state machines, AI) benefits most;
  FP-heavy code (already near-zero `cmp` counts) barely notices.
- Expected gain: 1–3% main (to be measured; the loose 95% pattern-match rate is an upper bound,
  the strict subset is what counts — measurable offline by counting accepted fusions in a
  verify build's log/output).
- Risk: correctness of mask/field/bit mapping — exactly what CR_VERIFY checks mechanically.
- Validation protocol: (1) CR_VERIFY build, run gametest lockstep scenarios (offline,
  hash-identical required) + perf_test scenes on console later; any `ppc_cr_agree` abort
  names the exact guest address to fix. (2) If clean over full scenes, flip CR_FUSE default,
  re-run lockstep, then perf_test A/B (lava, windfall, dragonroost, outset_village).
- Note the fused FP compares use `__builtin_isunordered` per bit — verify NaN semantics match
  `cr_set_f` exactly (unordered sets SO+EQ… the per-bit expressions already encode that; the
  verify build proves it).

### P2 — Skip the entry preempt check in short leaves

`PPC_ENTER` (ldrb/tst/b.ne, 47,176 sites) polls the scheduler at every function entry.
Leaves (leaflocal-eligible: call nothing) cannot block, and their loops already poll via
`PPC_LOOP` (14,652 sites). For leaves below a guest-instruction budget (suggest ≤256 insns,
tunable), the check can be dropped entirely: worst-case preempt latency grows by one leaf
execution, bounded and tiny; non-leaf entries and loop heads still poll at the current rate.

- Evidence: leaves are the overwhelming majority of *dynamic* entries (e.g. `f_025200D4`
  getGameInfo alone has 14,705 call sites in the binary). 3 instructions × entries/frame.
  At an estimated 1–3M entries/frame in demanding scenes that's 3–9M instructions ≈ 1.5–4.5 ms of
  the ~35 ms main thread at 1.9 GHz IPC~1 — the single largest static saving available.
  (Entries/frame should be measured first with the existing #65 call counters
  `WWHD_RECOMP_COUNT_CALLS` on a demanding scene — one console session, later.)
- Risk: scheduler fairness/audio deadlines if a "leaf" is actually long (big unrolled bodies):
  mitigated by the insn budget + `PPC_LOOP` polls inside any loop. Core-migration semantics
  unchanged (check still happens at every non-leaf entry and loop head).
- Validation: lockstep gametest (must be hash-identical — preempt timing is not guest-visible
  in lockstep), then perf_test. Also a NONLEAF_CHECK-style assertion build is unnecessary;
  the budget is computed at translation time from the function's own insn count.

### P3 — GCC full LTO for gamecode+runtime (`-flto`, not ThinLTO)

Game code currently compiles per-TU `-O3`, no LTO. GCC's full `-flto` (the Switch toolchain's
GCC 15.2 supports it; the *ThinLTO* dialect is what cmake refuses) would let the compiler
inline across the gamecode↔runtime boundary (the census's hot helper tail — `ppc_fctiwz`
123 sites, `ppc_frsqrte` 113, `ppc_fres` 93, small `imp_*`/`ppc_*` wrappers — is exactly what
LTO inlines for free) and across game
TUs (small `f_` leaves beyond the hand-written INLINE pass's 64-insn cap, with real cost
models). This is the static analogue of most of what full-scope PGO gained on the runtime side
(render-thread/GX2 path moved −5.9% main in village under PGO-full — that half was runtime code).

- Evidence: PGO-full vs game-only delta was concentrated in outset_village (+1.95 fps vs +0.11),
  attributed to the runtime half of the profile. LTO captures cross-TU inlining without counts.
- Expected gain: 1–3% main (plus whatever P4 below doesn't catch individually).
- Risks: build time/memory (366 files; expect several× link time, GBs of RAM — build machine has
  17 GB, tight but plausible with `-flto=1` jobs limit); GCC LTO ICE risk is lower for this
  plain-C code than for the decomp C++ units (try #11's ICEs were in IPA-inline on templated
  C++), but must be treated as unproven until a full link succeeds. `-fno-semantic-interposition`
  is already effectively on via hidden visibility (Round A2).
- Validation: build-only first (link success + size), lockstep hash check, then perf_test A/B.
  Dead-code elimination side effect: expect `.text` shrinkage from unreferenced inline copies.

### P4 — Inline `ppc_frsqrte`/`ppc_fres` at call sites

Both are bit-twiddle table lookups in `runtime/src/espresso_fp.c` (Cemu tables), compiled
out-of-line and called from 113/93 sites — in vector-normalize hot paths (`cM3d_CalcPlaHD`
profile leaf, particle/ballistics code). As `static inline` in `ppc.h` (tables as
`static const` in-header, 256 B each) they become ~15-instruction sequences at each site.

- Expected gain: small but certain wherever dynamic call frequency is high (normalize is
  per-vertex/per-particle). Subsumed if P3 (LTO) lands first — do P4 only if LTO is rejected.
- Validation: lockstep (bit-exact by construction — same code, inlined).

### P5 — Write-back elision, round 2 (path-sensitive calleeregs)

Round B left 5.3 stores/call. calleeregs is function-level (LI/MD sets per callee, flow-insensitive
liveness per caller statement). Remaining provable waste:
- Per-callsite LI refinement for *known* indirect targets: `PPC_ICALL` sites whose site cache
  only ever resolves to a small target set (from IJUMP/ICALL site tables) can use the union of
  those targets' LI/MD instead of "all volatile".
- Path-sensitive liveness across branches within the caller (registers dead on the taken path
  but live on fall-through currently force stores).
- Half-register FPR tracking already exists; extend kills to ps0/ps1 pairs where the callee
  touches only one half (partially done — check coverage).

Each remaining store is 1 instruction at every dynamic call. If round 2 halves the residual
5.3 → ~2.5, that's ~3 fewer stores × (calls/frame). At an estimated 0.5–1.5M dynamic calls/frame
in demanding scenes: 0.8–2.3 ms. (Measure dynamic calls with #65 counters first — same
measurement as P2 needs.)
- Risk: analysis soundness (over-approximation is the safety property). Validation: the existing
  calleeregs test suite + lockstep; a poison-build mode (like LEAF_POISON) for the elided set
  would prove soundness mechanically.

### P6 — Refresh the hot layout and inline-leaf list from current counters

`hot_functions.txt` (3,736 entries) and the ≤64-insn inline cap predate current scenes.
The #65 counter machinery (`WWHD_RECOMP_COUNT_CALLS` + debug-server `profile` .counts,
already built) can regenerate both from demanding-scene runs: order files by measured hotness,
raise the inline cap *per function* for the top measured leaves instead of globally
(160-global measured no faster — targeted inlining avoids the icache cost).
- Expected gain: 0.5–1.5% (layout/icache), complementary to everything above.
- This is the one proposal needing console time (counter runs on village/lava at stock clocks),
  deferred until the offline proposals land.

### P7 — Indirect-call fast paths (stretch)

14,249 `ppc_icall_miss` sites and 1,849 `PPC_IJUMP` sites: sites whose target set is a single
known function (vtable slots with one class, function-pointer fields set once) could devirtualize
to direct `bl f_X` with a cheap guard, or at least a 2-entry site cache. Needs site-target
histograms (offline analysis over the game's data + counter runs). Larger project; list only.

## Sequencing

1. **Measure first** (one console session, later): #65 call/entry counts on outset_village +
   lava at stock clocks → firms up P2/P5 estimates and the P6 lists. (Not done in this research pass.)
2. **P1** (CR fusion): CR_VERIFY build → lockstep → enable → lockstep → perf_test. Pure
   recompiler change, no runtime change. Do first: biggest certain win, validator exists.
3. **P2** (leaf preempt skip): recompiler change (entry emission by leaf size), lockstep, perf_test.
4. **P4** (frsqrte/fres inline): header move, lockstep. Only if P3 deferred.
5. **P3** (GCC LTO): build-system change; gate on link success + lockstep + perf_test.
6. **P5** (calleeregs round 2): analysis work + poison validation build.
7. **P6** (layout refresh): console counter runs, regenerate lists, perf_test.

Combined target: P1 (1–3%) + P2 (1–4%) + P3/P4 (1–3%) + P5 (2–6%) + P6 (0.5–1.5%) ≈ **6–15% main** —
the PGO-full prize (~5–6%) plus a margin toward the ~15% village needs, with every step
hash-validated offline before console measurement. Recomp stays PGO-free; if P1+P2+P3 land
at the top of their ranges, demanding scenes reach locked 30 fps at 384 MHz GPU.

## Non-goals / constraints respected

No PGO, no clock changes (stock 1020/384 only), no console/Eden/builds used in this research.
All validation via tools/gametest lockstep (hash-identical required) before perf_test.py.
