# Core 1: the two waits, and what can move to core 0

Plan, 2026-12-09 (evening), for `docs/submission-pipeline-design.md` D4/D5. Every number is from the profiles taken in
the sea scene at 28.1-28.9 fps (`build/prof_merge.samples`, `build/prof_flush2.samples`, 12 s each), the sched report
(`WWHD_SCHED_STATS=2`), and the decompilation (`decomp/wwhd_src`) / recompiler (`tools/recomp`) code as cited.

## The target

The frame is ~35 ms. The game thread (core 1) is the only CPU user that matters:

| core 1, game thread | self | ms/frame |
|---|---:|---:|
| the game's own code (flat: top 2.2%, ~20 functions at ~1%) | 79% | 28.0 |
| port + runtime work | ~10% | 3.5 |
| waits | ~6% | 2.1 |

The waits, with their callers from the profile (each chain unwound to the function that did it):

| wait | share | ms | waits for | code |
|---|---:|---:|---|---|
| `drainWorkerQueues` | 3.61% | 1.26 | sead worker jobs | guest poll loop, `sead::worker_runtime::drainWorkerQueues` (02759564) |
| `svcWaitProcessWideKeyAtomic` | 1.99% | 0.70 | the render thread executing queued commands | 100% `condvarWaitTimeout < __syscall_cond_wait < gx2::render_sync` |
| msgq lock attempts (`__syscall_lock_try_acquire`, `svcArbitrateLock`) | ~1.0% | 0.35 | a receiver holding a queue mutex | `lock_spinning < imp_coreinit_OSSendMessage`, guest mutexes |

Core utilization, from the `[cpu]` line and the sched report: **core 1 main thread `run 98% cpu 98%`** (nothing steals
it: `OliveOperationMgrThread` on core 1 waits 84%, the other core-1 guest threads are idle), **core 0 34-38%**,
**core 2 92-94%**.

Constraints for this plan: **do not add work to core 2** (it is at its limit, and that is why the two earlier
"move the flushes to the render thread" attempts grew the game thread's `render_sync` wait by more than they saved);
no visual or behavioural change; one change at a time, each measured.

## P1 - wake the sead workers immediately (targets the 1.26 ms drain)

**Finding.** sead wakes a worker by *sending it a message*, and the port defers that send:

- `decomp/wwhd_src/sead/JobQueueWorker.cpp`: `start(message)` (0276A928) is
  `gabi::tail_ptr(target, this, message, 1u)` where `target = dispatch()->mWake.mFunction` - comment in place: "the
  worker thread's sendMessage(message, nonBlocking)"; `onMessage` (0276A944) maps message 1 to `mAwaitWake`.
- `decomp/wwhd_src/sead/PoolHeap.cpp`: `WorkerManager::submit` (027591F4) calls `assignWorkerJob` for every core in the
  mask, and `wakeWorker(worker, 1)` (0276A928) is the same message send.
- `runtime/src/threads.cpp`, `HLE(coreinit, OSSendMessage)`: when a receiver is asleep and the queue is **less than half
  full**, the wake is **not** signalled - it is recorded in `g_deferred_wakes` and delivered by the sched tick
  (`flush_deferred_wakes`, `kTickUs` = 200 us since tonight; 500 us before). The comment says why: the main thread's
  ~800 sends a frame to the sound thread each cost a kernel wake (~20% of its time). The worker wakes are **4-8 a
  frame**, not 800.

So a submitted job batch waits up to one tick (200 us) before its worker even starts, and the main thread spins in
`drainWorkerQueues` meanwhile.

**Correction from the decomp (this is what the review is for).** `drainWorkerQueues` (02759564,
`decomp/wwhd_src/sead/WorkerQueueSupport.cpp`) does not wait for the worker to *start*, it waits for it to **finish**:

    for (;;) {
        u32 total = job->mCompleted[0] + job->mCompleted[1] + job->mCompleted[2];
        u32 progress = job->mTable->mTotal(job);          // (a virtual call, every iteration)
        if (total >= progress) break;                     // ← spin until every submitted job is complete
    }

and, for a queue whose core mask has bit 0, before that loop it calls `worker->mTable->mWait(worker)` - the worker's
own await. So the 1.26 ms drain is **start latency + the workers' job CPU time**, and P1 can only remove the first part:
up to one tick per batch, i.e. **0.2-0.6 ms**, not the whole wait. The rest is the job bodies, which run on core 0 as
guest code and only get faster with codegen (or with more worker capacity, which the game decides: it creates two
`WorkerMgr/Worker*()` threads, one on guest core 0 and one on guest core 2, and the port's placement change moved both
to host core 0, where they time-share that core - core 0 is 34% busy, so they have room, but they cannot run *in
parallel with each other*).

**Change.** Mark a queue as "wake immediately" when its receiver parks on it and the receiver is one of the game's
workers, and skip the deferral for those queues in `OSSendMessage`.

- Where: `runtime/src/threads.cpp` - `HQueue` gains `bool wakeNow`; set it in `park_wait`'s message branch
  (`W_MSG_RECV`), where the receiver's name is available (`t_self->guest + osthread::kName`, the same read the
  `[thread] start` line does); test the name against `"WorkerMgr/"` (the two worker threads are
  `WorkerMgr/Worker1()`/`Worker2()` in the log).
