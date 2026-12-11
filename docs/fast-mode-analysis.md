# Fast mode on Switch: why the EU fast decomp build renders garbled

Analysis of the "EU fast mode reaches the title screen but draws a garbled picture" bug, and of the
claim that fast mode rendered correctly earlier in the session and was broken by the crash fixes.

**Method.** Read-only: repository sources, committed docs, this session's build logs, the delivered
Screenshots, the console session logs copied into `build/console-logs/`, and Eden's session logs under
`%APPDATA%\eden\sdmc\switch\wwhd\logs` (10 sessions kept). No build was run, Eden was not launched, no
console was touched. Two throwaway audit scripts were written under `build/analysis/` (gitignored) to
re-derive the passthrough candidate list from files already in the tree; nothing else in the repository
was modified. Ghidra was not needed: the EU game image the rules were computed from
(`build/switch-decomp-eu-fast/decomp/verify/image.bin`) plus `native_rules.scan_code` gives the same
register-level facts (which `bl`/`b` each original makes, which stack slot it reads) in seconds, and the
declaration table already carries each function's live-in register set.

---

## 0. TL;DR

1. **The user's hypothesis is refuted by the artifacts.** There is no artifact of a fast build that
   rendered the title screen correctly *before* this session's fixes, and there *is* an artifact of a
   fast build that renders it correctly *after* all of them: **fast-minimal / fast-minimal+HCALL/PTR_IC
   reach the title screen with correct graphics** (`build/console-logs/eufastmin-eden-window.png`,
   `eufastmin2-eden-printwindow.png`), built *after* the `ea()` wrap fix, the EU address overrides and
   the `delegate-invoke` rule. Whatever renders garbled is therefore one of the fast **extras that
   fast-minimal turns off**, not a regression from the fixes.
2. Before this session, fast mode was only ever *measured* in Eden on the **load screen** (22.7 fps,
   `docs/no-recomp-build-plan.md`), i.e. in a scene of ~19–20 draws. The title screen was never reached
   by a fast build before the fixes: on console the fast builds at 18:43 and 19:10 both **crashed with
   19 draws on screen, i.e. in the load screen** (`build/console-logs/wwhd_2026-12-10_18-43-14.log`,
   `…19-10-39.log`).
3. The garbled picture is not a global collapse: geometry, lighting and the boat's shading are right,
   but **every 2D pane is missing and the 3D geometry is untextured**. That is the signature of broken
   render *state/arguments* in the draw path — the decompiled units that build the 2D layout draws and
   the material/texture state — not of game logic or of the renderer.
