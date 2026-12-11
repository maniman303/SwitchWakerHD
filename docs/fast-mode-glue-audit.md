# Fast-mode glue bugs: garbled graphics, broken fades, and the project audit for siblings

Analysis of the EU fast decomp build's garbled 3D, backwards title-logo fade and instant-cut screen
transitions; why none of them fired in the recompiled/plain builds; and an audit of the whole tree
for more instances of the same root causes. Companion to `docs/fast-mode-analysis.md` (the garble
bisect) and `docs/decomp-build.md`.

**Method.** Recompiled EU originals (`build/gen-decomp-eu-fastmin/code_*.c`), glued EU decomp bodies
(`build/switch-decomp-eu-fast/decomp/glued`), the decl table (`decomp/decl/handoff.tsv`, `livein.tsv`),
`native.txt`, the EU/USA game images (`decomp/verify/image.bin`, `image_canon.bin`), Eden fader traces
(`WWHD_INTERP_FADER_TRACE`, logs only — no screenshots), and throwaway audit scripts under
`build/analysis/` (`inherited_scan.py`, `inherited_scan2.py`, `audit3.py`, `audit4_rawlit.py`).
Nothing in the `decomp/` submodule was edited.

## 0. TL;DR

| # | Symptom | Root cause | Fix (port-side) |
|---|---------|-----------|-----------------|
| G1 | EU fast 3D garbled (trig/sqrt garbage) | `hostrt_native_math.cpp` read libm constants at hardcoded **canonical** addresses; EU data shift at `0x1018A5C0..0x1018A990` is +16 | `WWHD_NMATH_DATA_SHIFT` from `builds.py data_steps()` at configure time, applied in `k32`/`k64`/`ld8`; fail-closed if the range is not one shift run |
| G2 | EU fast hooks bypassed on decompiled call paths (aspect/interp gates skipped) | `gen.py` wrote `hooked.txt` with **canonical** addresses; `native_rules.py` compares against EU build addresses → only 48 of 274 hooked functions were recognised on EU | Write build addresses (`baddr(x)`), like `guest_hooked.txt` |
| G3 | EU plain crash in `compareParameterBlendEntries`; texture vtable stored corrupted (`0x1016EFC4` → `7D2EEFC4`, branch to 0) | gabifix `ea()` subtracted the window base from null-based pointers; Switch/Eden window base is an ASLR address, not a multiple of 2³² | `ea()` wrap fix in `GABIFIX_PATCHES` (`tools/decomp_build/gen.py:283`) |
| F1 | Title logo plays **backwards** (fades out at boot, gone in ~125 frames) | `hdUiFrameController::play()` dropped the rate argument its callers pass in f1; the animator read its speed from whatever f1 held (−1.0) | Gabifix header: `play(f32 rate)` forwards it; `gen.py --anim-rate-fix` patches the two call sites |
| F2 | Screen transitions cut instantly (loading→title, title→file select) | `hdFaderMgr_c::isDone` dropped r4: its only caller passes the fade-out duration in r4, the original forwards it untouched to `JUTFader::startFadeOut(time)`, the decompiled body passed only `(task)` → time = residue 0 | `native_rules.py`: keep `isDone` guest-entered (same pattern as delegate-invoke) so the Cpu registers survive |
| L1 | Latent: EU sqrtf wrong when native-math is off | The `hostrt_libm.cpp` sqrtf port (the FAST_LIBM fallback) read its two constants at canonical `0x1018A848/A84C` with no shift (reads 4.98e-07 / −0.00031 instead of 0.0 / 0.25 on EU) | Same `WWHD_NMATH_DATA_SHIFT` applied to both loads; define now passed to both files |

F1 and F2 are the same bug shape in two register classes; G1/G2/L1 are the address-keying shape.
Everything below is the evidence, why the plain builds never saw any of it, and the audit that
looked for more.

## 1. The two root-cause shapes

