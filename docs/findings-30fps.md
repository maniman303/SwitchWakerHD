# Getting a 27-28 fps scene to 30: the evidence and the candidates

Work in progress (2026-12-08, no console available: everything here comes from the profiles already
captured, the code, and the decompilation).

## Goal and method

A heavy scene (Outset's sea, pointed at the island) runs at 27-28 fps: a 36 ms frame where 30 fps needs
33.3 ms. The port's rule is evidence first: no optimization from aggregates or guesses, every candidate
must cite a profile line, a decomp file:line, or a documented design. This document collects the
measurements, the candidates, and (at the end) the proposal with its reviews.

## The measurements

Two sampler captures of the same kind of scene (`build/prof.samples`, `build/prof_grass.samples`,
2,000 samples each), plus the 5-second `[dk]` lines around them.

Frame: **36 ms** (27.8-28.5 fps), 6,800-7,200 draws. Per-thread:

| thread | core | run | what it means |
|---|---|---:|---|
| game main | 1 | 96-98% | the limiter: ~35 ms of work per frame |
| render | 2 | busy 743-817 ms/s | 27-29 ms busy, **19-24% idle** |
| sead workers | 2 | 23% | they share the render core |
| audio (JAS/AX), update_ubo | 0 | ~40% core | core 0 has slack |

Core 3 is not granted by the launcher's NPDM, so there is no fourth core to move work to.

### The main thread (the limiter), by self time

| | % | ms/frame |
|---|---:|---:|
| the game's own recompiled code | 77-79 | ~28 |
| sead worker spin (`drainWorkerQueues`) | 7.6 | 2.7 |
| the MEM2 write-backs (`svcStoreProcessDataCache`) | 3.2 | 1.15 |
| `memmove` (mostly the display-list range copy, then staging) | 2.4 | 0.86 |
| `gx2::emit` (staging 40k commands) | 1.5 | 0.54 |
| condvar/lock waits (`svcWaitProcessWideKeyAtomic`, `svcArbitrateLock`) | 3.0 | 1.1 |
| `dedupe`/`introsort` of the submitted-uniform ranges | 1.3 | 0.5 |

Guest 32-bit loads (`ppc.h` `ld32`, inlined everywhere) are **22%** of this thread on their own; stores
(`st32`) 4%.

### The render thread, by self time

| | % | ms/frame |
|---|---:|---:|
| idle (waiting for the game thread) | 19-24 | 5-6 |
| `gx2::apply_regs` | 11 | 3.2 |
| `pack_uniforms_cached` (the ufBlock pack) | 10 | 2.9 |
| `draw_impl` | 8 | 2.3 |
| `memmove` (`shadow_flush` span copy, `stream_upload`, `gather_state`) | 4.5 | 1.3 |
| the cache write-backs (libnx syscall) | 5.8 | 1.7 |
| `execute`, `alu_continue`, thread-local reads | 3 / 3 / 2.4 | 0.85 / 0.85 / 0.7 |

## The budget

30 fps needs **2.1-3 ms** less on the main thread (or a change that stops the frame being limited by
it). The port owns roughly **3 ms** there (write-backs 1.15, range copy 0.86, staging 0.54, part of the
waits); the game owns the rest (~28 ms of its own code plus its worker spin). The render thread is not
the limiter and has 5-6 ms of slack per frame.

That arithmetic is the reason the proposal cannot be a single micro-optimization: it has to either take
most of the port's 3 ms, or reduce the game's own cost, or change what limits the frame.

## Candidates

(filled in from the three investigations: the recompiler's codegen, the hot game functions, the
threading and scheduling)

### A. The recompiler's codegen

Instruction mix of the main thread's game-code samples (3,066): guest memory 41.4% (the game's real
work - `ldr w,[x28,w,uxtw]` + one `rev`, already optimal), `Cpu` register-file access 25.1%, host
spills 8.6%, other memory 5%, add/sub 4.2%, FP 3.9%, byte swaps 2.1%. So the one large reducible bucket
is the traffic between host registers and the `Cpu` struct.