4. Ranked most probable cause: a **native entry that loses argument registers the original body
   forwards by inheritance** (the same class as the `drawShadowCascade` crash), reached through
   **`WWHD_DECOMP_FAST_PTR_SUB`** (virtual/pointer calls whose shape is a prefix of the call's shape).
   The delegate rule fixed 58–62 named functions of that class; the audit below lists 75 more
   candidates, several of them in the 2D draw path (`J2DPicture::drawSelf` → `drawFullSet`,
   `LayoutDrawContext::uniformLocation`, `TextPane::setTextCount`, `LayoutPicture::reserveTextureCoordinates`).
5. Everything below is testable **without rebuilding**, on the NRO that already garbles
   (`build/switch-decomp-eu-fast/wwhd.nro`, built 19:18): `WWHD_DECOMP_FAST_PTR_SUB=0`,
   `WWHD_DECOMP_FAST_LOCAL=0`, `…_STR=0`, `…_A3_FN=0`, `…_MUTEX=0`, `…_HOSTRT_DIRECT=0`,
   `WWHD_DECOMP_NATIVE=0`, and `WWHD_DECOMP_NATIVE_EXCLUDE=<addr>` to exclude single functions.
   Section 7 is the ordered plan.

---

## 1. Evidence timeline

All times are the local times in the file names of this session (2026-12-10). "slots" is the runtime's
own count of decompiled function slots (`kNumSlots`, decomp.cpp:994): **38814 = EU fast with hooked
bodies** (274 runtime-hooked functions listed too), **38540 = EU plain / EU fast without hooked
bodies**. That number is the reliable way to tell which NRO a log belongs to; the `build …` stamp in
`[session]` is a compiler `__TIME__` and is frozen by ccache, so it is *not* usable.

| # | when | what was observed | artifact | verdict |
|---|---|---|---|---|
| 1 | 09.12–10.12 (commits 8225fd11, bbbeddc5) | USA hybrid fast "builds and runs in Eden"; **load-scene** fps recomp 28.9 / fast 22.7 / plain 18.6. No title-screen claim, no visual claim, no perf JSON kept | `docs/no-recomp-build-plan.md:530-534` (`build/perf/` holds only `euplain_20261210_173705.*`) | **supported only as a load-scene fps number**; "graphics were OK" is an inference, not an observation |
| 2 | 08:33 (commit 732e49c3, docs/decomp-build.md:57-60, 97-100) | "Fast mode on Switch (both regions) currently hangs in the load screen (`hdPartsLayout_c::prepare` type loop)"; "fast remains opt-in and **works up to the load screen**" | docs + commit | **supported**: fast had never passed the load screen on Switch |
| 3 | 16:11/16:34 (commits 9ccb159d, 5b247f57) | `ea()` wrap fix (gen.py:283-296), EU putPlayerName override (gen.py:694-701) | working tree = commits | **supported** (code present) |
| 4 | 18:43 console | EU fast, **38814 slots / 1010 units**, "fast Local form: on", 18 crash lines, last hitch "frame 131 … **19 draws**" | `build/console-logs/wwhd_2026-12-10_18-43-14.log` | **supported**: fast crashed **in the load screen** on hardware |
| 5 | 19:10 console | EU fast, 38814 slots, native entries 37771, register-exact 38044 (**54 fewer than #4**) → the `Delegate::invoke` rule is in this build; 18 crash lines, "frame 140 … **19 draws**" | `build/console-logs/wwhd_2026-12-10_19-10-39.log` | **supported**: second fast hardware crash, still in the load screen (this is the `drawBefore` one) |
| 6 | 19:18 build, 19:31 console shot | third fast build: native entries 37767, register-exact 38040 (**4 fewer than #5** → `::drawBefore` / `invokeCallback` added); screenshot: **boat only, untextured, flat blue background, no 2D at all** | `build/switch-decomp-eu-fast/wwhd.nro`; `build/console-logs/eufast-title.png` | **screenshot supported**; *no console log of that run was kept*, so its feature list is inferred from the binary/build |
| 7 | 19:43 Eden | same NRO (38814 slots, "fast Local form: on", per-site strings, bare leaves, bare entry leaves, lazy accessors, stack-arg calls native, 18 hostrt roots, 398 HLE stubs, 3 mutex stubs, 28 libm, 37767 ptr entries) reaches the **title**: tail of the session "792 draws", 24.0 fps; screenshot identical to the console one | `%APPDATA%\eden\…\logs\wwhd_2026-12-10_19-43-03.log` = `build/console-logs/eufast-eden.log`; `eufast-eden-title.png` | **supported**: fast reaches the title in Eden and renders garbled |
| 8 | 19:44 Eden | same NRO + `[dev] WWHD_NATIVE_LOCALS=1` → log says "fast Local form: **off**", ~790 draws, **black screen** with music | `wwhd_2026-12-10_19-44-56.log` | **supported**; shows `WWHD_NATIVE_LOCALS=1` is not a usable bisect axis under fast |
| 9 | 19:47 Eden | same NRO + `[dev] WWHD_DECOMP_FAST_LEAF=0`; draws ramp 796→1189; session ends at frame 360 ("kill DSP channel") | `wwhd_2026-12-10_19-47-00.log` | **inconclusive** (no screenshot; session ended early) |
| 10 | 19:48 Eden | **EU plain** (38540 slots / 996 units, "0 register-exact") → correct title (sky, sea, island, logo, "Press Any Button", ©) | `wwhd_2026-12-10_19-48-36.log`, `euplain-eden-title2.png` | **supported**: plain renders correctly (also proves the renderer, assets and the EU keying are fine) |
| 11 | 19:41 `hybrid-eu-l1` | script passes `-WWHD_DECOMP_TP_CACHE=ON` (**single dash**), so cmake never set those options; build failed in the recompiled `gen-decomp-eu/code_*.c` | `build/hybrid-eu-l1-build.log:4,60-73` | **supported**: that build is not a level-1 build; do not use it as evidence about level-1 |
| 12 | 21:55 Eden | **EU fast-minimal** (level-1 only; 38540 slots, 37834 register-exact, 37766 ptr entries, no Local/string/leaf/accessor/stackarg/hostrt lines) → **correct title** | `hybrid-eu-fastmin-build.log`, `wwhd_2026-12-10_22-02-11.log` (7343 draws), `eufastmin-eden-window.png` | **supported**: a fast build *with all the fixes* renders correctly |
| 13 | 22:48 Eden | **fast-minimal + HCALL/PTR_IC/PTR_FRONT/CALL_FRONT** (NRO 22:48:39) → **correct title** | `hybrid-eu-fastmin2-build.log`, `wwhd_2026-12-10_22-48-59.log`, `eufastmin2-eden-printwindow.png` | **supported** |
| 14 | 22:52+ | `hybrid_eu_fastmin3_build.ps1` started: adds LEAF, LEAF_BARE, BARE_ENTRY, THUNK_INL, PASS_TS, NOCHECK, NX_LEAN, AF_INLINE, COLD_FALLBACK into the **same** build dir. At analysis time `build/hybrid-eu-fastmin3-build.log` is 0 bytes and `build/switch-decomp-eu-fastmin/wwhd.nro` is still the 22:48 fastmin2 link | `build/switch-decomp-eu-fastmin/CMakeCache.txt` (leaf family ON) vs NRO mtime | **unverifiable**: result unknown; **check the NRO mtime against the log before trusting a trial** |

Cross-checks I ran on the logs:

- `build/switch-decomp-eu-fast/decomp/region.txt` = `EU`, `build/gen-decomp-eu-fast/report.txt` =
  `build: EU (title 0005000010143600)`, `decomp build: 38477 functions decompiled, 75 kept` → the
  38814-slot fast binaries are genuinely EU, not a USA image mis-wired. (EU plain/fastmin report 38475 /
  65 kept; the 10 extra "kept" are functions with an instruction hook that hooked bodies now enter.)
- `build/switch-decomp-eu-fast/decomp/hooked.txt` has **274** entries (the hooked-bodies set) and
  `excluded.txt` 46 lines vs fastmin's 320 (the 274 hooks are no longer excluded) — this is exactly the
  38814 vs 38540 slots difference.
- The delegate rule is in the 19:18 full-fast build (`native.txt`, mtime 19:14, 58 `delegate-invoke`
  rows), in a slightly smaller form than today's working-tree rule (62 rows after the 19:42 edit). Every
  build configured after 19:42 (fastmin, fastmin2, and the 22:52 fastmin3 configure) used the current
  rule. So the correct-rendering fastmin/fastmin2 builds contain the rule (and more of it than the
  garbled build) — the rule cannot be what broke rendering.

---

## 2. Verdict on the user's hypothesis

> "earlier in this session a fast build ran in Eden with OK performance and graphics; it crashed on
> console; fixes were made; afterwards graphics are broken on both console and Eden."

Piece by piece:

| claim | evidence | verdict |
|---|---|---|
| "a fast build ran in Eden with OK performance" | `docs/no-recomp-build-plan.md:530-534`: fast 22.7 fps **on the load scene** | **supported** (performance only) |
| "…and OK graphics" | no screenshot, no title-screen run, no visual comparison in any artifact; the *only* pre-fix fast screenshots are the two load-screen crashes (19 draws) | **refuted / unverifiable** |
| "it crashed on console" | the console crashes at 18:43 and 19:10 are **fast** builds and they crashed in the **load screen** (19 draws) — not at the title and not after a working run | **supported with a correction**: fast never got past the load screen on hardware before the fixes |
| "fixes were made" | `Delegate::invoke` rule (native entries 38098→38044), then `::drawBefore`/`invokeCallback` (→38040); the earlier `ea()` and EU-address fixes | **supported** |
| "afterwards graphics are broken on both console and Eden" | 19:31 console + 19:43 Eden screenshots of the 19:18 build: garbled, identically | **supported** (it is true that *that* fast build garbles) |
| implied causal link "the fixes broke rendering" | every fix is also present in the builds that render **correctly** (fastmin 21:55, fastmin2 22:48) | **refuted** |

**Conclusion.** What changed is not "fast mode was good and got broken"; it is "**fast mode first got past
the load screen in this session**, and the picture it produces at the title screen is corrupt". The
corruption is caused by one or more of the fast extras that fast-minimal disables (or by the interaction
of one of them with the newly reachable code), and it has most likely been latent in fast mode all
along — invisible because nobody had looked at a fast title screen before (the load screen, where fast
was measured, has ~19 draws and no 2D).

---

## 3. The crash fixes, separated from the rendering corruption

These are in the working tree / already committed; they are about **crashes**, and each is present in a
build that renders correctly, so none of them can be the corruption's cause.

| fix | where | why it cannot explain the garble |
|---|---|---|
| `ea()` accepts a 2^32 wrap either side of the guest window | `tools/decomp_build/gen.py:283-296` (gabifix patch of `decomp/tools/verify/include/gabi.h`) | present in fastmin/fastmin2, which render correctly; see §5.4 for the range analysis |
| EU `putPlayerName` glue address override | `tools/decomp_build/gen.py:694-701` (`EU_ADDR_OVERRIDES`), used by `_eu_conv` | it only rewrites one canonical→EU call target in glued sources; plain EU (which uses it) renders correctly |
| EU fast mode no longer refused | `tools/decomp_build/gen.py:1226-1232` (removed `sys.exit`), `cmake/Decomp.cmake:313-315` (removed `FATAL_ERROR`) | permission only; it changes no generated code |
| `delegate-invoke` reason: `Delegate…::invoke`, `*::drawBefore`, `*invokeCallback` are guest-entered | `tools/decomp_build/native_rules.py:818-828` | the rule can only *remove* native entries (a strictly more conservative form: `callee=guest` when any reason is present, native_rules.py:880-883). It costs speed, not correctness — and it is present in the correct builds |
| `build_switch.py`: forward `WWHD_DECOMP_TP_*`/`WWHD_DECOMP_FAST_*`/`WWHD_NATIVE_DRAW`, `CMAKE_PROGRAM_PATH`, ccache fixes | `tools/switch/build_switch.py` (working tree) | build plumbing only. Side effect worth knowing: **the full-fast build was configured *before* this forwarding existed**, so its extras come from the cmake defaults (`option(... ON)`), which is why they are all on |

One genuine caveat about the delegate rule (worth a follow-up, not a cause here): it is **name-based**.
It catches `Delegate`+`::invoke`, `::drawBefore`, `invokeCallback`, and nothing else of the same shape.
The shape is not name-specific (see §5.3).

---

## 4. What fast mode actually changes on a call, and why the render path is exposed

Entry kinds (`runtime/src/decomp/decomp.cpp:436-455`, `gabi.h` `NativeInfo`):

- **guest entry**: the runtime calls the body with the full `Cpu` register file, then the body runs the C
  call it was compiled to. Always correct, slow.
- **native entry (form N, register-exact)**: the call site calls the body directly as a C function with
  **exactly the registers the declaration names** (`decl=exact:3r0f:1` = 3 integer regs, 0 float, result
  kind 1). Cheap; correct **iff** the original body reads nothing beyond its declaration.
- **lean entry (form L)**: same, without LR/pc.

The declaration table is the whole safety argument: `native_rules.py` grants a native entry only when the
original's live-ins match the declaration. The one thing a live-in analysis cannot see is a function that
**does not read** an argument register but **forwards it** to a body it tail-calls — `lms::DelegateB::invoke`
adjusts r3 and branches, relying on the caller's r4 surviving. That is precisely the `drawShadowCascade`
crash, and the reason for the `delegate-invoke` rule.

`WWHD_DECOMP_FAST_PTR_SUB` widens the hazard: it lets a pointer/vtable call **pass more registers than
the target's entry takes** (`gabi.h:1574-1577`, whose own motivating example is a *render* call —
`executeJob`'s `tail_ptr(mExecute, job, context) → RenderDelegateEntries::dispatch(node)`), justified
by "a register-exact target reads nothing else (the decl table)". For a passthrough body that is false,
and the dropped register is inherited garbage.

### 4.1 The render path is decompiled, and natively entered

Counted in `build/switch-decomp-eu-fast/decomp/native.txt` (EU fast): `lib2_nw_lyt_1..4` (the HD 2D
layout system) 375 functions, of which 362 `callee=native caller=ok`; `lib_js_j2d` 461/437;
`lib2_agl_15` 116/115; `lib2_agl_16` 256/242; `d_drawlist` 52/48. Examples from the 2D GPU path:

```
028748A4 callee=native caller=ok (leaf) decl=exact:2r0f:0  # &LayoutDrawContext::setProjection
028748E4 callee=native caller=ok (place) decl=exact:2r0f:1 # &LayoutDrawContext::uniformLocation
028748F8 callee=native caller=ok (place) decl=exact:1r0f:0 # &LayoutDrawContext::uploadProjection
028749A4 callee=native caller=ok (place) decl=exact:2r0f:0 # &LayoutDrawContext::selectProgram
028712A0 callee=guest  caller=ok  kept,…                   # &TextLayoutWriter::drawTextMutable
```

So "the entire 2D layer is missing" is fully explainable by a single bad native entry in this set —
exactly like "the scene's materials are untextured" is explainable by one in the material/texture set.
No global renderer fault is needed.

---

## 5. Static audit results

### 5.1 The passthrough candidate list (new, mechanical)

`build/analysis/tail_audit2.py` (read-only; regenerate with
`C:\Users\maniman303\SwitchWakerHD-Build\python\python.exe -I build\analysis\tail_audit2.py`):
for every `callee=native` function, take its original's tail branch targets (`native_rules.scan_code`,
i.e. `b` into another game function, read from `decomp/verify/image.bin`), compare the target's declared
integer registers with the caller's, and drop candidates whose body writes the missing register
somewhere. Result on the EU fast build: **75 candidates, 53 of them "every missing register is never
written"** — the `Delegate::invoke` shape, untouched by the name-based rule. The render-relevant ones:

| function (callee=native today) | decl | tail target | target decl |
|---|---|---|---|
| `027F0934 &J2DPicture::drawSelf` | 2r2f | `027F052C &J2DPicture::drawFullSet` | 5r4f |
| `028748E4 &LayoutDrawContext::uniformLocation` | 2r0f | `0287E110 &ShaderProgramCache::location` | 3r0f |
| `02878218 &TextPane::setTextCount` | 4r0f | `02878110` (`TextPane`) | — |
| `02875358 &LayoutPicture::reserveTextureCoordinates` | 2r0f | `02881644` | — |
| `027515BC &sead::RenderMatrix34::setTranslation` | 2r0f | `02751598 &RenderMatrix34::setColumn` | 3r0f |
| `027BA80C &RenderTarget::clearFirst` | 4r1f | `027BA23C clearRenderTarget` | 5r1f |
| `025F0590 mDoGph_displayControl` | 2r0f | `02729574 &hdFaderMgr_c::start` | 3r0f |
| `0286FD98 &FontResource::findCharacter`, `0286FED4 &FontResource::findWidth` | 2r0f | `lookupMap` / `widthInRange` | 3r0f |
| `028E8CE8/CF4/DD8/DE8/DF8/E08 lib_gfd GFD*` | 1–2r0f | `GFDGetBlockCount/Size`, `GFDRelocate` | 2–4r0f |

Caveat, stated honestly: this is a *necessary* condition, not proof — a body may write the register with
an instruction form my crude "destination field" scan misses, and some of these may be genuine thunks
whose extra arguments the decompilation reproduces correctly in its source. The list is a hypothesis
generator with a **free test per entry** (`WWHD_DECOMP_NATIVE_EXCLUDE=<addr>`, no rebuild). Note that
`J2DPicture::drawSelf → drawFullSet` and the `nw::lyt` layout wrappers line up with the observation
"all 2D panes missing".

### 5.2 `ea()`'s widened range: analysis

Patched form (gen.py:296): accept `d = p - PPC_MEM_BASE` in `[-2^32, 2^32 + 0x100100000)` and return
`(u32)d`, else truncate the host pointer.

- On **Switch** `PPC_MEM_BASE` is a start-up placement of a 4 GiB window in Horizon's code-memory region
  (`runtime/src/platform/core_switch.cpp:144-215`, `ppc.h:14-40`); on **Eden** the same code falls back
  to `virtmemFindAslr` (general ASLR, not 4 GiB-aligned) — the reason for the original `ea()` bug.
  The accepted band is therefore `[base-4 GiB, base+8.3 GiB)`.
- A host pointer that is *not* guest-derived gets a plausible-looking guest address if it happens to lie
  in that band. On Eden, host allocations are at x86-64 user addresses (`0x7f…`, e.g. the log's
  `cache operation … at 0x7dc1656000`), far outside; on Switch, code lives around `0x80ff9000` (2 GiB)
  and the window is placed separately, so the band is mostly a hole. Both platforms: misclassification
  is unlikely and, more decisively, **the same code renders correctly in fastmin/fastmin2**.
- Verdict: **not the cause** of the garble; the range is still worth narrowing later (e.g. only accept a
  wrap when the untruncated `(u32)` result is itself inside the window and the pointer is not a host
  heap/stack address), but that is hygiene, not this bug.

### 5.3 `delegate-invoke`: coverage

`native.txt` shows the rule applied to 58 rows in the garbled build (the current working-tree rule
matches 62 — the edit at 19:42, after that build, added 4 more; a rebuilt fast build therefore has two
more functions guest-entered than the garbled one): every `sead::…::Delegate::invoke`,
`lms::delegates::…::Delegate[A-E]::invoke`, `DelegateThread::invoke`, `TransitionDelegate::invoke`,
`pa::dPa_waveEcallBack::drawBefore`, `pa::dPa_trackEcallBack::drawBefore`. The rule is *safe by
construction* (it only forces the guest form) and cannot explain a rendering regression. Its weakness is
coverage (§5.1).

### 5.4 `WWHD_DECOMP_FAST_A3_FN` is a no-op in this build

`build/hybrid-eu-fast-build.log:18`:
`-- decomp: native-call rules (--a3-fn): A3 by function in 0 sources (0 functions no longer A3), by source in 250`.
So A3_FN made no decision different from the whole-source rule: it can be dropped from the suspicion list
(and it is one of the cheapest runtime switches to confirm).

### 5.5 Features without a runtime switch (must be rebuilt to test)

`WWHD_DECOMP_FAST_HOOKED`, `_STACKARG`, `_ACCESSOR` (and the whole leaf family's *bare* forms
`LEAF_BARE`/`BARE_ENTRY`, which gabi.h:2473-2513 documents as having "no run-time switch";
`WWHD_DECOMP_FAST_LEAF=0` and `_NOCHECK=0` do not reach them). Everything else can be turned off with an
environment variable (decomp.cpp:1023-1215): `WWHD_DECOMP_FAST_LOCAL=0`, `…_STR=0`, `…_A3_FN=0`,
`…_PTR_SUB=0`, `…_MUTEX=0`, `…_HOSTRT_DIRECT=0`, `…_HLE=0`, `…_NX=0`, `…_CALL=0`, `…_LEAF=0`,
`…_NOCHECK=0`, `…_PTR_FRONT=0`, `…_CALL_FRONT=0`, plus the pre-existing bisect knobs
`WWHD_DECOMP_NATIVE=0`, `WWHD_DECOMP_LEAN=0`, `WWHD_DECOMP_NATIVE_EXACT=0`,
`WWHD_DECOMP_NATIVE_FUNCS=`, `WWHD_DECOMP_NATIVE_EXCLUDE=`, `WWHD_DECOMP_EXCLUDE=unit,…`,
`WWHD_DECOMP=all|none|unit,…`.

### 5.6 Where the remaining error can hide in the "code form" features

- **`FAST_LOCAL`** (`gabi.h:2152-2185`, `local_fast_place`): value-for-value the general placement minus
  `gmem_stack_fresh`, which the port defines as a plain `memset` (`runtime/src/decomp/decomp.cpp:88`).
  Low risk. Only side effect to know: the dtor restores r1 through a captured `Cpu*`.
- **`FAST_STR`** (`gabi.h:879-951`): the per-site cache keys on `current_function()`; a wrong `cur`
  makes `guest_str_scan` fall back to another registration of the **same text** (only the address
  changes) — harmless, and ambiguity traps loudly. Low risk, but it is runtime-switchable and free to
  rule out.
- **Leaf family** (`gabi.h:2466-2513`): `BareScope`/`BareActivation` deliberately keep **nothing** —
  no `t.depth++`, no `t.current`. That is safe only while the body truly uses no call state. The
  `--bare-entry` precondition ("no line of the leaf's unit, its headers included, calls it by name") is
  checked **within the unit**; a call by *address* from another unit (address table, `gabi::call`, a
  pointer captured elsewhere) is not visible to that check. This is the one *form* feature whose
  invariant the analysis cannot fully prove — and it is in the fastmin3 build that is being linked now.

---

## 6. Ranked root-cause hypotheses

Ranked by (a) how well the mechanism explains *this* picture — 3D geometry + lighting, **no textures**,
**no 2D panes at all**, part of the scene absent — and (b) how cheaply it can be confirmed. Every
hypothesis is consistent with "plain and fast-minimal are correct".

### H1 — A passthrough body in the 2D/material draw path reaches a native/pointer entry and loses an argument register (mechanism enabled by `PTR_SUB`) — *most probable*

- **Mechanism.** A function whose original tail-branches into a body needing more registers than its own
  declaration names is entered natively (direct call, `call_ptr`/vtable, `hcall`); the callee gets
  garbage where the inherited register should be. `PTR_SUB` is what lets a *pointer* call with more
  registers than the entry takes through at all. Result: correct geometry, garbage material/texture
  state and garbage 2D layout uniforms — i.e. the screenshot.
- **Evidence.** §5.1 candidate list (`J2DPicture::drawSelf`, `LayoutDrawContext::uniformLocation`,
  `TextPane::setTextCount`, `RenderMatrix34::setTranslation`, `RenderTarget::clearFirst`, …); the class
  is proven live by the two crashes this session (19:10 vs 19:18 builds differ by exactly the 4
  `::drawBefore`/`invokeCallback` entries); `PTR_SUB` is **ON** in the garbled build
  (`CMakeCache.txt`), **OFF** in both correct builds (`hybrid_eu_fastmin_build.ps1`,
  `build/switch-decomp-eu-fastmin/CMakeCache.txt`); `gabi.h:1574-1577` states the exact assumption that
  the decl table's exactness holds.
- **Would falsify it.** `WWHD_DECOMP_FAST_PTR_SUB=0` on the garbled NRO does not change the picture;
  and excluding the candidate addresses (`WWHD_DECOMP_NATIVE_EXCLUDE=027F0934,028748E4,02878218,…`)
  does not either.
- **Port-side fix.** (1) Make the rule shape-based instead of name-based in
  `tools/decomp_build/native_rules.py` (the delegate block at :818-828): for each function with
  `tails[a]` non-empty whose tail target declares more integer/float registers than `a`, and which does
  not write those registers (the check `build/analysis/tail_audit2.py` implements), append a
  `passthrough` reason — `callee=guest`, no native entry, no `PTR_SUB` exposure. (2) Default
  `WWHD_DECOMP_FAST_PTR_SUB` **OFF** for Switch in `cmake/Decomp.cmake:186-187` until the rule is in.
  (3) For a single culprit found at runtime, a permanent per-address exclusion list read by
  `native_rules.py` (a small `tools/decomp_build/passthrough_only.txt`) is the surgical version.

### H2 — `WWHD_DECOMP_FAST_HOOKED`: 274 runtime-hooked functions run decompiled bodies instead of the recompiled originals that carry the port's patches

- **Mechanism.** With hooked bodies, a function the port hooks keeps its `hook_X` guest entry, but
  `hook_X`'s "original" is the **decompiled** body (recomp.py renames the recompiled one `f_X_orig_rc`;
  decomp.cpp:424 `hooked: only behind hook_X`). The port's instruction patch inside such a function is
  then reproduced only by whatever `port_hooks.h`/`port_points` site the decompiled source calls. A
  hooked function whose patch is missing or repositioned runs different logic than in plain. Among the
  274: `daBoomerang_blur_c::draw`, `daHookshot_shape_draw`, `daHookshot_shape_drawGX2`,
  `daHo_packet_c::updateMaterial` (material!), `daPzDraw`, `mDoGph`-adjacent code, and the 60 fps
  timebase functions.
- **Evidence.** `hooked.txt` (274), `report.txt` "75 kept" vs plain "65", slots 38814 vs 38540,
  `CMakeCache.txt HOOKED=ON` (garbled) vs `OFF` (both correct builds).
- **Would falsify it.** A fast build with only `HOOKED=ON` added to fastmin2 renders correctly. Note the
  *hooked-body* entry path itself is argument-safe (`hookorig_X(Cpu*)` passes the whole register file,
  recomp.py:573), so this is a semantics-of-the-body hypothesis, not an argument-loss one.
- **Port-side fix.** Keep `WWHD_DECOMP_FAST_HOOKED=OFF` for Switch (it is the only place the port can
  choose; the bodies themselves belong upstream), or add a per-address exclusion list
  (`WWHD_DECOMP_NATIVE_EXCLUDE`-like, consumed by `gen.py --hooked-bodies`) for the hooked functions
  whose port patch has no `port_points` site.

### H3 — `WWHD_DECOMP_FAST_STACKARG`: the two stack-argument readers made native

- **Mechanism.** `gen.py` rewrites the call sites of two callees to `do_call_sa` and gives them a native
  entry that reads their **stack** arguments (gabi.h:1456, 1944-1945, 2982). One of them,
  `cM3d_InclusionCheckPosIn3PosBox2d`, is the box/containment test used for culling — a wrong result
  culls most of the scene while the title's own model still draws. The other,
  `EnvLight::setLight_palno_get`, is environment lighting (flat/wrong ambient).
- **Evidence.** In the garbled log: "fast mode: stack-argument calls native
  (cM3d_InclusionCheckPosIn3PosBox2d, EnvLight::setLight_palno_get)"; build log
  "fast mode (stackarg): 2 do_call sites as do_call_sa"; `STACKARG=ON` vs `OFF` in the two correct
  builds; no runtime switch.
- **Would falsify it.** fastmin2 + `STACKARG` renders correctly.
- **Port-side fix.** `cmake/Decomp.cmake:272` default OFF on Switch, or restrict the rewrite to call
  sites whose argument pack equals the reader's shape (the `SA_CALL` regex in gen.py).

### H4 — `WWHD_DECOMP_FAST_ACCESSOR`: the lazy accessor shortcut for `kankyo_getEnvlight`

- **Mechanism.** The native entry returns the object without running the body once a guard field is
  initialised (gabi.h:2958-2990). The guard/value pair is a pair of **addresses baked at configure
  time**, on EU rewritten by `eu_rewrite` — an EU keying mismatch would return a wrong (or stale) object
  pointer for the environment, i.e. wrong sky/sea/fog/lighting, exactly the "flat" look.
- **Evidence.** "fast mode: lazy accessors (kankyo_getEnvlight's native entry returns the object once
  initialised)" in the garbled log, absent in both correct builds; no runtime switch.