### 1a. Canonical addresses used where EU build addresses are required (G1, G2, L1)

The decompilation is written against the USA (canonical) build. Two translations stand between it
and a running EU fast build, and each bug is a place that silently assumed one translation away:

1. **Canonical → EU** (`builds.py` code/data shift maps): addresses in sources, tables and
   constants must be rewritten, or must be accessed only through guest loads of EU-rewritten code.
2. **Guest registers → host native entry** (fast mode): a decompiled body entered natively receives
   only the registers its decl/signature declares; everything else in the emulated Cpu is whatever
   the last host code left there (see 1b).

G1: the native-math ports are host C++ that reads constants from guest memory at literal canonical
addresses. On EU those addresses hold neighbouring constants (verified in the images: at
`0x1018A848` USA has 0.0, EU has 4.98e-07; the EU value 0.0 is at `0x1018A858`). Sin/cos/sqrt then
return garbage and the 3D view collapses while 2D still draws — the original garble signature.

G2: `hooked.txt` is the list that tells `native_rules.py` “these functions are runtime-hooked,
never enter them natively”. It was written with canonical addresses while its neighbours
(`guest_hooked.txt`, `functions.tsv`, `frame_exact.txt`) were written with build addresses. On USA
(canonical = build) nothing happens; on EU every key missed, so hooked functions (fade
`calcFade`, aspect/glyph draw gates, true60 gates) were exported as native entries and decompiled
callers bypassed `hook_X` entirely. EU `native.txt` went from 48 `runtime hook` rows to 274
(USA: 276 in the stale USA build). This was a real bug with real effects (gates bypassed), but it
was **not** the cause of F1: after fixing it alone the logo still played backwards, which is how F1
was isolated.

L1 is G1 in the second libm file, unreachable by default because native-math takes precedence in
`hostrt_fast_direct` (`runtime/src/hostrt/hostrt_fast.cpp:291` before the libm switch at :311) and
in the native-entry table (:360). It bites only with `WWHD_DECOMP_FAST_NATIVE_MATH=0` on a non-USA
region — exactly the configuration someone would pick to bisect a math problem.

### 1b. Registers forwarded by residue, dropped by native entry (F1, F2)

PPC compilers frequently tail-call through a thin wrapper without touching a register that the
final callee needs: the value simply stays in the Cpu register across the tail jump. Two instances
matter here:

- **F1 (float):** `playAnimationEntry(this, rate)` stores `mRate = rate`, then tail-calls the
  animator's `startPlayback` with f1 = rate (recompiled original, `code_hot_008.c` around
  `0200361C`: `f1 = f1_0` at the tail). The decompiled header modelled the intermediate
  `hdUiFrameController::play()` as taking no rate and calling `(this, loop)` only — the rate
  argument was lost in modelling (corroboration: `mRate` is written in three places and read
  nowhere in the whole decompilation). `startPlayback` reads its speed from f1, so with the rate
  gone it read whatever f1 held: −1.0 in the fast build's codegen, which is exactly the
  “start at the end frame, count down” branch (`AnimationPlayback.cpp`: `if (!(speed < 0)) frame = 0;
  else frame = duration()`), producing the 0.996→0.004 logo alpha over ~125 frames.
- **F2 (int):** `mDoGph_displayControlOne(time)` tail-calls EU `02729590` with r4 = time. That
  function's decompiled name is `hdFaderMgr_c::isDone` (a guess from its vtable slot name
  `mIsDone` at +0x1C — the slot actually holds `JUTFader::startFadeOut`), and its body is
  `return tail_ptr(task->mpVtable->mIsDone.get(), task);` — one argument. The original
  (`code_053.c f_02728CD4_orig`) loads the slot into ctr and jumps with r3 = task and **r4
  untouched**; `startFadeOut` then stores r4 into `mFadeTime`. Its only caller in the whole game
  is `displayControlOne` (verified in the recompiled call graph), so the function exists solely to
  forward that r4. With the forward dropped, `mFadeTime` became the residue value 0 and every
  fade-out completed in one frame. The sibling path through `hdFaderMgr_c::start(direction, delay)`
  forwards both registers explicitly in the decompiled body, which is why fade-**ins** (26-frame
  ramps) were always correct and fade-**outs** cut.