| # | change | evidence | est. | risk |
|---|---|---|---:|---|
| 1 | keep callee summaries with mods present (seed only the mod-checked functions as unknown) | `fork_passes.py:472` bails on any mod function; `build/guest-mods/hooks.txt` has exactly 2 (hd-minimap); shipping `build/gen` has **0** `PPC_RELOAD_SKIPPED` vs 31,386 blocks (373,687 reloads) in the mod-less baseline; the whole elision measured **-2.0 to -4.5%** main thread on console (`docs/pgo-progress.md`) | 1.5-3% | medium |
| 2 | fuse compare -> branch (drop the CR store when only the next branch reads it) | `crlive.py` always keeps the writer; 84,754 of 119,364 masked CR writers are immediately followed by a branch reading their field; example verified in `code_hot_000.c` (`027BF954`: `crl_set_s_m(...); if (!cr1)`), and the dead-store case (`0200AF6C` -> `L_0200AFA8` overwrites cr0) | 1-2% | medium |
| 3 | `ppc_fctiwz`: clamp + cast instead of the branch chain | `ppc.h:549-556`; 3,380 uses; 1.5% of samples at it; 10 ARM64 instructions and 3 branches -> ~4 | 0.5-0.9% | low |
| 4 | keep CR bits (and XER.CA) in locals in non-leaf functions | `leaflocal.py:191-388` localises only r[]/f[]; 87 CR ops of 1,786 instructions in one hot function; 20,284 `c->xer_ca` mentions | 0.5-1.5% | medium |
| 5 | elide callee-saved stores at `PPC_ICALL` | `leaflocal.py:342`: every non-plain call uses `wb(d)`, only direct calls `wb_saved`; 14,965 ICALL blocks, 38,353 callee-saved stores, none elided | 0.3-0.6% | medium-low |
| 6 | drop `PPC_ENTER` from inline leaf copies | 765 copies, all with it, 3,637 call sites; the caller already checked | 0.2-0.5% | medium |

Checked and not worth targeting: `PPC_LOOP` (compiled with/without: locals are not spilled),
`round25` (already eliminated, 1,738 left), guest load/store codegen, and PGO (the largest measured
lever at -5-6%, but off in player builds by design).

### B. The hot game functions (against the decompilation)

Report of a full read of the top functions in `decomp/wwhd_src`, cross-checked with the generated C in
`build/gen/code_hot_000.c`. Shares are main-thread self samples.

| function | share | cost source (proven) | port-side handle |
|---|---:|---|---|
| `drainWorkerQueues` 02759564 | 7.6% | the poll loop: 10 guest loads + 1 virtual `mTotal` call per iteration, on the line the workers lock | none hooked; see C |
| `GroundCrossGrpRp` 0200B380 | 2.2% | per group: a virtual dispatch that almost always returns 0, three out-of-line AABB helpers, call scaffolding | none |
| `setLightTevColorType` 02562F5C | 1.5% | per material: 5-7 virtual Tev calls, 8-11 `dKy_getEnvlight` calls; the view copy and both `PSMTXMultVec`s are loop-invariant | hooked (`hooks_lighting.cpp`, 2026-12-16) |
| `RenderFrameEnvironment::update` 027FDA54 | 1.5% | 11 indirect calls per call; the selected object and match result are identical for every model in a frame | a site hook exists (@027FDF78) |
| `kankyo_color_ratio_set` 02555E5C | 1.3% | three separate calls to a 3-instruction helper, three `ftoi` | hooked (`hooks_lighting.cpp`, 2026-12-16) |
| `dCcMassS_MngNative::Chk` 025170D8 | 1.3% | exact cross math over <= 7 objects; no per-frame redundancy visible | none |
| `WallCorrectGrpRp` 024F3498 | 1.2% | group descent + polygon tests | none |
| `LayoutPane::updateMatrix` 028766CC | 1.2% | 202 `to_single` conversions; the port's hook re-parses pane names and touches a mutex+map per root child | hooked (aspect.cpp) |
| `JPADrawExecStripeCross::exec` 02835A20 | 1.1% | two 14,976-byte GPU-pool clears (3,744 stores each), the first before the hidden test | none |
| `ShapePacket::submitShape` 027F16E8 | 1.1% | per-draw J3D bind chain, 6-7k draws a frame | the native J3D description exists only in the decomp build |

Verified here: `PPC_LOOP()` is a memory clobber (`runtime/include/ppc.h:243`) emitted at every back
edge (14,652 sites in `build/gen`), so a poll loop like the worker drain reloads everything each
iteration; no hooks file contains `02758B00` or `02759564`; the decomp build's `port_hooks.h:56` records
the `JobQueue::clear` lost-job race (a stale worker `mNext` makes the next frame's job never taken and
the drain spin) with a lock fix that the shipping build does not have.

### C. Threads and scheduling

Full map of every thread, its emulated core, host mask, priority and run share is in the investigation;
the essentials, re-verified in the code:

- The render thread is pinned to core 2 at host priority 0x2C (`gx2_core.cpp:857-866`); guest threads
  run at 0x3B; audio and `update_ubo` are boosted to 0x2B (`threads.cpp:1000-1003`). So on core 2 the
  sead workers (0x3B) always lose to the render thread, and on core 0 they always lose to audio and
  `update_ubo`. Their measured 23% run share is consistent with running only in other threads' gaps.