- **Would falsify it.** fastmin2 + `ACCESSOR` renders correctly.
- **Port-side fix.** Default OFF on Switch until the EU accessor keying is verified against
  `build/gen-decomp-eu-fast/` (or assert at configure time that the guard/value addresses are inside
  the build's data range).

### H5 — The leaf family (`LEAF`, `LEAF_BARE`, `BARE_ENTRY`, `THUNK_INL`, `PASS_TS`, `NOCHECK`, `NX_LEAN`, `AF_INLINE`, `COLD_FALLBACK`)

- **Mechanism.** Forms that keep no call state and, for bare leaves, *no Activation at all*
  (gabi.h:2475-2483: neither `t.depth` nor `t.current` is touched). Safe only while the body uses no
  call state and is never entered from outside its unit. `BARE_ENTRY`'s precondition is checked per
  unit only ("no line of the leaf's unit, its headers included"), so a call by address from another
  unit (address table `lcall`, `hcall`, `call_ptr`) is outside what the analysis proved.
- **Evidence.** ON in the garbled build, OFF in both correct builds; `fastmin3` (= fastmin2 + this
  family) is the build that was linking at 22:52 — **its result decides this hypothesis first**.
- **Would falsify it.** fastmin3 renders correctly → the family is cleared and the remaining 9 extras
  are the whole search space.
- **Port-side fix.** Extend the `--bare`/`--bare-entry` call-site scan in `native_rules.py:900-953` to
  every unit's sources and to the address/pointer tables (a leaf that appears in any unit's
  `/* ADDR */` markers, `ext` stub or `hcall` site must not be bare), or default the family OFF for
  Switch in `cmake/Decomp.cmake:192-264`.