- `OSSendMessage`'s gate becomes `wake && !q->wakeNow && g_defer_wakes && ...`.
- Everything else (order, the half-full rule, `WWHD_DEFER_WAKES=0`, the tick) stays.

**Review against the code.** The deferral is only a *delay*: the wake is already guaranteed (`flush_deferred_wakes`
signals `q->notEmpty`), so signalling it at the send cannot lose a message - the receiver re-checks `!q->msgs.empty()`
under `q->m` after every wake, and `receiverWoken` is taken on each check. `park_wait` already knows the receiver, so
the name test costs one read per park (a few hundred a second), not per send. No recompiler change: the guest code
(`JobQueueWorker_l::start`) is unchanged, the port only stops holding its wake back.

**Expected.** 0.2-0.6 ms of the 1.26 ms drain (the start latency only - see the correction above). **Risk:** a handful
of extra kernel wakes a frame (4-8), the same cost the deferral exists to avoid at 800 sends a frame - negligible; if it
shows up, the queue test can be narrowed to the worker threads' exact names.

**Follow-on if the drain does not fall enough:** the remaining wait is the job bodies' CPU time on one host core. Options
then: (a) let the two workers run on two different host cores again (worker of guest core 2 back to host core 2, below
the render thread - it would only use the render thread's gaps, which is why it was moved, so this is a trade), or
(b) codegen. Both are separate decisions, not part of P1.

## P2 - batch the MEM2 write-backs on core 1 (targets 1.0 ms of port work, and it is the *only* way it pays)

**Finding.** 2,700 flushes a frame, each `svcStoreProcessDataCache` ~0.4 us (3.34% of the game thread). The two earlier
attempts moved the clean to the *render thread* and were neutral; the second one measurably grew `render_sync`
(+0.78 ms) because it added 2.5 MiB of write-back and a sort to **core 2**, which has no room.

**Change.** Keep the clean on the **game thread**, but merge the ranges: the flush HLEs record `(addr, size)` in a
per-thread ring (no lock: one `fetch_add` ticket + one release store, already written and reviewed as D2'), and
`publish_staged` drains that ring and issues **one clean per merged span** *before* it takes `g_q_mutex` to hand the
block over.

- Ordering is by construction: the same thread cleans, and it does so before the block that carries the dependent
  command becomes visible to the render thread. This is stronger than the D2' proof (which needed the publish ordering
  argument) and needs no cross-thread ticket.
- Merge distance 4 KiB, measured: 2,673 -> 330 calls for 1,021 -> 2,595 KiB (a call is ~0.4 us, the write-back
  ~15.6 GB/s, so 4 KiB is the knee; 16 KiB buys 257 fewer calls for 1.7 MiB more traffic).
- Where: `runtime/src/platform/switch_cache.{h,cpp}` (the ring + `merge_clean`, kept from tonight's reviewed code),
  `runtime/src/hle/coreinit_mem.cpp` (the four flush HLEs record), `runtime/src/gfx/deko/memory.cpp` (`import_clean`
  records), `runtime/src/gx2/gx2_core.cpp` (`publish_staged` drains; `enqueue`'s publish points are already the natural
  boundaries: 1,024 words, `OP_FLUSH..OP_FENCE`, idle publish, core release).

**Review against the code.** `publish_staged` is called from the staging thread only (`enqueue`, and
`threads.cpp:318` on core release - same thread), so the drain stays single-threaded with the producer. The ring is
multi-producer safe (per-slot `g_ready`), 16 Ki tickets, with a synchronous fallback when full, which is today's
behaviour. No core-2 work at all: the render thread is untouched. No recompiler change.

**Expected.** 1.0 ms -> ~0.15 ms of syscalls, i.e. **~0.85 ms off core 1**. It is the one port item left that is pure
overhead *and* has no other core in its path.

## P3 - the real offload: a flush thread on core 0 (only if P2 is absorbed)

If P2's 0.85 ms disappears into the waits like the earlier removals, the remaining form of the same work is *offload*:
a thread on core 0 (host priority just below the boosted threads, e.g. 0x2D) drains the mark ring and issues the merged
cleans, and the game thread only *waits for its marks to be clean* before publishing a block.

- Handshake: the game thread publishes `marks_pending = head` in the staging block header (or an atomic the render
  thread reads); before `publish_staged` returns, it spins until the flush thread has cleaned at least that ticket. The
  flush thread keeps up trivially (a frame's 1.0 ms of syscalls spread over ~30 publishes = ~30 us each), so the spin is
  expected to be a few microseconds; a timeout falls back to cleaning inline (today's behaviour), so the worst case is
  no gain, never a stall or a stale read.
- Why the handshake is needed at all: the GPU reads MEM2 through the zero-copy import, and the *submission* of the
  command that reads a range happens on the render thread; the clean must be before it. A ticket per publish makes that
  explicit without adding work to core 2 (its check is one atomic load per chunk, not per range).
- Risk: the flush thread can be preempted by audio/`update_ubo` on core 0 (they are 0x2B); the fallback bounds it.

## P4 - the `render_sync` wait (0.70 ms) without touching core 2

The wait is the game thread blocking until the render thread has *executed* the queue up to its fence
(`OP_FENCE` -> `g_fence_done`), which is `GX2DrawDone`'s contract. Nothing can be made faster on core 2, so the only
lever is to stop the game from arriving at the fence while the render thread still has that chunk to do - i.e. **run one
fence deeper**.

- The port already has that machinery: `drawoff::defer_draw_done(lr)` + `drawoff_wait(id)` + `drawoff_fence_done(id)`
  (`runtime/src/mods/drawoff/drawoff.h`), used by `HLE(gx2, GX2DrawDone)` under `#ifdef WWHD_DECOMP_FAST`. It defers the
  wait to the next DrawDone, with a per-site list (only the sites that do not read back afterwards).
- Work needed: compile/enable that path in the shipping build (it is inside the decomp-fast guard), and keep the
  `WWHD_DRAWOFF=1` A/B switch. Note it was measured "no win" at Outset **on 2026-12-09 before the worker waits were
  reduced**, when the frame's tail was the workers, not the render thread; the picture has changed.
- Risk: the game reading GPU-written data back between the deferred DrawDone and the wait - the per-site list is exactly
  what bounds that, and the census mode (`drawoff::g_census`) reports which sites do what.

## P5 - port work on core 1 that is neither a wait nor offloadable: the HUD/aspect hook

`LayoutPane::updateMatrix`'s hook (`runtime/src/aspect.cpp`, `hook_028766CC`, declared
`// hook-abi: 028766CC reads=r3 writes=r5 calls=orig`) runs for **every HUD pane every frame** and does, in the hot
path: `factors`/`hud_factors`, `rule_of(pane)` (a rule lookup), `set_offset` (a `std::mutex` + `std::unordered_map`
find, `g_offsets`), plus `ldf32/stf32` on the pane. The findings measured it at 1.2% self (0.4 ms) and flagged exactly
this ("the port's hook re-parses pane names and touches a mutex+map per root child"). It cannot move off the thread (it
mutates the pane immediately before the original runs), but it can be made cheaper: cache the last
`(pane -> rule/offset/adjustment)` per pane address for the frame, and drop the mutex for the thread that owns the HUD
(the map is only touched again at swap). Not a wait, so it is last - but it is the largest *port* item on core 1 that is
not in the flush or snapshot path.

## Order, measurement, and what would falsify each

1. **P1** (worker wakes) - expected 0.2-0.6 ms. Verification: `drainWorkerQueues` leaving the top of the game thread's
   profile list, `[sched]` showing the workers running sooner after a submit, and µs/draw (draw-count-normalised, since
   the scene drifts between restarts). Falsified if the drain share does not fall: then the wait is the jobs' CPU time,
   not their wake, and the only lever is codegen or worker capacity.
2. **P2** (batched cleans on core 1) - expected 0.85 ms. Verification: `svcStoreProcessDataCache` 3.34% -> ~0.4%, the
   `[mem]` counter showing ~330 calls, and `render_sync`/drain *not* growing (they will if the work lands elsewhere).
3. **P3** (flush thread on core 0) - only as P2's offload form, with the ticket handshake; same verification plus "core
   0 busy" rising by the syscall time.
4. **P4** (defer one fence) - expected up to 0.7 ms. Verification: `render_sync` share falling; falsified if
   `render_sync` does not move or if any readback site misbehaves.
5. **P5** (aspect hook) - expected 0.2-0.4 ms. Verification: `LayoutPane::updateMatrix` self share halving.

Nothing here adds work to core 2. The one thing this plan deliberately does not do is chase the 79% of the frame that is
the game's own code: that is the recompiler's codegen (`Cpu` register traffic 25%, host spills 8.6%), a separate track.

## Measured outcomes, first pass (2026-12-10, on a fixed scene)

The scene is now reproducible: `tools/switch/scene_bench.py run --stick-ms 885` reloads, enters Quest Log 2 (Outset) by
scripted presses, nudges the camera 885 ms to the right from the spawn, and prints mean/median fps, the draw count and
µs/draw from the `[dk]` reports. The fixture lands on **7,058-7,240 draws** and its run-to-run spread is **±2%** (mean
28.03-28.56 fps, µs/draw 4.78-4.86) - far better than the free scene's ±3-5%, so changes above ~3% are resolvable in a
single run.

| change | result |
|---|---|
| **P1** (immediate sead worker wakes) | **out**: its own metric went the wrong way (drain 3.61% -> 5.63%). Both workers now share host core 0, so waking one while the other is mid-job appears to make them trade places |
| **P2** (merged MEM2 write-backs on the publishing thread) | **out**: the mechanism is real (2,771 flushes -> 315 kernel calls, 0 fallbacks) and the frame does not improve - mean 27.80 vs the baseline's 28.03-28.56, median 28.30 vs 28.60-29.60. Third variant of this idea (render thread twice, game thread now), same answer: the flush work is not on the critical path wherever it runs |

So the flush path is closed for good. What remains are the candidates that act on a *wait* (P4) or on the guest code
itself (P5 for port work, codegen for the game's own code).

## Codegen round (2026-12-10, after the Muse verification)

Three recompiler items, measured one build at a time in the fixture above (905 ms stick default now: the heavier
~7,260-draw view):

| change | static effect | measured |
|---|---|---|
| A.6: no `PPC_ENTER` in inlined leaves (`fork_passes.py`) | −765 entry checks in hot code | part of the bundle below |
| reloads clipped to live-out (`leaflocal.py` vol path) | reloads 442,742 → 343,985 in hot+inline files | part of the bundle below |
| FP half-granular liveness (`calleeregs.py`, collapsed back to register masks; unit tests incl. the ps1-after-ps0 case pass) | stores 170,549 → 168,427 | **bundle: 28.85 fps at 7,260 draws, 4.774 µs/draw** (baselines 4.78-4.91) - at the good end, kept |
| call-free loop-head dumps excluded (`leaflocal.py` `heads`) | −810 stores | 27.85 fps at 7,241 draws - **reverted** (no gain; likely register-pressure offset) |
| P4 DrawDone deferral, port-side (`WWHD_DD_DEFER`, fence now / wait at next DrawDone) | `render_sync` wait 0.70 ms → 0.00 ms in `[gx2] render_sync per second` | fps unchanged (the time reappears as vsync sleep) - **reverted** (risk without gain; the decomp build's guarded version remains for that build) - the committed render-thread spin stays |
| imp calls through the vol path (`leaflocal.py`, LI = ARG_MASK) | stores −7,205 | **crashed** (Prepare Thread, bad `ld32` in `f_027BDF7C`): saved registers may live only in caller locals (the plain-call elision), and an imp call that re-enters guest code reads them from the struct - unsound as implemented, **reverted** |

Net state after the codegen round: **28.85 fps at 7,260 draws (4.774 µs/draw)** in the fixture, against 28.75 at
7,259 (4.792) before it. The frame's tail is the chain (worker drain ~1.25 ms, render execution, present grid), and
every removal of main-thread self time is absorbed there.

## PGO (2026-12-10): 30.00 fps in the fixture

Retrained on the current tree/gen (`tools/switch/pgo_train.py`, 26 scenes, 449 .gcda files) and built with
`WWHD_PGO=USE`: **30.00 fps at 7,234-7,248 draws (4.60 µs/draw)**, twice, against 28.85 at 7,260 (4.774) for the
non-PGO build - the game + runtime profile at profiled-layout sizes, main thread 76.4% game code. That is the
~1.2 ms the fixture needed, from block layout/register allocation on the *same* code - which is why it is not
absorbed by the waits: it shortens the job bodies and the submission path the waits wait on.

Getting the dumps off a Windows-built training build took a fix worth recording (also in `docs/pgo.md`): GCC joins
the profile dir to the mangled gcda name with its host separator, a backslash on Windows, and libgcov on this target
cannot create directories (`create_file_directory` is a no-op without TARGET_POSIX_IO) and the FS rejects backslash
paths - so a Windows-built GEN dumps nothing, silently. `pgo_switch.cpp` now rewrites each `gcov_info` filename's
backslashes to slashes before dumping, and `cmake/SwitchPgo.cmake` generates the mangled subdirectory list the
dump needs (`pgo_dirs.h`), created in `prepare_dir`.