- Core 3 is not in the process's core mask, so the documented `guestcore3` gain (+1.9% fps, main thread
  34.17 -> 33.47 ms at Outset village, `docs/guest-core3-plan.md:38`) is not available on this console.
  The analogous untested move: emulated-core-2 threads preferring **core 0** (35-40% busy) instead.
- Deferred receiver wakes (`WWHD_DEFER_WAKES`, on): a send to a sleeping receiver only marks the queue;
  the 500 us scheduler tick (cores 0/2) or a thread about to block delivers the wake
  (`threads.cpp:1781-1828`, `:1888-1901`). The main thread spins in the worker drain without ever
  blocking, so a job sent to a sleeping worker can start up to 500 us late, every batch.
- `WWHD_MSGQ_FAST` (the cheaper wake path and the receivers' short nap) is **OFF in the shipping build**
  (`build/switch-dk/CMakeCache.txt`), though the decomp fast build measured it at -0.4 to -1.1 ms of
  logic time (CMakeLists.txt:85-95).

### D. A Switch-native rendering pipeline?

The question: replace part or all of the rendering pipeline with a Switch-native implementation that
gives an identical picture. Three levels, and what the survey found:

- **(a) Shader translation** - already native and offline where it matters: DKSH is Maxwell machine
  code precompiled from the sealed template, cached, with background compilation of uncovered
  variants. A hand-written shader library would have to reproduce TEV math bit for bit across a variant
  space the game itself generates (52,000 variants in one 4-hour session). Payoff ~0 fps.
- **(b) Draw submission** - the repo's `native_draw` subsystem (packets, instances, J3D descriptions)
  does this for Vulkan; it is **OFF for the Switch build** (`cmake/Decomp.cmake:225-229`, verified: the
  default is turned off when `WWHD_SWITCH`). It removes render-thread time; its documented
  main-thread gain is small (-0.45 ms per feature on Android). In this scene the render thread is not
  the limiter, so expected 0 to +0.5 fps.
- **(c) The whole pipeline** - a native renderer reading the game's scene data. Only the J3D
  description exists, and the game's draw callbacks are also game logic (culling, animation, material
  animation: the draw half is ~28% of the main thread). It is the only level that could reach 30 fps,
  but it is a rewrite of the game's renderer, not a backend swap, with the entire identity burden
  (TEV, fog, alpha test, texture formats, HUD/dynamic-resolution behaviours, save states, mods,
  captures, lockstep) - and no part of the repo is close to it.

Verdict: **not the path to 30 fps in this scene.** The smallest de-risking step, if it is ever pursued,
is the J3D description in verify-only mode on the Switch build (it keeps every GX2 call and only checks
the description), to measure what share of the draw path it covers without changing a pixel.

### E. The hooking mechanism

How a hook works today: `f_X` is a one-instruction branch to `hook_X`, which is an ordinary C++ frame,
and the game's body is kept as `f_X_orig` - so one hooked call is up to four code locations. In the
shipping build: 225 function hooks and 195 site hooks, 15,891 direct call sites (11% of all).

The cost is on the *caller* side, and it is caused by the hook being an opaque callee, not by the
native code: `calleeregs.py` treats hooked functions as "unknown" (all volatile registers), so around
each hooked call the generated code writes back every dirty register and reloads every used volatile one
- measured over `build/gen`: 12.2 stores and 23.3 reloads per hooked call against 6.2/17.2 for ordinary
calls, 3.57 callee-saved stores against 0.79, and an `lr` store at **every** hooked call (ordinary calls
use `PPC_SET_LR`, a no-op on the Switch). The regression figure 1.50 vs 0.61 ms is not in the checkout,
so it must be reproduced before it is used as a verdict.

What the code offers, ranked (functionality unchanged in all but the last):

| design | what changes | fixes the regression | risk |
|---|---|---|---|
| **declared hook ABI** | each hook declares reads/writes/calls-original; `calleeregs` uses the declaration instead of "unknown" | mostly - the caller spill shrinks to the truth; the hook frame remains | low-medium |
| deciding entry site / inline body | `if (site_X(c)) return;` at entry (no spill at all, callers untouched), or the native body emitted into `f_X` with `f_X_orig` kept | yes for simple hooks | medium |
| `-Wl,--wrap=f_X` | link-time alias, no extra frame | yes for pure functions (proven: `dComIfGp_get` 2.00% -> 0.33% of the main thread, +1.3% on the night route; later reverted as +0.1 fps over the passes) | low |
| partial-block hook / entry-exit trampoline | resume ABI | no for tiny functions | high |

One interaction matters for A1: guest mods currently switch the callee summaries off for the whole
program (`fork_passes.py:472`), so the same fix (seed only the mod-checked functions as unknown) also
restores the elision that hooks cost.

## The proposal

Moved to its own document, reviewed twice: docs/proposal-30fps.md.