### H6 — `FAST_LOCAL` / `FAST_STR`

- **Mechanism.** As analysed in §5.6, both are value-identical to their general forms in this port
  (`gmem_stack_fresh` = `memset`; a wrong string answer can only return a *different address of the same
  text*). Residual risk: the fast `Local`/`FrameLocal` capture a `Cpu*` and skip the frame bookkeeping
  (`fc->cur`), so a `Local` that is alive across a `Cpu` switch or a guest re-entry restores r1 through
  the wrong `Cpu`.
- **Evidence.** ON in the garbled build, OFF in correct builds; the black screen with
  `WWHD_NATIVE_LOCALS=1` (19:44) shows the *in-frame* placement is the fragile one, not the fast form.
- **Would falsify it.** `WWHD_DECOMP_FAST_LOCAL=0` and/or `…_STR=0` on the garbled NRO (no rebuild).
- **Port-side fix.** Default OFF on Switch, or (if a real case is found) patch `gabi.h` through
  `GABIFIX_PATCHES` (the sanctioned port-side route): make the fast dtor restore r1 through
  `GABI_TLS_.cpu` rather than the captured pointer.

### H7 — `MUTEX` / `HOSTRT_DIRECT` / HLE direct entries

- **Mechanism.** 3 OS mutex imports, 18 host-runtime roots, 398 HLE stubs and 28 libm functions are
  entered directly instead of through the guest call path. A wrong convention in the allocator (heap)
  or in a libm function used for matrices/angles corrupts globally and subtly.
