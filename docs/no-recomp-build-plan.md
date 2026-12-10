# Source build: most of the game from decompilation source, a small recompiled remainder

A third build variant next to the recompiled build (default) and the hybrid decomp build
(`WWHD_DECOMP=ON`, docs/decomp-build.md): **every decompiled function runs as compiled C++ source
and is not translated at all; `recomp.py` translates only the small remainder** — the functions
the decompilation does not cover and the functions it must keep recompiled (unmoved instruction
hooks, port hooks in plain mode, functions a built-in guest mod hooks). Target: ≥95% of the game's
functions run from decompilation source (today's hybrid already runs them there, but still
*translates all 39,713 functions* and links the recompiled bodies as fallbacks; this variant
omits those bodies). Everything else is this port's runtime exactly as it ships today: deko3d
renderer, GX2/OS HLE, ImGui overlay and settings, mods (built-in, guest, content, graphics
packs), debug server, shader template. The recompiled and hybrid builds keep working unchanged,
in separate build folders, and the NROs sit side by side on the SD card.

## Request

A separate build script that creates the port from our source and the decompilation, with all
current features, built like a normal program from normal source. First an update of the `decomp`
submodule, then adaptation of the systems that assume recompiled code (above all hooks), then the
build script. The recompiled build and this build must exist next to each other without breaking
one another. Reference: the updated `ZeldaWWHDRecomp` (upstream), expected to have added something
similar.

**Constraint updated 2026-12-09 (owner):** recompiling a *few* missing parts is acceptable, as
long as it is a few parts and not the whole game; most code must run from the decompilation. This
supersedes the original "no recompilation at all" framing: the ~885 functions with no decompiled
body (and the kept set below) may stay recompiled instead of being host-ported up front. Shrinking
the remainder further is a later, perf-driven option (step 7), not a gate.

## What the reference actually is (checked 2026-12-09)

Upstream has **no** source-only mode — in CMake, in setup, or on Android:

- Its decomp version (the v0.6.0 headline, "no longer experimental" since `1e640d0a`, a cosmetic
  commit: *"It stays opt-in, the recompiled build the default, the USA game and its build time as
  they were"*) is still hybrid: configure stops until a `recomp.py --decomp-hooks` GEN_DIR exists
  and its digest matches (`cmake/Decomp.cmake`), setup still translates (`tools/installer/decomp_setup.py`
  step 2), and the docs state the contract plainly: *"the parts the decompilation doesn't cover are
  recompiled from your own copy when setup runs"* (upstream `CHANGELOG.md` v0.6.0,
  `docs/decomp-build.md:11-18`). The only GEN_DIR-free configurations (`WWHD_DECOMP_RUNTIME_ONLY`,
  `WWHD_DECOMP_FLAGS_ONLY`) are packaging/CI probes that cannot play.
- What upstream *is* a reference for: the glue machinery this plan reuses — `gen.py` source
  preparation (already GEN_DIR-free: inputs are the decompilation + the USA RPX), fast mode's
  native entries, `--hooked-bodies`, `port_sites.py`/`port_points.h`, `hostrt`'s measured
  replacements, and the setup flow's guest-hook lists.
- The one thing upstream does **not** have, and this variant adds: a recompile that omits the
  bodies of decompiled functions. Today `recomp.py --decomp-hooks` still emits every body:
  `f_X_orig` (the slot fallback) or `f_X_orig_rc` for hooked bodies (`tools/recomp/recomp.py:439-450`),
  so the hybrid NRO contains the whole recompiled game (~38 MB of `gamecode`) even though ~97% of
  calls run decompiled bodies.

Two numbers in the docs are stale, in both repositories, and the correction matters:

- Upstream docs say "22,705 functions in 862 units" (written for an older pin). At the pins below
  the decompilation marks **38,828 of the game's 39,713 functions (97.77%)**, and the libraries
  (JSystem, sead, agl, `nw::lyt/snd/ut`, libjpeg, LMS, SDK math/GFD, compiler helpers) **are**
  decompiled (`decomp/README.md:43-86`). Our `docs/decomp-build.md:11-13` ("parts of JSystem,
  sead/agl, nw4f … still recompiled") is overbroad at pin `78fc1fc` and should be corrected when
  this work starts. Marker count is identical (38,828) at `78fc1fc`, `8359c95` and decomp
  `origin/main` `d0375b0` — the recent commits add no functions.
- The uncovered remainder is therefore specific, not wholesale: **885 functions — `nw::font` 481,
  the Green Hills C/C++ runtime 317, nn applet/service wrappers 81, and 6 game functions**
  (`decomp/README.md:61-64`). In the hybrid build they run recompiled, except the 63 CRT/nn roots
  `runtime/src/hostrt` already replaces bit-exactly and the 23 scalable-font slots
  (`tools/recomp/decomp_only_hooks_font.txt`, port stand-in).

Pin positions (verified in the submodule): this fork `78fc1fc` (2026-11-28) → upstream's pin
`8359c95` (2026-12-01) is **5 commits** ahead (gabi.h ELF host-pointer and heap string-cache fixes,
agl literal calls, Windows paths) → decomp `origin/main` `d0375b0` is 4 more (specfile UTF-8,
true-60 any-N). The submodule update below is small; it is still its own commit, pointer only
(AGENTS.md: never edit `decomp/`).

## What stands in the way (2026-12-09)

1. **Recompiled bodies exist for decompiled functions, and the runtime uses them as fallback.**
   `Slot::orig = f_X_orig` (`runtime/src/decomp/decomp.h:19-31`); `decomp::call` runs the
   recompiled original when a slot is off. Entry contracts to preserve when bodies are omitted:
   `g_recomp_funcs` always points at `f_X` (`recomp.py:552`), so dispatch → `f_X` → `hook_X` →
   slot; `mod_bodies[i]` is `f_X_orig` for hooked functions (`recomp.py:571-573`, the guest-mod
   `call_original` path); fall-through from a recompiled function into a hooked entry jumps to
   `f_X_orig`, not `f_X` (`recomp.py:474`). So plain-listed `f_X_orig` becomes a forwarder to the
   slot entry and hooked-body `f_X_orig` keeps its existing `hookorig_X` forwarder
   (`recomp.py:450`, hooked bodies only), while the slot fallback must become impossible (slot
   always on, `orig = nullptr`, `decomp::call` fatals with the address if a body is ever asked
   for — today a null `orig` would simply crash, `decomp.h:135-146`).
2. **The remainder is not just the 885.** Plain mode also keeps recompiled: port-hooked functions
   (~276 decompiled candidates overlap the 280 runtime hooks; fast mode's `--hooked-bodies` runs
   their decomp bodies instead), functions containing unmoved `@` sites (of 202 sites, 110 in 71
   functions are moved `PORT_*` points, 2 rewritten by `fast_hooks.py`; the rest keep their
   functions), and functions a built-in guest mod hooks. Step 2 measures the total; the design
   target is ≤5% of functions recompiled.
3. **Guest mods hook through recompiled bodies** — today that is exactly what the remainder gives
   us, and the source build must keep it that way: `PPC_MOD_HOOK` checks exist only in recompiled
   bodies (`ppc.h:229-234`), ordinals index `g_recomp_funcs`, `make_sd.py` re-runs the recompile
   with `WWHD_RECOMP_MOD_HOOKS_ONLY=build/guest-mods/hooks.txt` (env var, no CLI flag;
   `fork_passes.py:89`). Subtracting the guest-hook list from the decomp list at build time is
   **load-bearing, not optional**: without it the check silently vanishes with the omitted body
   while `hooks_checked` still passes (its checked-list registration is independent of the check
   being emitted), and a flagged slot turned off by `decomp::init` would run `orig` → forwarder
   back into the slot (recursion, or null deref in source mode). With subtraction those functions
   join the remainder, checks and all — the Switch model builds mods into the NRO, so the list is
   always known at build time; a runtime refusal for an unlisted hook already exists via
   `hooks_checked`. In fast mode the existing `kGuestHooked`/`decomp_mods::late_hook` discipline
   covers late hooks the same way. Step 5 verifies a hook *fires*, not just that the refusal
   machinery passes.
4. **Two analysis steps read recompiled output.** `native_rules.py`/`site_lr.py` parse
   `GEN_DIR/table.c` (still generated, unchanged shape ✓ — though brittlely: `read_table`
   regex-matches `f_XXXXXXXX` names, which forwarders keep). `decl_table.py` (fast mode only)
   feeds the recompiled `code_*.c` to the decompilation's decl_lint — and here forwarder-only
   bodies are **worse than missing**: decl_lint reads an empty live-in set and spuriously
   classifies calls as register-exact/`shim` without evidence (unsafe native entries, accepted
   silently). Source mode must therefore *refuse* decl-table generation from a source-only
   GEN_DIR; fast mode needs the oracle-cache decl table (step 6) or an upstream guard. Plain
   mode needs no decl table.
5. **Decompilation is expressed in USA addresses; the daily dump is EU.** Function markers,
   ext-stub call targets, static-table and string guest addresses in the decompiled sources are
   USA canonical addresses, the glue reads strings/tables/assets from the USA image, and
   `recomp.py --decomp-hooks` refuses other regions outright (`recomp.py:210-212`). The normal
   Switch build's dump is EU (`build/gen` is EU today) and cannot prepare decomp units as-is. EU
   support is an address-remap problem, not a runtime one — the runtime side is already
   region-ready (`builds.py` canonical↔region maps, `GC()`/`GD()`, dispatch keyed by build
   addresses, frames rebuilt from the loaded `.text` at start-up) — with precise remaining gaps
   listed under "Regions". Measured 2026-12-09 against both dumps on this machine (USA dump
   confirmed present; `mkbuildmap.py --check` re-derives `eu.json` unchanged from the two
   binaries — 163,166 direct calls and 54,760 data addresses checked): the EU map reproduces
   all 39,713 empirical EU function addresses exactly; the decompilation's own glue checks pass
   on 2,248 of 2,253 sources against an EU-remapped image with **0 failures on the USA control
   run** (the 4 asset files fail only on the audit's image-loading path, and asset renders are
   byte-identical USA vs EU, 18/18); exactly one checked data item differs
   (`defaultPlayerName` in `d/hd_text_unit_line.cpp`); over the whole data range only 26 of
   2,084,216 canonical bytes differ after pointer translation (0.0012%, the rest in unchecked
   padding-class bytes); 0 EU layouts differ; all 16,956 relocated code pointers in EU data
   resolve to EU entries. JP stays out of v1 (38 differing functions, 6 removed, 12 inserted,
   1 layout change, and Japanese binary strings vs USA-English glue literals — measured in
   `tools/recomp/builds/jp.json`).
6. **Switch unit flags are unaudited.** Game units compile as separate OBJECT libraries with
   `unit_opts` from `cmake/Decomp.cmake`, which carry no `-ffixed-x28`: units today use the
   global-var `ppc_mem_base()` path (`runtime/include/ppc.h:27-32`, C++ side) and may
   save/restore callee-saved x28 around calls — correct (callee-saved preservation) but off the
   fast path. Units also miss gamecode's other Switch tuning: `-O3` (units are `-O2`, `:465-466`),
   `switch_code_align.h` 64-byte alignment (`SwitchPort.cmake:48`, gamecode only) and hot-section
   ordering. No complete hybrid Switch build has run yet (docs/decomp-build.md Status).
7. **Player tooling knows only the recompiled NRO.** `tools/switch/make_sd.py` has no decomp path
   at all; `wwhd_debug.py deploy` defaults `--remote wwhd.nro` whatever local file it uploads
   (a source-build deploy would silently overwrite the recompiled NRO's name on the SD card).

### Hybrid build today: gaps found by analysis (2026-12-09)

The existing hybrid (`WWHD_DECOMP=ON`) is the substrate this variant builds on, so its gaps are
this plan's preconditions. All items below are from code reading and the measured EU/USA audits
above; no build was run for this list.

**USA hybrid — works in tools, unproven end-to-end on Switch:**

- **H1 Unit flag parity** (#6 above): units lack `-ffixed-x28`, `-O3`, `switch_code_align.h`,
  hot ordering. Fix: step 2 audit (add `-ffixed-x28` under `WWHD_SWITCH_BASE_REG` — the option
  must be hoisted to `SwitchPort.cmake` top level, it is currently defined inside
  `switch_port_executable` after `wwhd_decomp_link` runs; `-O3`/align A/B in step 6).
- **H2 Decl table needs a host `clang++` the Switch env doesn't provide.** decl_lint shells out
  to literal `clang++` (`decomp/tools/verify/decl_lint.py` compile workers); `build_switch.py`'s
  `clean_env` PATH is toolchain + installer-python + System32 only — a host LLVM install is
  invisible, and there is no zig-c++ shim step as upstream's Linux setup has. A fresh FAST
  configure therefore fails inside decl_table (a warm `build/decomp-cache` masks it). Plain mode
  is unaffected. Fix: shim (zig `c++` wrapper script in the build dir prepended for the decl
  step) or degrade to a clear configure error naming the missing `clang++`.
- **H3 Plain `WWHD_DECOMP_THINLTO=ON` is not refused at configure on Switch** (only
  `FAST_LTO` is, `Decomp.cmake:40-42`); it reaches `-flto=thin` (`:669-672`) and fails in GCC.
  Fix: configure refusal (step 3).
- **H4 Guest mods are unwired in the hybrid Switch flow.** `build_switch.py` forwards neither
  `WWHD_RECOMP_MOD_HOOKS_ONLY` (the recompiled checks) nor `WWHD_DECOMP_GUEST_HOOKS` (the CMake
  var exists, `Decomp.cmake:131`) nor `WWHD_GUEST_MODS_DIR`, and `make_sd.py` has no decomp path
  at all. A hybrid NRO built the documented way reports guest mods "not running: not loaded: the
  game code has no mod hooks" — the refusal is honest, but nothing in the flow can do better
  without manual env wrangling. Fix: step 4/5 (forwarding in `build_source.py`; subtraction
  rule in "What stands in the way" #3 applies to the hybrid's plain mode too).
- **H5 Region is never actually identified** in `build_switch.py`'s decomp branch — the "USA
  version-0" failure is a file-existence message (`:222-225`), so an EU folder passed today
  fails later inside gen.py/recomp.py with less clear errors. Fix: identify via
  `builds.identify`, refuse JP, name the EU path once it exists.
- **H6 Fork sync lag vs upstream decomp tooling:** `longpaths.py` missing (Windows deep-path
  risk, upstream added it for exactly this), `port_sites.py` lacks the camera-invert `INVERT_*`
  sites and the `unwired()` category (0 vs upstream 7/2 mentions — those sites' functions stay
  recompiled in the hybrid; works, just slower), `gen.py` lacks `-X utf8` handling. Fix: sync
  via the repo's upstream-sync process; track in step 1.
- **H7 No CI compiles Switch units.** `decomp.yml` is manual-only, informational, tools tests on
  macOS; `decomp-windows.yml` is manual-only since 2026-12-01 and cross-compiles with llvm-mingw
  from `--no-game` glue. GCC-specific unit breakage (H1-class issues) surfaces only in a local
  build. Fix: a `--no-game` unit compile check with the pinned aarch64 GCC on Linux CI (step 3).
- **H8 PGO silently partial-trains on variant mismatch** (`SwitchPgo.cmake:62-66,151-152`):
  fingerprint is over `code_hot_*.c`, which differs per variant/region; `build_switch.py`
  defaults PGO OFF ✓, but a `make_sd` PGO-USE run must refuse decomp variants explicitly.
- **H9 `build_switch.py` rewrites mtimes across the whole checkout** (`future_dates_to_now`,
  observed 2026-12-09): harmless for one build, hostile to parallel sessions/builds sharing the
  tree. Fix: scope to build dirs or gate behind an env opt-out.

**EU hybrid — blocked today at exactly these points (solutions in "Regions"):**

- **E1** `recomp.py:210-212` refuses non-USA builds for `--decomp-hooks`.
- **E2** `# moved-site`/`# hooked-body` lines parsed as raw canonical addresses (`recomp.py:219-253`);
  plain entries already resolve via `read_hooks`/`build.code()`.
- **E3** Kept-set canonicalisation (`recomp.py:602`, `canon_of` populated only from runtime hooks)
  and import-call canonicalisation (`:608`) emit canonical addresses; runtime compares against
  build addresses (slots, guest PCs) — both must emit build addresses (USA-identical output).
- **E4** gen.py is canonical throughout: slot addresses (`:785`), `functions.tsv`, `frame_exact`,
  `kGuestHooked`, glued-source patterns, header include tree, Glue image identity. Solutions:
  synthetic canonical regs for glue checks + EU-native `image.bin` for `native_rules.py`,
  registry subtraction, pattern rewrite last, `euinc` header copy, `region.txt` for CMake.
- **E5** Fast mode on EU is deferred (decl table keying + hcall/ptr-ic header rewrites on EU
  addresses); plain EU is the v1 target, FAST+EU is a configure error until then.
- **Measured OK, no action:** address map exact (0/39,713 mismatches); import slots identical
  USA↔EU at symbol level (439 symtab symbols, only `.module_id` moves — `C000xxxx` literals
  need no rewrite); layouts 0; assets byte-identical; relocated pointers all resolve.

**Process/scripts:**

- `make_sd.py` has no decomp path (hybrid player install today = manual `build_switch.py` +
  hand-copying); `tools/switch/build.sh` has no decomp support either (0 mentions) — the env-var
  `build_switch.py` route is the only entry. `perf_test.py` A/B via `--nro`/`ab` works for any
  prebuilt NRO; auto-building variants in `compare-to` needs a flag. Docs: `decomp-build.md`'s
  library sentence is stale (see above) and its Switch section predates any EU path.

Unaffected, verified host-side: deko3d renderer and GX2 HLE, ImGui overlay/settings, debug server,
shader template/manifest (code-free by design), content/Cemu mods, portable save states (format;
capture/load call ~10 game functions via `guest_call(GC(...))` — they resolve whether the body is
decompiled or in the remainder). Full save states are compiled out on the Switch already
(`__SWITCH__`); the shared header's build-kind field has values 0/1/2 in bits 8-9 — kind 3 fits
for this variant.

## Design

### Variant definition

`WWHD_DECOMP=ON` + new `WWHD_DECOMP_SOURCE_ONLY=ON`, fed by `recomp.py --decomp-hooks LIST
--decomp-source-only`. For every function on the decomp list, recomp.py emits **no translated
body**: `f_X` and `f_X_orig` become forwarders to the slot entry (`hook_X` for plain-listed,
`hookorig_X` for hooked bodies — that forwarder shape already exists at `recomp.py:450` for
hooked bodies only; plain `f_X_orig` *is* the body today and gains the forwarder form), and the
slot's `orig` is null (gen.py option; `decomp::call` fatals with the address if asked for a
missing body, which then means a list/mode bug, never a silent wrong game). Everything not on
the list — uncovered, kept, mod-hooked, plain-mode port-hooked — is translated exactly as today,
including `table.c`/`imports.c`/`funcs.h` (unchanged contracts; dispatch and `native_rules.py`
keep working; guest-mod ordinals keep working *because* mod-hooked functions are subtracted
into the remainder, see "What stands in the way" #3). With the flag off, generated output is byte-identical to today
(the `fork_passes` precedent: `diff` of `build/gen` is the gate). Expected result: `gamecode`
shrinks from 39,713 bodies to the remainder (~1–2k functions), the recompile step drops to
discovery + remainder translation, and ≥95% of functions run from decompilation source at runtime
(the build script prints the measured count and percentage).

Sequencing stays plain-mode first (no decl table needed; slot-mediated entry for every decompiled
function is the simplest correct hook/mod story), fast mode after the perf gate asks for it.

### Regions: USA first, EU by remap

- **USA** is the identity case: glue, image and addresses as upstream ships them.
- **EU** adds one port-side transform in `gen.py` (build-dir output, like `fast_hooks.py`):
  rewrite the glued sources' USA guest addresses (function markers, ext-call targets, `data`/`str`
  lines, header bindings) through the existing canonical→EU map (`tools/recomp/builds.py`,
  `eu.json`), feed `autoglue`/`assets` the EU image (`mkimage` over the EU RPX), and let
  `recomp.py --decomp-hooks` accept the canonical list for an EU build. Plain entries already
  resolve through `read_hooks`/`build.code()`; the precise remaining gaps are: `# hooked-body`
  and `# moved-site` lines are parsed as raw USA addresses with no `build.code()` translation
  (`recomp.py:219-253`), gen.py slot addresses are canonical (`gen.py:785,798`), and kept-set
  canonicalisation uses a `canon_of` map populated only from runtime hooks (`recomp.py:602`).
  Everything downstream is region-correct already: `table.c` keys dispatch by build address,
  frames are rebuilt from the loaded EU `.text`, the decl/native analysis reads an EU oracle
  translation.
- The risk is not plumbing but drift: EU codegen differs from USA in places, and EU
  string/table bytes must match what the glue checks against the EU image. Both are
  *inventoryable* (below): glue mismatches fail loudly at configure time, the static code-drift
  list already exists in `tools/recomp/builds/eu.json` (`differing_functions`, derived by
  `mkbuildmap.py` from normalized-body comparison of the two executables — note the recompiler's
  own "compiled differently" warning covers only `hooks*.txt` entries, never the decomp list),
  and step 6's EU session compare (source vs recompiled, same dump) is the semantic check. If
  only an EU dump is available on the build machine, EU is the bring-up target and USA is the
  identity special case of the same code path.
- JP: deferred (`jp.json` measured: 38 differing, 6 removed, 12 inserted, 1 layout change, and
  Japanese binary strings against USA-English glue literals — the string layer, not the code
  layer, is the blocker).

#### USA-only methods: identified, then adapted or recompiled — never silently wrong

A decompiled function is **USA-only** when its body or glue assumptions do not hold on EU:
glue data differs (strings/tables), EU codegen drifted (live-ins, frame, register use, call
targets), or — worst case — semantics differ in a way only playing reveals. Every such method
must be **clearly identified** and given exactly one disposition; an EU source build must never
quietly run a USA-only body on EU code.

Identification, three layers, fail-closed:

1. **Configure time:** gen.py's EU glue checks (string/table bytes against the EU image) fail
   per function — the failure list *is* the first USA-only candidate list.
2. **Static drift lists (already derived, committed in `tools/recomp/builds/*.json`):**
   `differing_functions` (normalized-body comparison by `mkbuildmap.py`), `removed_functions`,
   `inserted_functions`, `layouts`. Measured for EU: **18 differing functions — all 18 are
   decompiled** (so all 18 are registry candidates, disposition `recomp` for EU; 2 of them are
   also function-hooked), 0 removed, 0 inserted (one EU split entry inside a differing function
   is handled by the recompiled remainder as today), 0 layout changes. JP: 38/6/12/1. The
   inventory tooling reads these lists rather than re-deriving drift; live-in/frame signature
   comparison remains a *supplementary* check for fast-mode decl work, not the registry source.
3. **Session compare (step 6):** any behavioral mismatch is traced to its function and added
   to the list before the build is called done.

Disposition registry — `tools/decomp_build/source_usa_only.txt`, committed and reviewed like
the hooks files (one address per line, disposition keyword, reason comment):

- `recomp` (default): excluded from the EU decomp list; the EU build compiles it into the
  remainder. Safe, costs a little remainder size, leaves the USA build untouched.
- `adapt`: covered by a named port-side mechanism — a gen.py glue exemption, an address-rewrite
  rule, or a source-rewrite rule — recorded in the registry line, with the step-6 session
  compare as evidence it is needed and sufficient. Upstream decomp fixes are filed separately
  (never edit `decomp/` here) and remove the registry entry when they land.

Initial EU candidates (measured 2026-12-09, see "What stands in the way" #5): the 18 differing
functions → `recomp`; the `defaultPlayerName` table (`d/hd_text_unit_line.cpp`, canonical
`100E1300`) → `adapt` by glue exemption (the code treats it as an opaque wide string and the EU
runtime reads the EU bytes, so the function body is EU-correct; only the USA initializer check
fails). Enforcement: the EU source build **fails** if a glue mismatch or drift candidate is not
in the registry, and fails if a registry entry is stale (address no longer decompiled, or no
longer mismatches — the scan regenerates the candidate list and diffs it). The build log prints the
categorized list with counts (`[decomp] EU: N USA-only — A adapted, R recompiled`), the
inventory TSV carries a per-function USA-only column, and this doc's Results appendix lists
every entry with its disposition. Adding an entry is a one-line, reviewable change — exactly
like `switch_skip_hooks.txt` today.

### Coexistence rules (the recompiled build must not notice)

| | Recompiled (default) | Hybrid decomp (existing) | Source build (new) |
|---|---|---|---|
| CMake | — | `WWHD_DECOMP=ON` | `WWHD_DECOMP=ON -DWWHD_DECOMP_SOURCE_ONLY=ON` |
| GEN_DIR | `build/gen` | `build/gen-decomp` | `build/gen-source` (remainder bodies + `source_only.txt` marker) |
| Build dir | `build/switch-dk` | `build/switch-decomp` | `build/switch-source` |
| NRO | `wwhd.nro` | `wwhd.nro` (own folder) | `wwhd-source.nro`, own NACP name |
| SD layout | `sdmc:/switch/wwhd/` | same folder, own NRO name when installed | same folder beside `wwhd.nro`; saves/settings/shadercache shared |

- Reciprocal guards extend the existing digest checks (`cmake/DecompHooks.cmake` pattern):
  recomp.py writes `source_only.txt` (marker + digest over the hook list) next to `decomp_hooks.txt`;
  the hybrid build refuses a GEN_DIR with the marker, the source build refuses one without it
  (error names the exact recomp command), and the normal build already refuses any
  `decomp_hooks.txt` GEN_DIR. `WWHD_DECOMP_SOURCE_ONLY` without `WWHD_DECOMP`, or combined with
  `WWHD_DECOMP_RUNTIME_ONLY`, is a configure error.
- Runtime sources are shared: every change must compile and behave in all three variants (the
  decomp `Cpu` layout already differs from the recompiled one by design, `ppc.h:63-66`). The
  slot-null guard lives in `runtime/src/decomp` under the new define only.
- Guest mods get a per-variant output folder (`build/guest-mods-source`, via the existing
  `WWHD_GUEST_MODS_DIR` cache var, passed explicitly by the build script — neither
  `build_switch.py` nor `build.sh` forwards it today); PGO is refused in source mode v1 (its
  fingerprint is over `code_hot_*.c`, whose contents change with the variant — a new explicit
  refusal: without it the profile would silently partial-train, `SwitchPgo.cmake:151-152`);
  ccache stays shared (content-keyed).
- Plain-first is explicit: the Switch defaults `WWHD_DECOMP_FAST=ON` (`cmake/Decomp.cmake:34`),
  so `build_source.py` passes `-DWWHD_DECOMP_FAST=OFF` unless fast mode is requested.
- On the SD card both NROs share `switch/wwhd/` data (upstream decomp parity): portable states
  are title-checked with an existing any-region path (USA↔EU is the same save layout,
  `savestate.cpp:1369-1388`; `game_hash` is informational only), so states move between the
  variants freely; settings/shadercache are format-shared. The HOME forwarder keeps
  pointing at `wwhd.nro`; the source build is launched from hbmenu by its own NACP name.
- Displayed version gains the `decomp-source` variant suffix (BuildInfo variant plumbing —
  `variant()` is a separate string from `version()`; `version()` itself must stay unchanged or
  the update-notice parser treats the build as a dev build); full-state build-kind 3
  (compiled out on Switch regardless, assigned so the shared header stays truthful); the log gains
  a `[decomp] source build: N of M functions from decompilation source, R recompiled remainder`
  line. No new `settings.ini` keys (player-defaults rule).

### The remainder, measured

`tools/decomp_build/source_inventory.py` → `build/source-inventory.tsv`: every RPX function
classified as decompiled-listed / uncovered-by-area / kept-by-`@`-site / port-hooked (plain) /
mod-hooked, with the projected remainder count, percentage and approximate code size. This is the
evidence for "a few parts": if the projection exceeds ~5% of functions, step 2's report says which
category to attack first (moving sites into `PORT_*` points upstream, or host-porting a hot
uncovered area — step 7). The 885 need no host ports for v1: `nw::font`, the GHS CRT remainder
and the nn wrappers simply run recompiled, exactly as in today's hybrid; the 63 hostrt roots and
23 font stand-in slots already shrink that further.

### Hooks and guest mods (mostly unchanged — that is the point)

- **Function hooks:** unchanged machinery (`hook_X`/`f_X_orig`/`hookorig_X`). Plain mode keeps
  port-hooked decompiled functions recompiled (part of the measured remainder); fast mode's
  `--hooked-bodies` already runs their decomp bodies behind the hook, and source-only mode just
  omits the `_rc` body. The 50 Switch-skipped hooks behave as in the player recomp build.
- **Instruction sites:** unmoved `@` sites keep their functions recompiled — acceptable remainder,
  features keep working (unlike a zero-recompilation design, nothing is disabled). Moving more
  sites (port points upstream, or `fast_hooks.py`-style source rewriting port-side) is a
  remainder-shrinking optimization (step 7), prioritized by the inventory's site table.
- **Guest mods:** `tools/switch/guest_mods.py` unchanged; in source mode its `hooks.txt` is
  subtracted from the decomp list at build time (gen.py gains this use of the existing
  `--guest-hooks` naming mechanism; today plain mode instead turns those slots off and falls
  back to `orig`, which source mode does not have) so mod-hooked functions land in the remainder
  with their `PPC_MOD_HOOK` checks (`WWHD_RECOMP_MOD_HOOKS_ONLY` re-run as today, now over the
  remainder only). `registry.c`/`mod_*.c` compile into `gamecode` as today — `gamecode` still exists in
  this variant, it is just small. hd-minimap built in, switched off by default, as in the
  recompiled player build.

### The build script

`tools/switch/build_source.py`, modeled on `build_switch.py` (pinned devkitPro toolchain, same
env cleaning), one command for the user: identifies the game region (`WWHD_DECOMP_GAME`, via
`tools/recomp/builds.identify`; USA identity or EU remap, JP refused in v1), runs both configure
passes itself (gen.py glue → `recomp.py --decomp-hooks … --decomp-source-only` into
`build/gen-source` → build), builds guest mods into `build/guest-mods-source`, and produces
`build/switch-source/wwhd-source.nro` (the NRO output name is hard-coded in
`cmake/SwitchPort.cmake:238,304` today — source mode overrides it via the existing
`WWHD_NRO_OUTPUT` variable). `tools/switch/make_sd.py --source` writes the SD layout:
same tree as the default build, with the recompile step replaced by the source-only one
(no `players_gen`, no PGO fingerprint), plus `wwhd-source.nro` beside `wwhd.nro`. Default
`make_sd.py` behavior unchanged (gate in step 4). `wwhd_debug.py deploy`: when an explicit NRO is
given without `--remote`, the remote name defaults to the local basename (today it always defaults
to `wwhd.nro`); the default invocation is unchanged. Eden runs the same NRO path
(docs/eden-automation.md).

## Steps

1. **Pin bump (separate commit, pointer only):** `decomp` `78fc1fc` → `8359c95` (upstream's pin;
   `d0375b0` evaluated after, its true-60 any-N touches `t60` headers this fork retired into
   interpolation). Gates: `tools/decomp_build/test_*.py`, `WWHD_DECOMP_FLAGS_ONLY` configure,
   `gen.py --no-game` smoke, hybrid configure reaching the GEN_DIR digest stop. The bump commit
   stays pointer-only; correcting the stale library sentence in `docs/decomp-build.md` rides with
   step 2's commit. Prerequisite confirmed 2026-12-09: both a USA v0 dump and the EU dump are
   present on the build machine (EU analysis above ran against the SD-layout copy).
2. **Inventory + flag audit:** `source_inventory.py`; append the remainder projection (by category,
   with the ≤5% check), the `@`-site table, and the USA-only candidate list (from the committed
   `builds/*.json` drift lists plus the EU glue audit — both already measured 2026-12-09, see
   "What stands in the way" #5; the tooling reruns them so the list stays regenerated, not
   hand-copied) to this doc's Results. Unit flag parity for the hybrid too (H1): add
   `-ffixed-x28` to Switch unit opts under `WWHD_SWITCH_BASE_REG` (hoist that option to
   `SwitchPort.cmake` top level first; verify by disassembly that units neither save/restore x28
   nor reload the global per access), and assess `switch_code_align.h` + `-O3` for units
   (A/B in step 6). These touch the hybrid build, so its configure gates rerun here.
3. **Remainder mode + regions:** `recomp.py --decomp-source-only` (no bodies for listed functions;
   forwarders preserved; flag-off output byte-identical — `diff` gate), gen.py slot
   `orig = nullptr` option, `decomp::call` null guard, CMake `WWHD_DECOMP_SOURCE_ONLY` +
   reciprocal marker guards, step 2's audit fix (`-ffixed-x28` on units), and the gen.py EU
   address-remap transform with recomp.py's USA-only refusal scoped to JP, and the
   `source_usa_only.txt` registry wired fail-closed (unlisted mismatch/drift candidate or stale
   entry = configure error; expect some EU string/table exemptions). Gates: source NRO
   links and boots to title on Eden/console in the available region(s) (every address resolves:
   decomp slot, remainder body, host replacement, or import); recomp and hybrid configures
   unchanged; `build/gen` hash untouched; decl-table generation from a source-only GEN_DIR is
   refused at configure time (spurious-exact hazard, "What stands in the way" #4), and
   `WWHD_DECOMP_THINLTO=ON` on Switch becomes a configure error instead of a compile-time GCC
   failure; CI gains a configure check that the new option's guards fire (FLAGS_ONLY as-is
   cannot exercise them — it requires `RUNTIME_ONLY`, which source mode forbids, and returns
   before the digest checks — so step 3 adds a small dedicated probe; no game dump exists in CI).
4. **Scripts + SD:** `build_source.py`, `make_sd --source`, deploy remote-name default, docs
   (INSTALL.md, switch-port.md, decomp-build.md variant section, eden). Gates: fresh SD folder
   holds both NROs; default `make_sd` run afterwards produces the same file list, leaves
   `build/gen` hash-identical, and its NRO still builds and boots (file-list + hash gate, not a
   byte diff of binaries).
5. **Mods verification:** hd-minimap built in (off) plus a one-return-hook test mod on Eden/console
   whose hook must *observably fire* (panel appears / log line), not merely pass `hooks_checked`
   — the checked registry stays green even if the check is missing from the body ("What stands
   in the way" #3). Mods tab behavior compared against the recompiled build.
6. **Verification + perf (console/Eden):** scripted session vs recompiled build in the same
   region (title → Outset → Windfall → interior → Great Sea → sailing; Link/camera/RNG/sound
   starts/game-object hash/save data compared, upstream `tools/gametest` approach — this is also
   the EU semantic check; any mismatch is traced to its function and entered in
   `source_usa_only.txt` — adapted with evidence or recompiled — before this step passes),
   portable-state cross-load, `perf_test.py` verdict (prebuilt-NRO A/B via `ab`/`--nro` works
   today with no changes; making `compare-to` auto-build the source variant is an optional
   ~2-line flag; report lines as-is per docs/perf-test.md), soak with mods on. Perf is
   measured, not assumed: plain mode pays guest-call machinery per cross-unit call (argument
   packing, LR/dispatch, guest-stack locals) and compiles units at `-O2` without x28, while the
   recompiled build is already tuned hard (`-O3`, x28 base register, hot ordering, PGO) — upstream
   measured plain decomp at ~1.3× process CPU on a Mac. The levers, in order: fast mode (real C++
   calls between units, the big one), unit flag parity (`-ffixed-x28` from step 2, `-O3` A/B test —
   FP semantics are pinned by `-ffp-contract=off` either way), hot-section ordering for unit code
   (not automatic: needs a source-build profile regenerated into a union/per-variant
   `hot_sections.ld`, and relies on the toolchain's `-ffunction-sections`).
   Fast mode comes with its decl-table decision (oracle recompile on the developer machine into
   `build/decomp-cache`, analysis only, never linked; or upstream decl_lint-from-RPX if it lands).
7. **Shrink the remainder (optional, only if steps 2/6 say so):** move hot `@` sites to port
   points (upstream contributions, filed separately — never edit `decomp/` here) or rewrite them
   port-side in `gen.py`; host-port hot uncovered areas (`nw::font` first candidate) behind the
   existing difftest. Each item re-measures the remainder percentage.

## Risks and open questions

- **A game dump (USA or EU) on the build machine** gates all console verification; compile-only
  milestones can use `gen.py --no-game`, playable ones cannot.
- **Remainder size surprises:** if kept-by-site or plain-mode hooked sets are larger than the
  ~5% target, step 2's inventory is the evidence and step 7 becomes step 3.5 for the worst
  category. Fast mode's `--hooked-bodies` is the known lever for the hooked set.
- **Perf:** nothing inherent makes compiled C++ slower than recompiled code — the gap is
  plain-mode call machinery plus flag parity (units `-O2`, no x28, no ThinLTO on Switch GCC,
  no PGO), against a recompiled build that already has all of those. If fast mode + parity still
  miss 30 fps in heavy scenes, step 7's remainder shrinking (font/CRT host ports) and site moves
  become perf work, not optional polish. The gate measures; the plan does not presume the sign.
- **Decl table for fast mode** (step 6): forwarder-only bodies do not make decl entries "go
  missing" — decl_lint reads empty live-ins and grants spurious register-exact entries, so
  generating it from a source-only GEN_DIR is unsafe and refused (step 3). Fast mode therefore
  needs the oracle-cache decl table (developer machine runs a full recompile for analysis per
  pin; shipped build links none of it) or an upstream decl_lint guard. Accept the oracle or
  defer fast mode.
- **EU glue drift / USA-only methods:** the remap is mechanical, the validation is not — EU
  string/table bytes that differ from USA fail glue checks at configure time, and per-function
  codegen or semantic drift may only show in step 6's session compare. That is why identification
  is fail-closed with a committed registry ("Regions" above): the failure mode to avoid is a
  USA-only body running unnoticed on EU, not a longer remainder. Detection completeness for
  purely semantic drift rests on step 6's compare coverage. JP is excluded in v1 for the same
  reason, multiplied. The normal build is untouched by all of this.
- Randomizer: refused in the source build, as in the hybrid decomp build today.

## Non-goals

Zero recompilation (superseded 2026-12-09: a small remainder is accepted); JP source builds;
removing or changing the hybrid decomp build's behavior; desktop/Android variants of this script
(Switch only, this repo); contributions to the decompilation submodule (filed upstream, never
edited here); full save states on the Switch.

## Results

### EU hybrid decomp build (2026-12-09)

Implemented EU support in the existing hybrid decomp build (plain mode; fast mode + EU is refused at
configure) and verified it in Eden: the EU Switch NRO boots through the shader-loading and load
screens to the title screen without crashing (75 s smoke, no input). Numbers on the EU build: 38,537
canonical functions listed decompiled, of which 38,472 run decompiled and 65 stay recompiled
(instruction-hook keeps); 20 functions are excluded via `tools/decomp_build/source_usa_only.txt`
(18 EU body-drift functions from `builds/eu.json`, `hdSound_buildPaths` whose baked USA region slot
built `Cafe/US/...` paths on EU, and entries inside differing functions), with their `VERIFY`/`HostFn`
registrations stripped so gabi address calls fall through to the recompiled bodies. 154,815 canonical
addresses are rewritten to EU addresses in glued sources; mirrored headers live in `euinc/`.
Bugs found by the smoke test and fixed on the way: canonical `gabi::lcall` leaks, bare-literal and
7-digit literal misses in the rewrite, guest-window placement for decomp static initializers, the
`_start`-bound `null_based` and window-aware `ea()` in the gabifix `gabi.h` (the Switch/Eden window
base is not 2^32-aligned). Open: fast-mode EU, six sibling headers beside sources still carrying
canonical literals, USA hybrid compile/Eden regression, and on-console input/perf testing (Eden
performance is not representative).

### USA hybrid, fast modes, perf (2026-12-10)

USA hybrid (plain and fast) now builds and runs in Eden: plain to the title screen, fast with
37,803 register-exact native entries on. Load-scene fps in Eden: recomp 28.9, hybrid fast 22.7,
hybrid plain 18.6. EU plain reaches the title screen at 30.0 fps in Eden (same as recomp). EU fast
mode is implemented end to end (canonical-image decl lint, EU-keyed native rules/accessor/stackarg,
hinc EU rewrite) and links with 37,825 native entries on. Its remaining bug was systematic EU
keying in `native_rules.py`: glue-block `ext` addresses stay canonical in comments, so
under-declared/A3 detection missed every EU callee (wrong `caller=ok` decisions corrupted arguments,
e.g. in shadow-layer init). Translating glue addresses canon→build in native_rules fixed the init
crash; fast mode (both regions) then hangs in `hdPartsLayout_c::prepare`'s type-parent loop during
load (main thread spinning, no frames; plain completes load), so Switch defaults to plain and EU
fast stays refused at configure until that loop is understood. Fixed on the way: weak pass-through probe hooks no
longer count as runtime hooks in gen.py; the decl-table zig shim is a hardlinked `clang++.exe`
(a `.cmd` cannot be exec'd by decl_lint's subprocess) put on PATH via `ENV{}` (a `PATH=a;b`
command argument splits at the semicolons); hinc/euinc mirrors skip gabifix headers (double
inclusion); `include/` is mirrored on USA too so gabifix copies shadow consistently; native_rules'
under-declared-ext check is a warning on this fork (the generated rules already strip those
callees); hostrt's `extern "C"` fast declarations moved out of the anonymous namespace; cheapib b1
gets a non-Vulkan TU; the six sibling headers beside sources are now mirrored (EU-rewritten) into
euinc and the glued tree.