Why decl_lint missed both: its live-in analysis asks which registers the function's **own body**
reads. `isDone`'s body reads only r3 (r4 is forwarded, never read), so its live-in mask is `8`
(r3) and it is `exact:1r0f`. `playAnimationEntry`'s signature is correct (1r1f); the drop is one
inline level deeper, in a header method with no guest address of its own, which the call-site
audit classifies as “hdr — no caller to classify it by” and tolerates. The delegate-invoke rule
already in `native_rules.py` is the same shape found earlier by crash (`Delegate::invoke` forwards
r4=record to its target; decl reads r3): the established port-side mitigation is to keep such
wrappers guest-entered so the Cpu register round-trip preserves the residue.

## 2. Why the recompiled and plain builds never saw any of this

- **G1/L1:** in plain builds libm calls reach the recompiled originals, which load constants from
  EU guest memory with EU addresses baked in by the recompiler. The ports exist only in fast mode.
- **G2:** on USA canonical = build, so the keying bug is invisible; plain EU has no hooked-bodies
  native entries to misclassify (0 `runtime hook` rows by design).
- **G3:** desktop window bases are multiples of 2³², so the bad subtraction wrapped harmlessly
  there; only Switch/Eden ASLR bases expose it.
- **F1/F2:** the guest round trip preserves residues. In plain builds the caller is recompiled
  code that sets the Cpu register (f1, r4) before the tail jump, and the decompiled callee is
  entered through its guest entry with the same Cpu — ArgPack overwrites only the registers it is
  given, so the forwarded register survives by accident of the entry path. In fast mode the caller
  is decompiled host code: the value lives in a host local, never enters the Cpu, and the native
  entry (or a shape-mismatched `ptr_ic` guest fallback) sees whatever the thread Cpu happened to
  hold. That residue depends on unrelated host codegen, which is why the earlier bisect over
  hooked-body exclusions churned without converging: excluding bodies changed the residue, not the
  cause. It also explains why the same build could show −1.0 (logo) and 0 (fade duration):
  different residue, same mechanism.

## 3. Evidence for the fixes

- **F1:** instrumented trace showed animator `speed=-1.0000 frame=85→down, PlayType=Once` while the
  game's own start call passes +1.0 (`titleLogoStartAnimation(..., 1.0f)`). After the rate-forward
  fix the logo fades in and holds in Eden (user-verified on the title screen).
- **F2:** Eden `WWHD_INTERP_FADER_TRACE=3000` on the HD fader task object
  (`*101F86B4+0x440`, words state/duration+counter/colour; 2=FadeIn, 3=FadeOut):
  before — title exit at step 675: `+00:1->3 +04:001A001A->00000000`, child sets alpha `FF->00`
  and state→WaitOut in the same step. After (log `wwhd_2026-12-11_14-41-06.log`): boot fade-out
  steps 74–99 and title exit steps 657–682 both start with `+04:…->001A0000` (time 26, timer 0)
  and ramp alpha 09,13,…,F5 over 25 steps; fade-ins at steps 147–172 and 703–728 ramp down to 00.
  The `FF` writes in “before” lines are the game's own between-passes alpha store that child 13
  overwrites from the counter (see `interp_fade.h`), present in plain builds too. An NM-off run
  (`wwhd_2026-12-11_15-06-42.log`, exercising the L1 libm port) shows the same correct fades.
- **G1:** image comparison (USA vs EU at `0x1018A848/A84C/A850/A854`): EU-at-same-address values are
  neighbours of the intended constants; EU-at-+16 matches USA exactly (0.0, 0.25, 0.000244140625,
  π/4). `cos(0)≠1` style check-mode mismatches disappeared with the shift.