- **Evidence.** "18 host runtime roots called directly / 398 HLE import stubs / 3 OS mutex import stubs
  / 28 host runtime / libm functions entered directly by gabi::call" — present only in the garbled log.
- **Would falsify it.** `WWHD_DECOMP_FAST_MUTEX=0`, `…_HOSTRT_DIRECT=0`, `…_HLE=0` (no rebuild).
- **Port-side fix.** Default OFF on Switch; the host-runtime replacements are already difftested
  bit-exact (docs/decomp-build.md "Host runtime"), which suggests the *direct entry* convention, not
  the host code, would be at fault.

### H8 — `A3_FN`

- **Evidence.** `--a3-fn: A3 by function in 0 sources (0 functions no longer A3), by source in 250`
  (build log) → no decision changed in this build; ON vs OFF in the CMakeCaches.
- **Verdict.** **Near-certainly not the cause**; keep `…_A3_FN=0` as the cheapest control.

### H9 — A single decompiled body that is wrong on the title path (EU drift or a decompilation bug)

- **Mechanism.** A function in the 2D/material path whose EU form differs from the USA form and is not in
  `source_usa_only.txt`; it would run a USA body on EU (wrong constants/offsets) — but note this would
  be wrong in **plain** too, and plain renders correctly. So the surviving variant of this hypothesis is
  "a body that is only *exercised* differently in fast mode" (e.g. entered with a different stack
  frame / `place` form).
