# Proposal: from 27-28 fps to 30 in the heavy scene

Status: **v2, reviewed twice** (both reviews are at the end, with what they changed). The evidence
behind every claim is in `docs/findings-30fps.md`.

## The target and the budget

The scene runs at 27-28 fps: a **36 ms** frame. 30 fps is **33.3 ms**, so the plan must remove
**2.1 ms** - and it plans for ~3 ms so the result is not sitting on the edge.

The main ("game") thread is the limiter: 96-98% run on its own core, core 3 not granted by the
launcher. Its ~35 ms per frame:

| | ms |
|---|---:|
| the game's own recompiled code | ~28 |
| the sead-worker drain spin | ~2.7 |
| port work (MEM2 write-backs 1.15, display-list range copy 0.86, command staging 0.54, range dedupe 0.5) | ~3.0 |
| waits (locks, `GX2DrawDone`) | ~1.1 |

The render thread is busy 27.5-30 ms and idle 5-6 ms per frame: it is not the limiter.

## Why this route and not the others

- **Render-thread work cannot raise fps here.** Repeatedly measured: O1 draw continuations cut 2.4-3.4 ms
  off the render thread and moved fps by 0 (docs/grass-batching-o1-draw-time.md:84-120).
- **A native renderer cannot either, at a sane cost.** The survey (findings section D): the native draw
  path is off on Switch by design and removes render-thread time; a fully native renderer is a rewrite
  of the game's renderer, not a backend swap.