- **G2:** EU `native.txt` runtime-hook rows 48 → 274 after the `baddr` fix; `02729590`-class rows
  flip from `callee=native` to `delegate-invoke`/`runtime hook` guest entries as appropriate
  (F2's row after its own fix: `02729590 callee=guest … delegate-invoke,(place) decl=exact:1r0f:1`,
  and `GABI_NE_0x02729590(F)` is correctly empty in the generated native header).
- **L1:** `hostrt_libm.cpp` loads at canonical `0x1018A848/A84C` read 4.98e-07/−0.00031 on EU from
  the values above; both loads now add `WWHD_NMATH_DATA_SHIFT` (verified `=16` in both compile
  lines in `build.ninja`), and the NM-off Eden run boots through title→file select with correct
  fades.

## 4. Project audit for siblings

Three audit families were run over the whole tree. Scripts are under `build/analysis/`
(gitignored); methods are described here in enough detail to reproduce them.

### 4a. Dropped/inherited registers (F-class)

**Header-inline methods (`audit3.py`).** All 492 unique decompiled header method names whose bodies
call through a vtable (`call_ptr`/`tail_ptr`), 482 of them with no float parameter in any
definition found. For each, glued callers were
found and their originals checked for float registers stored at indirect jumps. Exactly two
candidates: `play` and `playAlternate` — the F1 pair, already fixed port-side via gabifix (the
audit parses the submodule's original headers, so they still flag). No other header-inline float
drop found. (Int-residue drops in header methods were not exhaustively checked — see blind spots.)

**Thin tail wrappers (`audit3.py`).** 867 decompiled functions whose body is ≤5 statements ending
in a `tail_ptr`/`call_ptr`/`lcall`. For each: caller registers stored at calls to the wrapper
(recompiled call graph) vs the wrapper's signature, then the resolved slot target's live-in set.
Two flags:
- `hdFaderMgr_c::isDone` — F2, fixed (guest-entered).
- `TAdaptor_object_::adaptor_data_` (EU `02842A5C`) — **cleared by value analysis.** Its callers
  (`adaptor_do_data`, signature `(this, object, id, idSize, data, size)`) store r3–r8 at the tail;
  the wrapper signature is the 5 registers after `this`. The excess r8 is the caller's `size`,
  which the wrapper also receives as its own r7 — a duplicate, not a distinct dropped argument.
  At the wrapper's own tail to `setData`, the original stores r7 = size again alongside r6 = size,
  so even a hypothetical 5th `setData` argument would receive the same value it already gets.
  (`queryNativeGraphicsDevice` flagged in an earlier noisy pass and cleared: its original ignores
  entry r3 entirely and loads the device pointer from a global.)

**Float under-pass scan (`inherited_scan.py` v1).** Original ijump float stores vs decompiled
passed floats: 10 candidates, all false positives — the `J2DPane::calcMtx` family and
`MyPicture::drawSelf` pass their x/y floats as locals/casts the classifier missed; `VolumeRamp`,
`JAISound::setPitch` and `composite_raw` pass float parameters/locals. A second scan
(`inherited_scan2.py`, direct-target matching) found 0 under-passes; its caller-excess report
(6071) is dominated by callee-ignored extras and live-register saves in recompiled call blocks,
and its signature counting is weaker than decl_lint's AST analysis — recorded here as a negative
result with known noise, not as evidence of absence.

**decl_lint's own sets (the authoritative pass).** Hand-off table for this build: 38,655 exact,
173 guest. Guest reasons: 54 “indirect calls may read entry registers it does not pass”
(held/residue class, e.g. OpMgr_*), 36 variadic, ~35 raw Cpu-register reads, and 40 under-declared
definitions (original reads more than the signature takes). Disposition verified against
`native.txt`: all 40 under-declared are `decl=-` (no native entry exported; calls keep the guest
register round trip — that is the designed mitigation), as are 107 of the 173 guests whose
`callee=` label still reads `native` (the label tracks entry reasons, decl=- tracks entry
existence; the other 66 are guest-entered). The two fixed bugs are precisely the gaps in this
net: `isDone` was classified **exact** (live-in misses residue forwarding across a tail ijump to
an unresolved vtable slot), and `play()` has no address for the audit to attach to.

**Blind spots that remain.**
- Residue forwarding through tail jumps whose slot target decl_lint cannot resolve (the isDone
  shape) — only wrappers with a detectable caller-excess show up; a wrapper whose callers pass
  exactly its signature registers but whose tail target reads one more (set by the wrapper's
  caller in a register the wrapper's own caller also forwards…) needs the interprocedural
  version of the thin-wrapper check with real vtable resolution.
- Int-residue drops inside header-inline methods (the float half was audited; the int half was
  only covered for cpp bodies).
- `adaptor_data_` is cleared, but by manual value analysis of one call chain; other JStudio
  adaptor forwarders (`adaptor_ENABLE_` and siblings call `getFlags`/`setFlags`/`setData` slots
  with explicit args in both versions — checked by eye, no drops spotted) deserve the same
  treatment if JStudio adaptor behaviour ever misbehaves in fast mode.

### 4b. Canonical-vs-EU keying and addresses (G-class)

**gen.py output files.** `decomp_hooks.txt` is canonical by design (its consumer `recomp.py` works
in canonical entry names; the header comment in the file says so). `excluded.txt` is also canonical
but is diagnostic-only (only `test_gen.py` reads it). `functions.tsv`, `frame_exact.txt`,
`guest_hooked.txt` and now `hooked.txt` are build-addressed, and their readers
(`native_rules.py`, `site_lr.py`, the runtime slot table) compare against build addresses —
consistent. `hooked.txt` was the only production file keyed the wrong way.

**EU rewrite of glued sources (`audit3.py`).** Every `object_at<…>(addr)` (matched by variable
name) and every `sinit_header_statics_rodata(…)` argument in every glued EU file was compared
against `builds.py data_steps()` expectation from the canonical source: **0 mismatches.** This
clears the earlier report that `m_Do_graphic`'s `__sinit` math-table address was off by one
element: the `object_at` bases are correctly EU-rewritten and the `[1]`/`+0xc`/`+0x18` index
arithmetic is identical in canonical and EU bodies.

**Runtime raw literals (`audit4_rawlit.py`).** 107 direct `0x10xxxxxx` literals not innermost-
`GD()`/`GI()`, classified: the majority are `constexpr`/enum **definitions** whose uses go through `GD()`
(spot-checked in cheapib/interp — a use-without-`GD()` scan over the defined constants found no
real hits; its 381 raw hits are English-word collisions with `Zero`/`One` constants and mods'
own `GD`/`GC` definitions); the native-math literals (shifted inside `k32`/`k64`); guest-window
bounds (`0x10800000`, and one unshifted `0x10500000` range end in `interp.cpp` next to a shifted
`GD(0x10100000)` — a range check only, low risk); a scanning loop over `0x10100000..0x10200000`
in `interp_fx.cpp` (range is segment-aligned on both regions, contents shifted within it); and
false positives (RGBA/hash/mask constants). The one real hit was L1.

**Native-math range.** The configure-time query asserts one shift over sampled points spanning
`0x1018A5C0..0x1018A990` and fails the build otherwise. The libm port's two constants
(`0x1018A848/A84C`) lie inside that range.

### 4c. Hook-bypass class

Beyond G2's keying fix, the other lists that keep functions guest-entered were checked for keying:
`guest_hooked.txt` (build ✓), `frame_exact.txt` (build ✓, reader `site_lr.py` build ✓), and the
name-based delegate-invoke rule in `native_rules.py` (region-independent ✓, now also covering
`isDone`). EU fast `native.txt`: 274 runtime-hook rows (USA stale build: 276; plain EU: 0 by
design, no hooked bodies).

## 5. Recommendations

1. **Upstream (needs owner approval, submodule):** teach decl_lint the two blind spots — live-in
   through tail ijumps whose vtable slot resolves (isDone shape), and caller-classification of
   header-inline `call_ptr` sites by their callers (play shape). Until then, each new instance
   needs a port-side rule with caller/callee evidence, following the delegate-invoke/isDone
   pattern (name match + comment citing the forwarding register and the slot target).
2. **Regression coverage:** the fader trace is a cheap, screenshot-free check — boot fade-out and
   title exit must start with `fadeTime=26` and ramp alpha (steps in §3). Add it to the Eden smoke
   alongside the existing frame checks. For math, run the difftest harnesses
   (`nativemath.cpp`, `libmport.cpp`) against an EU image as well as USA; NM `check` mode on EU
   would have caught G1 immediately and does not cover the L1 port (NM precedence), so L1 needs
   its difftest run with NM off.
3. **USA fast** still needs a rebuild with all of the above (the name-based `isDone` rule and the
   libm shift query are region-generic; the USA build on disk predates the ea()/NM fixes).
   Console verification of the fades (user-judged, live) is still pending.
4. When adding port-side name rules or canonical-address constants, add the caller-side evidence
   (who passes the register, who reads it, resolved slot target) to the comment — that evidence
   is the only thing distinguishing the next isDone from a harmless excess like adaptor_data_'s.

## 6. Evidence index

- Fader traces: broken `wwhd_2026-12-11_14-04-30.log` (step 675 instant cut); fixed
  `wwhd_2026-12-11_14-41-06.log` (boot steps 74–99, title steps 657–682 ramps); NM-off smoke
  `wwhd_2026-12-11_15-06-42.log`. Under `%APPDATA%\eden\sdmc\switch\wwhd\logs\`.
- Recompiled originals: `build/gen-decomp-eu-fastmin/code_053.c` (`f_02728CD4_orig` isDone tail),
  `code_043.c` (`f_025F05E8_orig` displayControlOne, `f_025F05D0_orig` displayControl),
  `code_hot_008.c` (`playAnimationEntry` f1 forward), `code_060.c` (`adaptor_data_` tail,
  `queryNativeGraphicsDevice` tail).
- Decompiled bodies: `hd/hd_fader_mgr.cpp` (`start`, `isDone`, `calc`),
  `JSystem/JUtility/JUTFader.cpp` (control/startFadeIn/startFadeOut, states 0–3),
  `m_Do/m_Do_graphic.cpp` (displayControl/displayControlOne), `hd/hd_ui_020032F4.h` (play),
  `JSystem/JStudio/JStudio_JStage/object.cpp` (adaptor_data_).
- Image values: `build/switch-decomp-eu-fast/decomp/verify/image.bin` +
  `image_canon.bin` at `0x1018A848..0x1018A85C` (§3).
- Tables: `build/switch-decomp-eu-fast/decomp/native.txt` (rows `02729574`, `02729590`),
  `decomp/native/789.h` (`GABI_NE_0x02729590(F)` empty), `decomp/decl/handoff.tsv`,
  `decomp/decl/decl_lint.log` (40 under-declared), `decomp/decl/work/livein.tsv`
  (`02728CD4` mask `8`).
- Fixes: `tools/decomp_build/gen.py` (gabifix ea() wrap + play signatures, `--anim-rate-fix`,
  hooked.txt `baddr`), `tools/decomp_build/native_rules.py` (delegate-invoke rule incl. isDone),
  `cmake/Decomp.cmake` (NM/libm data-shift query + defines for both files),
  `runtime/src/hostrt/hostrt_native_math.cpp` (`k32`/`k64` shift),
  `runtime/src/hostrt/hostrt_libm.cpp` (sqrtf loads shifted).