- **Evidence.** `report.txt` "75 kept", `source_usa_only.txt` (20 functions, 30 registrations),
  `native.txt` `(place)` markers; plain-EU correctness argues against plain-body drift.
- **Would falsify it.** Recompiling the suspect units (`WWHD_DECOMP_EXCLUDE=lib2_nw_lyt_1,…`) restores
  the 2D.
- **Port-side fix.** `WWHD_DECOMP_EXCLUDE`/`gen.py` exclusions or a `source_usa_only.txt` entry — never a
  decomp-submodule edit (§8).

### H10 — renderer state tracking misled (draw continuation / uniform-block memo)

- **Mechanism.** The garbled title executes 792–808 draws/frame where plain executes ~1950–2102 at the
  same screen, and the port merges "continuation" draws when it believes nothing changed. Believing that
  wrongly would render groups of draws with the previous draw's state — i.e. few draws, wrong materials.
- **Evidence.** Draw counts above. But **draw counts are weak evidence here**: the same correct build
  reports 7163, 7343 and 1065 draws at different moments of the same title (22:02, 22:48 sessions), and
  draws ramp up as the scene streams in. No artifact shows the tracker's decisions diverging on the same
  guest state.
- **Would falsify it.** `WWHD_DK_RUNS=0` (Dev setting) / `WWHD_DK_ALU_EXTEND=0` on the garbled NRO does
  not change the picture.
- **Port-side fix.** None until a divergence is shown; would be `runtime/src/gfx/deko3d` state tracking,
  independent of fast mode.

---

## 7. Minimal-risk verification plan (Eden only, no rebuilds first)

Ground rules: Eden-only, keyboard focus on the emulator window, a click is a touch (docs/eden-automation.md);
set the switches in `settings.ini`'s `[dev]` section (they are read at start) — `build/eden_fast_trial.py`
already does exactly that (it restores `build/console-logs/eden-settings-backup.ini`, adds `[dev]`
lines, launches `build/switch-decomp-eu-fast/wwhd.nro`, waits for the debug server, saves a screenshot).
Take one screenshot per trial at the **same** screen state (title, ~45 s after start) and compare with
`build/console-logs/eufastmin2-eden-printwindow.png` (correct) and `eufast-eden-title.png` (garbled).

First, one sanity check of the artifacts, because it decides which binary you are testing:
`Get-Item build/switch-decomp-eu-fastmin/wwhd.nro` must be the fastmin2 link (22:48:39). If a newer
mtime appears (fastmin3 finished), that NRO tests the leaf family instead.

### Phase 0 — controls (2 runs, ~5 min)

| step | switch | expected if the build is sane | meaning if not |
|---|---|---|---|
| 0a | `WWHD_DECOMP=none` | correct title (everything recompiled in the fast executable) | a garble here would mean the runtime/renderer, not decomp code — no artifact so far suggests it |
| 0b | `WWHD_DECOMP_NATIVE=0` **and** `WWHD_DECOMP_LEAN=0` | **decides the branch**: correct → the native-entry machinery (H1/H3/H4/H7); garbled → code forms/hooked bodies (H2/H5/H6) | — |