- **Clocks are out** (the owner's rule; the AGENTS.md paragraph).
- **PGO is the largest measured lever and is out of scope by design** (-5.4 to -6.1% main thread,
  `docs/pgo-progress.md:91-95`; off in player builds, issue #90). It is mentioned only because it would
  settle the target if the owner ever turns it on.

What is left is the main thread, and on it: the recompiler's generated code (the game's 28 ms, which
is ours to generate better), the worker spin, and the port's 3 ms.

## The plan

Each step is **one** change, A/B'd alone, with its own verification and rollback. Steps 1-5 carry the
plan; 6 is the margin; 7 is the insurance.

Expected values are main-thread milliseconds; ranges are honest (evidence-backed low, optimistic high).

### 1. Callee summaries with mods present (recompiler)

- **Change**: in `fork_passes.py:472`, instead of switching the callee read/write summaries off for the
  whole program when any mod function exists, seed only the mod-checked functions as unknown.
- **Evidence**: `build/guest-mods/hooks.txt` lists exactly 2 functions (both HD minimap). The shipping
  `build/gen` has **0** `PPC_RELOAD_SKIPPED`; the mod-less baseline has 31,386 blocks with 373,687
  elided reloads and 148,081 fewer stores. The whole write-back elision (A2+B) measured **-2.0 to -4.5%
  main thread** at stock clocks (`docs/pgo-progress.md:67-72`); the volatile half is what is missing.
- **Expected**: 0.5-1.1 ms.
- **Risk**: medium - a mis-summarised callee corrupts a register value.
- **Verify**: offline diff of `build/gen` (reload/stores per function), `WWHD_RECOMP_NONLEAF_CHECK=1`,
  lockstep, then an A/B with the HD minimap active.
- **Rollback**: a one-line revert of the seeding.

### 2. Emulated-core-2 guest threads prefer core 0 when core 3 is absent (scheduling)

- **Change**: a `[dev]` switch (and a debug command, like `guestcore3`) that makes `place_guest_thread`
  give emulated-core-2 threads core 0 instead of core 2. Then the sead workers stop sharing the render
  thread's core.
- **Evidence**: core 2 93% (render thread above every guest thread) vs core 0 35-40%; the workers run
  23%; the same move with a free core gave **+1.9% fps** (`docs/guest-core3-plan.md:38`).
- **Expected**: 0-0.7 ms (the precedent had a free core; core 0 also has audio).
- **Risk**: medium - audio starvation, cache migration.
- **Verify**: `[sched]` per-thread run/wait, `[dk] render thread busy`, fps.
- **Rollback**: the switch.

### 3. Worker wake latency (scheduling)

- **Change**: flush deferred receiver wakes when the main thread is about to spin in the worker drain
  (or exempt worker queues from wake deferral).
- **Evidence**: a send to a sleeping receiver is only marked; the 500 us tick delivers it
  (`threads.cpp:1781-1828`, `:1888-1901`), and the main thread spins meanwhile without ever blocking.
- **Expected**: 0-0.4 ms.
- **Risk**: medium - the deferral exists because waking costs ~20% of main's time in the old profile; too
  many wake syscalls could cost more than they save.
- **Verify**: `[main]` send counters (woken at once / deferred), drain self time in the profile, fps.
- **Rollback**: `WWHD_DEFER_WAKES=1` behaviour restored by the change's own switch.

### 4. Compare-to-branch CR fusion (recompiler)

- **Change**: in the CR liveness pass, when the instruction after a CR writer is a branch reading that
  field and the field is dead after the branch, use the writer's direct condition and drop the store.
- **Evidence**: 119,364 masked CR writers; at least 47,208 (40%) are immediately followed by a branch
  reading them (my strict count) and a liveness scan puts the dead ones at ~76,000. Example verified in
  the generated code.
- **Expected**: 0.2-0.7 ms.
- **Risk**: medium - a wrong deadness decision silently changes a branch.
- **Verify**: `WWHD_RECOMP_CR_CHECK=1` (poisons every dropped bit and aborts on any read), then lockstep.
- **Rollback**: revert the pass.

### 5. Small codegen fixes (recompiler)

- **Change**: (a) `ppc_fctiwz` clamp + cast (provably equivalent for NaN/±inf/±0/denormals);
  (b) callee-saved write-back elision at `PPC_ICALL`; (c) no `PPC_ENTER` in inline leaf copies.
- **Evidence**: fctiwz is 1.5% of the thread at 10 instructions and 3 branches each; 14,965 ICALL blocks
  hold 38,353 callee-saved stores with none elided; 765 inline copies all carry `PPC_ENTER`.
- **Expected**: 0.2-0.5 ms together.
- **Risk**: low (a), medium-low (b: an EABI-breaking target is the only failure mode), medium (c:
  preemption points only).
- **Verify**: a unit test for fctiwz's edge cases, `PPC_ICALL` under `NONLEAF_CHECK`, lockstep.
- **Rollback**: each is independent.

### 6. Margin (only if steps 1-5 measure short)

- CR and XER.CA in locals for non-leaf functions (0.2-0.5 ms; `PPC_CR_CHECK`).
- The aspect hook's early out at 16:9 with no fade/rule (0.1-0.3 ms; the hook is port-owned).
- `WWHD_MSGQ_FAST=ON` (documented -0.4 to -1.1 ms of logic on the phone pair; never on Switch).

### 7. Insurance: fix the hook mechanism, then native mods

- The hook's caller-side cost is the "unknown callee" spill: 12.2 stores + 23.3 reloads per hooked call
  against 6.2/17.2 for ordinary calls, plus a callee-saved and LR store every time.
- **Declared hook ABI** (each hook declares reads/writes/calls-original, validated by scanning its
  source) recovers most of it without changing any interface; then inline bodies or a deciding entry
  site for simple hooks. Proven precedent for the idea: a `--wrap` alias of one getter took it from
  2.00% to 0.33% of the main thread.
- Only then are the B-section mods (the lighting-loop hoist, 0.5-0.8 ms; the collision-group descent,
  0.4-0.8 ms) worth doing, because their callers stop paying the unknown-callee price.

## Decision points

- After 1-3: if they sum to < 1.5 ms, go to 6 and prepare 7.
- After 1-5: if < 2.1 ms, do 6.
- After 6: if still < 2.1 ms, the target needs 7 or PGO - and 7 needs the hook work first.

## What would falsify the proposal

- Step 1 measuring under 0.5 ms (the documented elision cap would then not apply to today's code).
- Steps 2-3 measuring 0 or negative (the spin would not be worker-latency-bound).
- The main thread turning out to be vsync-waiting rather than compute-bound on the next console
  session (the earlier frame-time capture had a large vsync wait; the latest profile has ~3% waits).

## Implementation log (2026-12-09, console)- **Step 1 (callee summaries with mods) - in, measured.** The shipping build elided nothing
  (`PPC_RELOAD_SKIPPED` 0) because two minimap functions switched the summaries off for all 39,713
  functions. With them seeded as unknown: 39,713 summaries, 33% of dirty volatile stores and 31,401
  read-backs elided. On the scene: **28.7 fps (status monitor 29) against 27.4-28.5 before, render thread
  724 ms/s against 743-767, frame ~34.8 ms against 36.** The profile shows why it gained more than the
  register traffic: `drainWorkerQueues` (7.57%, the main thread's top item) **left the top 14** - the
  sead workers execute game code too, so the elision shortened the work the main thread waits for.
- **Step 5a (fctiwz clamp+cast) - in.** Verified identical to the old branch chain on 23 edge cases
  (NaN, ±inf, ±0, denormals, overflow).
- **Step 2 (compare -> branch fusion) - implemented, validated, enabled, measured.** 38,471 fused
  branches; **28.8-29.0 fps** at 6,927 draws (the frame ~34.5 ms). The first build that had it crashed
  after the shader cache loaded (bundled with step 5b); the fusion was then validated with a dedicated
  build that keeps the compare store and asserts `fused condition == CR bit` at every fused branch: the
  title screen and ~2 minutes of the scene ran with zero mismatches. Gated by `WWHD_RECOMP_CR_FUSE=1`,
  the validator by `WWHD_RECOMP_CR_VERIFY=1`.
- **Step 5b (callee-saved elision at indirect calls) - reverted as unsound.** An indirect call can reach
  any of the 223 save/restore helpers that deliberately change callee-saved registers (only direct calls
  are excluded from `is_plain`), so the stores are required.
- **Step 3 (worker wake latency) - moot.** With step 1 the worker spin left the profile; the deferred
  wakes deliver at the 500 us tick and no longer show.
- **The submitted-uniform ranges memo - tried, neutral, reverted.** Keeping each list's ranges instead of
  copying them per call changed nothing: normalised by draw count the per-draw cost is identical (4.99 vs
  4.98 us), and `memmove` stayed at ~2.5% - the copy that costs is `Snapshot::build`'s block *bytes*, not
  the ranges.
- **The DrawDone deferral (`WWHD_DRAWOFF=1`, the port's own careful path) - tried, no win in this scene.**
  `svcWaitProcessWideKeyAtomic` stayed at 1.87%, i.e. the waits were not the kind it defers here (the
  linear-buffer/readback conditions), and its bookkeeping added a little. Reverted.
- **Step 7 (declared hook ABI) - mechanism implemented, validated, and its first user measured.**  `tools/recomp/hookabi.py`: a hook declares `// hook-abi: <addr> reads=... writes=... calls=orig|lr=no`
  in its source; the module scans `hook_<addr>` and every Cpu-taking function it calls (three levels,
  pointer calls mark the hook dynamic, which requires `calls=orig`) and **rejects** a declaration that
  covers less than the source mentions, so a declaration can only be too wide. `calleeregs.Summaries`
  takes it (`declared=`), `fork_passes.plain_callees` lets a declared hook whose writes miss the
  callee-saved range act as a plain callee (its callers elide those stores), and the tests are
  `build/test_hookabi.py`. First declaration: `hook_028766CC` (the aspect hook) - `reads=r3 writes=r5
  calls=orig` - accepted by the scan, and its call site now emits `PPC_WB_SAVED(...)` for r30/r31.
  **Finding: the payoff is small where it matters** - `LayoutPane::updateMatrix` is reached through a
  *virtual* call, and an indirect call's callee is unknown by nature, so the declaration only removes
  the two stores at its single direct call site. The mechanism is what the *direct-call* hooks need
  (the survey's `dComIfGp_get`/`kanto_getEnvlight`/`atan2s` experiment), and those are the ones that
  regressed when hooked without it.

Result: **28.8-29.0 fps in the scene, from 27.4-28.5 at the start** (+1-1.5 ms on the limiter). 30 fps
needs ~1.2 ms more; the remaining measured items are the MEM2 write-backs (1.1 ms, inherent to the
zero-copy import), the submission machinery (`emit` + snapshot bytes ~1.2 ms) and the DrawDone waits
(~1.3 ms, which this game's readback pattern forces). The next honest lever is the plan's step 7: the
declared-ABI hook mechanism, which is what makes the game-side mods (lighting-loop hoist 0.5-0.8 ms,
collision descent 0.4-0.8 ms) affordable.

- **The publish-lock shrink (`submitted_uniforms.h`) - in.** The sort/merge/dedupe of a list's ranges moved out
  of the mutex (two short lock takes); `svcArbitrateLock` left the top 10. 7,053-7,101 draws at 28.2-28.6 fps.
- **The MEM2 write-backs (mark at flush, clean at import) - tried, neutral, reverted.** With a page bitmap, the
  scene showed `2,670 flushes marked, 0 written back` (no syscall at all on the limiter: 1.15 ms of
  `svcStoreProcessDataCache` removed) and **28.6 fps at 6,840 draws = 5.11 us/draw**, identical to the builds that
  made 2,700 kernel calls. Third self-time removal absorbed (with the ranges memo and the DrawDone deferral), and
  the second one where the numbers stayed flat to two decimals. Reverted (also because a read path bypassing the
  import would go stale).
- **Submission queue: the staging buffer is handed over instead of copied (D1 of
  `docs/submission-pipeline-design.md`) - in, measured.** `gx2::publish_staged` no longer memcpys every staged block
  into one flat queue under the mutex: the queue is a list of buffers with exactly one owner at a time (staging
  thread -> queue -> render thread -> free list). Two things this exposed, both fixed:
  `stage_regs` wrote the extended command header through a reference taken before a `vector::insert`/`push_back`
  (a dangling write on reallocation - it had never fired because the staging vector was reserved once and reused;
  it corrupted the heap on the first build with recycled buffers, which is the crash the console had), and the
  staging buffer is now explicitly reserved to 2048 words after each publish, outside the queue's mutex.
  Measured in the sea scene: **28.6-28.9 fps at ~7,070 draws = 4.92 us/draw**, against 4.99-5.01 before. About
  +1%: it stays for the memcpy out of the critical section rather than for the fps.
- **The deferred snapshot (D2) - implemented behind `WWHD_DK_DEFER_SNAPSHOT`, disproved, and reverted.** The game
  binds the same uniform block address repeatedly within a frame, rewriting it between calls (J3D's per-shape and
  per-material blocks), so building the snapshot at `OP_CALL` execution would give every draw of a batch the last
  write's uniforms. Only the frame boundary is protected by `GX2DrawDone`.
- **Batched MEM2 write-backs (D2' of `docs/submission-pipeline-design.md`) - in, mechanism verified, fps neutral, and
  it found the limiter.** The flush HLEs now record the range (one ticket, one release store, no lock) and the render
  thread writes the recorded ranges back in merged spans at the start of each chunk, the merge distance chosen from a
  measured curve (4 KiB: 2,700 calls -> 327, 2.5 MiB written back, ~0.30 ms against 1.14). On the limiter
  `svcStoreProcessDataCache` went **3.27% -> 0.00%** and the frame did not move (4.93 vs 4.92 us/draw) - because
  `drainWorkerQueues` went **2.27% -> 6.61%** and `svcWaitProcessWideKeyAtomic` **1.92% -> 4.07%** in the same profile:
  the game thread arrives ~1.15 ms earlier at the worker drain and waits there ~2.3 ms longer. **The frame is bound by
  the sead worker round trip** (3.7 ms of wait, 1.3 ms short of 30 fps), which explains every neutral result tonight.
  The next change is that round trip (`docs/submission-pipeline-design.md` D4): the shipping build has
  `WWHD_MSGQ_FAST` off (measured -0.4 to -1.1 ms in the decomp fast build) and the workers lose to the boosted threads
  on cores 0 and 2.
- **Scheduling round - in** (`docs/core1-wait-plan.md`): `WWHD_MSGQ_FAST` on in every build, the deferred-wake tick at
  200µs, emulated-core-2 guest threads pinned to host core 0. The worker drain fell from 3.7ms of wait to ~1.25ms;
  core 1 is the limiter again.
- **Codegen round - in** (2026-12-10): no `PPC_ENTER` in inlined leaves, post-call reloads clipped to live-out
  registers, and half-granular FP liveness in `calleeregs.py` (reloads in hot code 442,742 → 334,962, stores
  170,549 → 168,427). Settled fixture: **28.85 fps at 7,260 draws (4.774 µs/draw)** against 28.75 at 7,259 before.
  Tried and reverted in the same round: call-free loop-head dump exclusion (no gain), a port-side DrawDone deferral
  (the fence wait went to 0.00ms but fps did not move; the time reappears as vsync sleep), and treating `imp_*` calls
  through the vol path (crash in the Prepare Thread: saved registers may live only in caller locals, and an imp call
  that re-enters guest code reads them from the struct).
- **The fixture**: `tools/switch/scene_bench.py run` (905ms right-stick default) reloads, enters Quest Log 2 by scripted
  presses, waits for the shader queue to drain, and reports the settled median - the first-pass shader translation
  reports are not the scene.
- **PGO (2026-12-10) - 30.00 fps in the fixture.** Retrained on the current tree/gen (26 scenes, 449 .gcda files) and
  built with `WWHD_PGO=USE`: **30.00 fps at 7,234-7,248 draws (4.60 µs/draw)**, twice running, against 28.85 at
  7,260 (4.774) without it. A Windows-built training build initially dumped nothing (backslash gcda names; see
  `docs/pgo.md`); `pgo_switch.cpp` now sanitizes the gcov filenames at dump time and the mangled subdirectories are
  generated by `cmake/SwitchPgo.cmake`. Shipping it to players remains the per-region release-asset work (issue #90).


## Review 1 - the evidence audit (every number against its source)

## The chain, and the design that follows (2026-12-09, after the measurements)

Nine changes were measured on the console tonight. Three of them removed 0.9-1.3 ms of the main thread's *self* time
each (the submitted-uniform ranges memo, the DrawDone deferral, the MEM2 write-backs) and moved fps by **zero**; the
one that moved fps (step 1) also shortened the work the game thread *waits for*. The lesson is in
`docs/submission-pipeline-design.md`, together with what remains: the staging buffer hand-over (done, D1), and then
either the batched MEM2 write-backs (D2', ~1 ms, sound) or, if those measure neutral as well, the worker round trip
(wake latency and core placement, section C of `docs/findings-30fps.md`) - not another self-time micro-optimization.

Where the "absorption" explanation stands after tonight: it is **not** a law. The MEM2 experiment that removed 1.15 ms
and showed nothing also inserted a global spinlock between the two threads, taken ~4,600 times a frame - the size of
the win it removed. D2' is that experiment with the confound designed out, which is why it is worth one more
measurement instead of being filed as neutral.


Re-checked each figure in the plan against its file; what this changed:

1. **The Round B trap**: `docs/pgo-progress.md` opens with a correction that voids its first console
   numbers (non-stock clocks). The -2.0..-4.5% figures are from the later **stock-clock** section
   (`:67-72`), so they are valid - but only those. The proposal cites the stock-clock ones.
2. **CR adjacency**: my own strict count (branch on the very next line) is 47,208 of 119,364 = **40%**,
   not the 71% of the finer liveness scan. The 40% is used as the floor; 71% is the hypothesis.
3. **The +1.9% precedent** was measured moving threads to a *free* core 3, not to core 0. Step 2's
   expected range was widened down to 0 (from 0.5) and it is behind a switch.
4. **The 1.50 vs 0.61 ms hook regression is not in the checkout** - it is context, not evidence. The
   proposal does not rely on it; it relies on the measured per-call spill counts.
5. **The worker-drain "26% inclusive"** figure was not verified; only the 7.6% self figure is used.
6. **The native-pipeline main-thread estimate** (-0.45 ms per feature) is an Android number from the
   changelog: it is a hypothesis, and no part of this plan depends on it.
7. **"The port owns ~3 ms"** counts self time only: the 1.1 ms of waits is listed separately, and the
   worker spin is the game's own code.

## Review 2 - the devil's advocate (try to break it)

1. **Is the main thread really compute-bound?** If it were waiting on vsync, removing work would not raise
   fps. The latest profile shows ~3% waits and 96-98% run; the older frame-time capture had a large vsync
   wait, so this must be rechecked on the next console session before trusting the plan. (Kept as a
   falsification condition.)
2. **Could the render thread become the limiter?** It is busy 27.5-30 ms; a 33.3 ms frame leaves 3-6 ms.
   Marginal but sufficient. The mirror-image failure is known from O1 (render savings -> no fps), so each
   A/B measures **both** threads, not just fps.
3. **Are the percentage estimates inflated?** They are self-time shares converted to savings; the
   conversion assumes the removed instructions are pure cost. For A1 the static diff (12% of reloads,
   11% of stores) and the documented elision cap agree, so the range stands - but the low end is the
   honest default and the plan's median is only ~2.2-2.8 ms, i.e. around the threshold, not safely above.
4. **Can each step even be measured?** `perf_test.py`'s 95% intervals are +-0.1-0.4 fps; single small
   steps are below that. Hence: validate each step offline (generated-code diffs, check builds, lockstep)
   and A/B steps 4-6 together, in one boot set, after 1-3.
5. **What if a recompiler change miscompiles?** Then a whole scene can look subtly wrong, not crash.
   The guards are the check builds (`NONLEAF_CHECK`, `CR_CHECK`), lockstep, and the rule that each
   recompiler change is reverted alone.
6. **Is there a cheaper 2 ms anywhere else?** PGO is the only lever measured at that size, and it is off
   by the owner's design. The native renderer costs orders of magnitude more. So no - unless the
   owner chooses PGO.

Verdict after both reviews: the plan is the best-evidenced path in the tree, its median lands on the
target, and its weak points (steps 2-3, and the estimates' high ends) are exactly the ones behind
switches or scheduled for A/B.

## Follow-up log (2026-12-16)

The measured follow-up (points 1-9 in `docs/recomp-optimization-opportunities.md`) kept hot
`thread_local` removal + runtime `-O3` (~+1.4%), extended CR compare→branch fusion (~+1.5% over
`tls-o3`), the native lighting hooks (`setLightTevColorType` + `kankyo_color_ratio_set`, ~+1.2%
over `crfuse`) and the full call-count hot-list/per-function inline-cap refresh (~+1.2% over
`lighting2`); LTO, CR locals, a native `GroundCrossGrpRp` hook and point 7 flush deferral
were tested and reverted. Current console build: `build/wl/hotref.nro` (~29.3 fps in the
demanding sea scene, stock clocks). The 2026-12-17 round fixed the profiling tools, tested
the worker scheduling switches, added the aspect fast path, profiled the workers (`best3`)
and fixed the core-2 placement wiring (`best5`, core-0 default restored); no new hotspot
appeared — see the opportunities doc for details.