### Phase 1 — runtime switches on the garbled NRO (no rebuild; ~5 min each)

In this order (cheapest and most likely first); stop at the first one that restores the picture:

1. `WWHD_DECOMP_FAST_PTR_SUB=0` → **H1's enabling mechanism**. If the 2D/textures come back, H1 is
   confirmed; then find the culprit function with Phase 2.
2. `WWHD_DECOMP_FAST_A3_FN=0` → control (expected: no change, §5.4).
3. `WWHD_DECOMP_FAST_LOCAL=0` → H6. (Expect: no change. Do **not** use `WWHD_NATIVE_LOCALS=1`: that
   is a different code path and gave a black screen at 19:44.)
4. `WWHD_DECOMP_FAST_STR=0` → H6.
5. `WWHD_DECOMP_FAST_MUTEX=0`, then `…_HOSTRT_DIRECT=0`, then `…_HLE=0` → H7 (one at a time; a heap or
   libm convention error can look like anything).
6. `WWHD_DECOMP_FAST_NX=0` → drops all native entries of non-register-exact callees (bisecting knob).
7. `WWHD_DECOMP_FAST_CALL=0` (and `…_CALL_FRONT=0`) → if the fault is only in `gabi::call`-by-address
   entries.
8. `WWHD_DECOMP_FAST_LEAF=0` → re-run step 9 of the timeline properly (last attempt ended early, no
   screenshot). Note it does not reach the bare forms.

### Phase 2 — localize by unit, still no rebuild

9. `WWHD_DECOMP_EXCLUDE=lib2_nw_lyt_1,lib2_nw_lyt_2,lib2_nw_lyt_3,lib2_nw_lyt_4` → if the 2D layer
   (logo, "Press Any Button", © text) comes back, the fault is in the layout units → H1/H5/H9 there.
10. Same with `lib_js_j2d` (2D pictures), then `lib2_agl_15,lib2_agl_16` (render targets, matrices),
   then `d_drawlist` (draw list assembly).
11. `WWHD_DECOMP_NATIVE_EXCLUDE=<addr,…>` with the §5.1 candidates, in blocks, then singly:
    `027F0934` (J2DPicture::drawSelf), `028748E4` (LayoutDrawContext::uniformLocation),
    `02878218` (TextPane::setTextCount), `02875358`, `027515BC`, `027BA80C`, `025F0590`,
    `0286FD98,0286FED4`, `028E8CE8,028E8CF4,028E8DD8…`. A recovery pins the culprit to a function.
12. `WWHD_DECOMP_FAST_STATS=PATH` + `WWHD_DECOMP_STATS=PATH` on one garbled and one correct run: the
    per-function native-entry/call counts at the title say which functions are actually entered
    natively there — use them to order step 11 instead of guessing.

Each step's expected observation is binary: does the screenshot at the title match
`eufastmin2-eden-printwindow.png` (sky, sea, island, logo, text) or `eufast-eden-title.png` (boat on
flat blue)? Anything in between is a new, informative state — record it.

For every step that selects by unit or address (0a, 9–11), add `WWHD_DECOMP_DIRECT=0`: it routes every
call between decompiled functions through the dispatch table, which honours the selection
(decomp.cpp:394-426, `if (!s.on) return s.orig(c)` at :921/:929), so an exclusion cannot be bypassed by
a statically bound direct call. Run one `WWHD_DECOMP_DIRECT=0` trial alone first: it must still garble
(if it renders correctly, the fault is in the direct-call binding, not in the entries).

### Phase 3 — compile-time bisect (only for what Phase 1 cannot reach)

Order (each build: `build/hybrid_eu_fast_build.ps1`-style script with the same env block, own build dir;
do not reuse `build/switch-decomp-eu-fastmin` for two configurations at once):

1. **fastmin3** (leaf family) — already configured; read its result first.
2. `fastmin2 + HOOKED` → H2.
3. `fastmin2 + STACKARG` → H3.
4. `fastmin2 + ACCESSOR` → H4.
5. `fastmin2 + PTR_SUB` → H1 alone (with the delegate rule's coverage unchanged).
6. `fastmin2 + LOCAL + STR` → H6.

Each of these adds exactly one mechanism to a build that is known correct, so the first one that garbles
names the cause; if all are clean individually, the cause is an interaction (then bisect `HOOKED+STACKARG`
etc., with the same one-at-a-time discipline).

Once a cause is known: the fix belongs in `native_rules.py` / `cmake/Decomp.cmake` defaults / `gen.py`
(§6), then the same build must be re-checked at the title **and** in gameplay (Outset, first island) —
plain's regression path (`docs/decomp-build.md`, "Checks" in AGENTS.md) still applies.

---

## 8. What must not be touched, and the port-side alternative

Nothing in this analysis needs a `decomp/` edit; `decomp/` is a pinned submodule and out of bounds
(AGENTS.md, "Never edit `decomp/`"). If a finding seems to require a decomp change, the port-side route:

| would-be decomp edit | port-side alternative (already exists) |
|---|---|
| change `gabi.h` (Local/string/leaf forms, `ea`, `null_based`) | `tools/decomp_build/gen.py` `GABIFIX_PATCHES` (generate a patched copy into the build dir; the submodule stays untouched) — this is how the `ea()` fix was done |
| change a declaration that is wrong/too narrow | `-DWWHD_DECOMP_DECL_TABLE=<file>` / `WWHD_DECOMP_DECL_TABLE` (cmake/Decomp.cmake:338) or force the function guest-entered: `native_rules.py` reason list / `WWHD_DECOMP_NATIVE_EXCLUDE` |
| fix a decompiled function body (EU drift, decomp bug) | `tools/decomp_build/source_usa_only.txt` (`recomp`, `adapt-nocheck`; gen.py:1284-1300) or a `gen.py` exclusion — the recompiled original runs instead |
| add a hook the decompiled body must call | `port_hooks.h`/`port_points.py` sites (`tools/decomp_build/port_sites.py`), which is how the port's patches run inside decompiled bodies |
| fix the pinned upstream fast-mode rule | open an upstream issue; keep the local rule in `native_rules.py` (it is the port's fork of the rule set) |

Also note for the final review: the session's last edits (`tools/decomp_build/native_rules.py`'s
`delegate-invoke` block, the EU-guard removal in `gen.py`/`cmake/Decomp.cmake`, and the
`build_switch.py` plumbing) are **uncommitted** in the working tree, and `docs/decomp-build.md` still
documents "EU fast is refused" / "the European build runs in plain mode only" — those statements and
`cmake/Decomp.cmake:313` now disagree.

---

## 9. Open questions / what I could not verify

- **No console log for the 19:31 garbled fast title run.** The screenshot exists; the session log was not
  copied into `build/console-logs/`. Its feature list is inferred from the 19:18 binary (and matches the
  Eden 19:43 log exactly).
- **The 22.7 fps USA fast figure has no artifact** (`build/perf/` holds only today's EU plain data), and
  it was measured on the load scene. Whether **USA** fast also garbles at the title has never been
  observed (a USA fast title screenshot would be a useful control: it would show whether the bug is
  EU-specific, which the evidence currently says it is not).
- **fastmin3's result is unknown** at analysis time (build log 0 bytes, NRO still fastmin2). It decides
  H5 first.
- **Draw-count comparisons are unreliable** in this corpus: the same scene reports 1065, 1950, 2102,
  7163, 7343 draws/frame across sessions and builds because the count ramps while the scene streams in.
  The narrative's "7178 plain vs 792 full fast" is not reproduced by any single pair of artifacts at the
  same moment.
- The `%APPDATA%\eden\…\logs` folder keeps only 10 sessions, so earlier Eden fast sessions (USA fast,
  01–03 h) are gone; their numbers survive only in `docs/no-recomp-build-plan.md`.
- The `ea()`-range risk assessment assumes Switch host allocations sit away from the guest window; the
  precise placement was not measured on the console in this analysis (`[mem] guest window at …` is
  logged, but no console log with that line was available in `build/console-logs/`).

---

## Appendix — the exact evidence lines used

```
docs/no-recomp-build-plan.md:532-534
  USA hybrid (plain and fast) now builds and runs in Eden: plain to the title screen, fast with
  37,803 register-exact native entries on. Load-scene fps in Eden: recomp 28.9, hybrid fast 22.7,
  hybrid plain 18.6.

docs/decomp-build.md:57-60
  Speed: upstream's fast mode … On Switch it currently hangs during load (hdPartsLayout_c::prepare),
  so plain is the Switch default (fast remains opt-in and works up to the load screen)

build/console-logs/wwhd_2026-12-10_18-43-14.log   (fast, crashed in load)
  [decomp] decomp build: 38739 of 38814 decompiled functions run (1010 game units); 75 kept recompiled
  [hitch] frame 131 took 57 ms: render 2 ms, 19 draws …
  [crash] frames: code+0x58a714c …

build/console-logs/wwhd_2026-12-10_19-10-39.log   (fast, crashed in load; 54 fewer native entries)
  [decomp] real native calls: 38044 register-exact functions, 37771 native entries on
  [hitch] frame 140 took 218 ms: render 1 ms, 19 draws …
  [crash] frames: code+0x511800c …

%APPDATA%\eden\…\wwhd_2026-12-10_19-43-03.log    (= build/console-logs/eufast-eden.log; EU fast 19:18)
  [decomp] real native calls: 38040 register-exact functions, 37767 native entries on …
  [decomp] fast Local form: on
  [decomp] per-site guest strings: on
  [decomp] fast mode: bare leaves … / bare entry leaves … / lazy accessors … / stack-argument calls native …
  [decomp] fast mode: 18 host runtime roots called directly … 398 HLE import stubs … 3 OS mutex …
  [dk] 24.0 fps; GX2 per frame: 792 draws …

build/hybrid-eu-fast-build.log:8,9,18,652,653
  decomp: EU build: 154818 canonical addresses rewritten to EU addresses in 2187 sources
  decomp: 1013 game units, 38814 functions decompiled, 46 excluded; 2251 of 2253 sources glued …
  -- decomp: native-call rules (--a3-fn): A3 by function in 0 sources (0 functions no longer A3), by source in 250
  decomp: fast mode: 37911 register-exact functions exported by address …
  decomp: native-call rules: 38041 of 38814 functions may be called natively, 37912 of them register-exact

build/hybrid-eu-fastmin-build.log:637,638
  decomp: fast mode: 37707 register-exact functions exported by address …
  decomp: native-call rules: 37834 of 38540 functions may be called natively, 37707 of them register-exact

build/switch-decomp-eu-fast/CMakeCache.txt   (garbled build: all extras ON)
  WWHD_DECOMP_FAST_HOOKED:BOOL=ON   …_LOCAL:BOOL=ON   …_STR:BOOL=ON   …_PTR_SUB:BOOL=ON
  …_STACKARG:BOOL=ON   …_ACCESSOR:BOOL=ON   …_MUTEX:BOOL=ON   …_HOSTRT_DIRECT:BOOL=ON
build/hybrid_eu_fastmin_build.ps1 / hybrid_eu_fastmin2_build.ps1  (the two correct builds: all of
  HOOKED, LOCAL, STR, PTR_SUB, STACKARG, ACCESSOR, MUTEX, HOSTRT_DIRECT, A3_FN, and the leaf family OFF;
  fastmin2 adds HCALL, PTR_IC, PTR_FRONT, CALL_FRONT)
build/switch-decomp-eu-fastmin/CMakeCache.txt   (currently the fastmin3 configure, NOT fastmin2:
  …_HOOKED:OFF …_LOCAL:OFF …_STR:OFF …_PTR_SUB:OFF …_STACKARG:OFF …_ACCESSOR:OFF …_MUTEX:OFF
  …_HOSTRT_DIRECT:OFF …_LEAF:ON …_LEAF_BARE:ON …_BARE_ENTRY:ON …_PASS_TS:ON …_NOCHECK:ON)

build/switch-decomp-eu-fast/decomp/native.txt   (58 delegate-invoke rows)
  02738964 callee=guest caller=guest delegate-invoke,A1 footprint,(place) decl=exact:1r0f:0 # &lms::delegates::layer_shadow::DelegateB::invoke
  02738610 callee=native caller=ok (may park),(place) decl=exact:2r0f:0 # hd_inf_render_2 drawShadowCascade
  028748E4 callee=native caller=ok (place) decl=exact:2r0f:1 # &LayoutDrawContext::uniformLocation
  02878218 callee=native caller=ok (place) decl=exact:4r0f:0 # &TextPane::setTextCount

decomp/tools/verify/include/gabi.h:1574-1579 (GABI_PTR_SUB)
  a call that passes MORE registers than the target's definition takes (executeJob's
  tail_ptr(mExecute, job, context) to RenderDelegateEntries::dispatch(node)) … A register-exact
  target reads nothing else (the decl table: its original reads only the registers its …)
```
