# The submission side: moving the game thread's per-frame work to the render thread

Design, 2026-12-09 (late), for the last ~1.5 ms in the 30 fps scene. Every number here comes from the profiles in
`docs/findings-30fps.md`; every code reference was checked in this tree; the decompilation references are
`decomp/wwhd_src`.

## Why this, and not another micro-optimization

Nine changes were measured tonight. The three that removed main-thread *self time* by 0.9-1.3 ms each (the
submitted-uniform ranges memo, the DrawDone deferral, the MEM2 write-backs) moved fps by **zero**; the one that moved
fps (step 1 of `docs/proposal-30fps.md`) also shortened the work the game thread *waits for*. The frame is
~34.5-35 ms with the main thread at 97-98% and the render thread at 743-749 ms/s of a ~35 ms frame: ~5-6 ms idle on
the render side.

So the frame is bound by a chain, not by a sum of self times, and the leftover main-thread work that feeds that chain
is the submission side: what the game thread does *per GX2 call* to hand work to the renderer.

One correction, from the D2' analysis below: that is not a law of nature. The MEM2 experiment that removed 1.15 ms
also put a global spinlock between the two threads (taken ~4,600 times a frame), i.e. it spent roughly the win it
removed. What the three neutral results really prove is that a self-time removal only counts if it is free of a new
synchronisation or a new stall - which is why D2' is designed without either.

## What the game thread spends on submission (measured)

| item | share of the main thread | ms/frame |
|---|---:|---:|
| `gx2::emit` - staging a command | 1.30% | 0.45 |
| `memmove` - 44 of 49 samples from `GX2DirectCallDisplayList` (`Snapshot::build`'s byte copies) | 2.45% | 0.85 |
| `submitted::publish` + `dedupe`/`introsort` | ~1.0% | 0.35 |
| the flush marking (after the MEM2 experiment, reverted) | 3.19% | 1.15 |
| **total** | | **~1.6-2.8** |

The render thread runs at 743-749 ms/s with 5-6 ms idle per frame.

## How the submission works today (verified in the code)

1. Every GX2 call the game makes is an HLE function running **on the game thread** (`HLE(gx2, GX2DrawEx)` and
   friends, `runtime/src/gx2/gx2_core.cpp`). The recompiler turns each guest call into `imp_gx2_*` (`tools/recomp`,
   the import table), so this is a host call per GX2 call, thousands per frame.
2. `emit(op, payload, n)` (`gx2_core.cpp:1218`) either records into the active display list, or - outside a
   recording - copies the command into the thread's **staging buffer** (`Staging::words`, `stage_regs` merges
   register writes into the last command).
3. `publish_staged()` (`:986`) **copies** the staging buffer into the shared queue (`g_q_pending.insert(...)`) under
   `g_q_mutex`, then clears it. That is a second copy of the same words.
4. `GX2CallDisplayList`/`GX2DirectCallDisplayList` → `call_display_list` → `submit_snapshot` (`:771`) which, per call,
   looks the list up in `DisplayListIndex` and calls `Snapshot::build` to **copy the bytes** of every uniform block
   the list binds. `submitted_uniforms.h` states why this happens here: the snapshot must hold the bytes *as
   submitted*, because the game may rewrite the block memory before the render thread consumes the commands
   (the blocks are guest memory rewritten by the game's own code, not by the port).
5. The render thread (`start_render_thread`, `:855`) drains the queue: `execute` → `apply_regs` → `draw_impl`.

So the two costs that are *pure port overhead* are the **staging copy** (2) and the **publish copy** (3), and the
third - the snapshot bytes (4) - is the one with a semantic reason to be where it is. The display-list *recording*
itself (`GX2BeginDisplayList`/`EndDisplayList` writing into guest memory) is the game's own code: the decompilation
shows it in `agl/` and `d/actor/*` (`d_a_mant.cpp`, `d_a_pirate_flag.cpp`, `d_a_hookshot_shape.cpp`, ...), i.e. guest
work the port cannot move (it runs as recompiled code on the game thread).

## Design

### D1 - hand the staging buffer over instead of copying it - IMPLEMENTED 2026-12-09, measured

`publish_staged` copied `Staging::words` into `g_q_pending` under `g_q_mutex`. The staging buffer is per-thread
(`t_stage`), so the copy existed only because the queue was one flat vector. The queue is now a list of **buffers**:
`g_q_queue` (published), `g_q_work` (the render thread executes them), `g_q_free` (cleared, reusable). A thread that
publishes moves its buffer into the queue and takes a recycled one back; the render thread swaps the whole queue out
and executes buffer by buffer (a command never spans two buffers, so the stream is identical). Every buffer has
exactly one owner at a time; no vector is ever shared or swapped between threads.

- **The first attempt (a `swap` into the flat queue) crashed at boot with a heap corruption**, and the real cause was
  not the swap: `stage_regs` held the command header as a *reference* across `s.words.insert(...)` /
  `push_back(...)` and wrote the extended header through it afterwards. That is a dangling write whenever the insert
  reallocates, and it never fired before only because the staging vector was `reserve()`d for 2048 words once and
  then reused for ever. The swap handed the stage a recycled, small buffer, the first block reallocated, and the stale
  write corrupted the heap (the log's `free` inside `std::allocator<unsigned int>::deallocate` from `gx2::set_reg` is
  where it surfaced, not the cause). `stage_regs` now re-indexes the header after the insert/push_back, with bounds
  checks on `s.last`.
- The staging buffer is reserved to 2048 words after every publish (outside the queue's mutex), so a block being
  filled never reallocates - the invariant `stage_regs` relies on is explicit now instead of accidental.
- **Measured on the console (sea scene, ~7,070 draws): 28.6-28.9 fps, 4.92 us/draw**, against 4.99-5.01 us/draw for
  the build before it. About +1%, i.e. at the edge of the noise, and consistent with the night's lesson that removals
  of main-thread self time are largely absorbed. It stays because it also takes a memcpy of every staged block out of
  the queue's critical section (the render and the game thread contended for that mutex).
- Verification: ~5 minutes in the sea scene, no `corrupt display list command` line, no crash, and the same draw count
  per frame as before (7,053-7,130) - a lost or duplicated buffer would break that first.

### D2 - copy the snapshot bytes on the render thread - DISPROVED, REVERTED

`Snapshot::build` copies up to 64 KiB per block per list call, on the game thread. The render thread could do it when
it reaches the `OP_CALL` - the commands and the block addresses travel with it - **if** the block ranges are not
rewritten between the call and the render thread's read.

The scene shows that this is exactly what happens, so the deferral was unsound; it was implemented behind
`WWHD_DK_DEFER_SNAPSHOT` to be provable, measured against, and has now been **removed from the tree**:

- The game binds the **same** uniform block address again and again within one frame, rewriting it between calls -
  J3D's per-shape and per-material blocks. A read at `OP_CALL` execution therefore sees whatever the game wrote
  *last*, not what it submitted, and every draw of a batch would take the last one's uniforms (wrong matrices and
  colours, not a crash).
- Only the frame boundary is protected: `GX2DrawDone` (`gx2_core.cpp`, `render_sync(kSyncDrawDone)`) waits until the
  render thread has executed everything queued, so the race lives inside one frame, and it is wide (the render thread
  runs 745 ms/s, i.e. it lags the game thread by milliseconds).
- The port cannot fall back: by the time a rewrite is noticed (a flush of the range, `switch_cache.h`), the submitted
  bytes are gone.

So the 0.85 ms of `memmove` is not removable by moving the read; it would need a *proof that the bytes did not
change*, and the block reuse above is the proof that they usually did.

### D2' - the replacement: batch the MEM2 write-backs off the limiter - IMPLEMENTED 2026-12-09, measured

> **Result.** Implemented and deployed: 2,700 flush syscalls a frame became **327** (2,545 KiB written back, 1,596 KiB
> of it gap bytes, 0 fallbacks, 0 skipped). The game thread's `svcStoreProcessDataCache` went from **3.27% to 0.00%**
> of the limiter's samples - and fps did not move (4.93 us/draw against 4.92 before). The reason is in the same
> profile: `drainWorkerQueues` went **2.27% -> 6.61%** and `svcWaitProcessWideKeyAtomic` **1.92% -> 4.07%**. The 1.15 ms
> the game thread no longer spends in the kernel went, almost exactly, into *waiting for the sead workers*. That is
> the decisive measurement of the whole night, and it is written up as **D4** below.
>
> The change stays: it is not on the critical path *today*, but the frame is bound by the workers, and once their
> round trip is short enough the game thread's own work (this 1.15 ms among it) becomes the limiter again - so this is
> the queued payoff, not a dead one. Its cost side is visible and acceptable: the render thread went 745 -> 767 ms/s
> (the merged write-back bytes and the sort, on the thread with idle time).

**Target.** The single largest *port* item left on the limiter, from the current profile (`build/prof_ownq.samples`,
game thread, sea scene at 28.6-28.9 fps):

| item | self share | ms/frame | what it is |
|---|---:|---:|---|
| `svcStoreProcessDataCache` | 3.27% | 1.15 | one kernel call per `DCFlushRange`/`DCStoreRange`/`GX2Invalidate`: ~2,700 a frame, ~0.4 KiB each |
| `memmove` | 2.57% | 0.85 | `Snapshot::build` (D2's target - now disproved) |
| `gx2::emit` | 1.35% | 0.45 | staging one command per GX2 call |
| `introsort` (dedupe) | 0.80% | 0.28 | the submitted-uniform ranges |
| `svcWaitProcessWideKeyAtomic` | 1.92% | 0.67 | the main thread's waits |

The flushes are the only item here that is pure overhead of the port: the game is telling the Wii U's GPU "this memory
is yours now", and the port turns each one into a syscall *while the main thread is the bottleneck* (core 1 is at 98%,
the render thread has 5-9 ms idle a frame).

**Why the first attempt at this was neutral, and what changed.** The 2026-12-09 experiment (mark on flush, clean at
`import_range`) removed *all* 2,700 syscalls and moved fps by zero. Its confound was in its mechanism: it put a
**global spinlock** between the game thread (2,700 acquisitions a frame) and the render thread (~1,900 more, one per
import), so 4,600 acquisitions of one cache line between two cores replaced the syscalls with serialised cache-line
ping-pong - about the same 1 ms. Its trigger was also wrong: it cleaned only ranges an import happened to touch, which
in this scene was *none*, so the write-back stopped happening at all (sound only by luck of what the GPU reads
directly).

This design keeps both properties that made the last one fail out of it: **no lock** and **every flushed range is
still cleaned**.

**Design.** Implemented in `platform/switch_cache.{h,cpp}` (`record_flushed` / `clean_flushed` /
`set_batching` / `set_render_thread`):

1. On the flush (`coreinit_mem.cpp`'s four HLEs, and `import_clean` in `gfx/deko/memory.cpp`), the calling thread
   **records** the range instead of cleaning it: a ticket from one `fetch_add`, the range into the slot, one release
   store that publishes it. No lock, no spinning, nothing the render thread writes.
2. The render thread, **at the start of every chunk** (`render_thread_main`, after the queue swap and before
   `execute`), drains the published tickets, sorts the ranges by address and issues **one `clean` per merged span**.
3. **Ordering proof** (why it is sound rather than lucky): the game flushes a range *before* it stages the command
   whose GPU read depends on it. The mark is published before that staging, the staging is published later, and the
   render thread takes the chunk under `g_q_mutex` (release/acquire) - so a chunk that contains the dependent command
   always sees that mark, and cleaning at its start is before the GPU can read the range for it.
4. **Never loses a range**: the ring is a fixed 16 Ki tickets; a producer that finds it full writes its own range back
   synchronously (exactly the old behaviour), and such a ticket leaves a hole that the drain skips once the ring has
   turned a full cycle past it (that range was already written back). Batching is off unless a render thread is
   draining (`set_batching`), and a thread that drains never records (`set_render_thread`, for the surfaces invalidate
   path that runs while a chunk is being executed).
5. **The merge distance is chosen from data, not taste.** The `[mem]` line prints the same marks merged at several
   distances; the measured curve (sea scene, per frame) is:

   | merge gap | kernel calls | KiB written back |
   |---|---:|---:|
   | 0 (none) | 2,673 | 1,021 |
   | 1 KiB | 579 | 2,054 |
   | 4 KiB | 330 | 2,595 |
   | 16 KiB | 73 | 4,280 |

   At ~0.4 us a call (measured: 2,700 calls = 1.15 ms) against ~15.6 GB/s of write-back (the start-up import cleans
   1024 MiB in 68.4 ms, so a KiB of gap costs 0.065 us), 4 KiB is the knee: ~0.30 ms of calls + bytes against
   ~1.14 ms unmerged. 16 KiB buys 257 fewer calls for 1.7 MiB more write-back - a loss.

**What this measurement proved.** See D4.

### D3 - skip repeated snapshot copies of an unchanged list (bounded, verifiable)

A list that is called many times within one frame (the `GX2DirectCallDisplayList` callers do) is snapshotted per
call. The bytes are identical unless the game rewrote a block in between. A per-frame memo of the *bytes* keyed by
(publish serial, block addr, size) would skip the repeats - but it is only safe with the same pinning guarantee as
D2, so it inherits D2's risk. Not recommended before D2 is proven (and per the note above, D2's premise does not hold
in this scene).

### D4 - the limiter is the sead worker round trip (measured 2026-12-09, from D2')

The D2' result is the cleanest experiment of the night, because the change is *provably* off the critical path now and
the freed time shows up somewhere else in the same profile:

| game thread, self | before D2' | after D2' | delta |
|---|---:|---:|---:|
| `svcStoreProcessDataCache` (the flushes) | 3.27% | **0.00%** | -1.15 ms |
| `drainWorkerQueues` (the spin waiting for jobs) | 2.27% | **6.61%** | +1.51 ms |
| `svcWaitProcessWideKeyAtomic` (blocking waits) | 1.92% | **4.07%** | +0.75 ms |
| frame (us/draw) | 4.92 | 4.93 | unchanged |

So the game thread reaches the worker drain ~1.15 ms earlier and waits there ~2.3 ms longer: **the frame ends when the
sead workers finish their jobs, not when the main thread finishes its own work.** ~3.7 ms of the ~34.8 ms frame is
spent waiting for workers (2.3 ms of spin in `drainWorkerQueues`, 1.4 ms in the wait syscall), and 30 fps needs
1.3 ms less than the current frame.

This is consistent with every earlier result: step 1 of `docs/proposal-30fps.md` (which sped up the *recompiled code*,
including the job bodies the workers run) was the only change that moved fps; the three that removed main-thread work
(the ranges memo, the DrawDone deferral, the flush syscalls) were absorbed by this wait; and render-thread-only
optimisations could not help because the render thread is not the tail either (745-767 ms/s, ~7 ms idle).

**The next change, then, is the worker round trip** (`docs/findings-30fps.md` section C has the map):

1. **Wake latency.** `WWHD_DEFER_WAKES` (on) delivers a send to a sleeping worker only at the 500 us scheduler tick on
   cores 0/2, and the main thread spins in the drain without ever blocking, so it never delivers them early. A job
   batch can therefore start up to 500 us late. `WWHD_MSGQ_FAST` (the cheaper wake path and the receivers' short nap)
   is **off in the shipping build** although the decomp fast build measured it at **-0.4 to -1.1 ms**.
2. **Placement.** The workers are allowed on cores 0 and 2, where they always lose to the boosted threads (render
   0x2C on core 2; audio and `update_ubo` 0x2B on core 0) - core 0 is 33-35% busy and core 2 93%. Section C's
   untested move is exactly this: let emulated-core-2 threads prefer core 0.
3. Either fix is measurable in the same frame: the target is the two numbers above (`drainWorkerQueues` +
   `svcWaitProcessWideKeyAtomic`, 10.7% of the limiter together), and the frame should shrink by whatever the wait
   shrinks by.



### D5 - core 1 in the Outset view: what it does, and the last ~1.7 ms (2026-12-09)

Profile of the current scene after the placement/wake changes (`build/prof_now.samples`, 12 s, 4,676 game-thread
samples, sea at Outset, 30.0 fps at ~3,700 draws - the present's 30 Hz grid, with core 1 at 93%):

**78.3% is the game's own code, spread flat.** There is no hotspot left: the top entry is `GroundCrossGrpRp` at 2.40%,
then `kankyo_color_ratio_set` 1.54%, `LayoutPane::updateMatrix` 1.43%, `setLightTevColorType` 1.26%,
`ShapePacket::submitShape` 1.20%, `dBgW::WallCorrectGrpRp` 1.18%, the J3D model set (`ModelBinding_build`,
`updateLighting`, `calcJoints`, `updateWorldCompensated`) 3.4% together, and a long tail of ~1% functions (the sea's
`daSea_packet_c::execute`/`wave_move`/`drawWave`/`drawVrkumo`, the grass, the HUD). That flatness is the real answer to
"why is core 1 pegged": it is the game's per-frame logic at emulated speed, not one function to fix.

**21.7% is the port and the runtime**, and that is where removable time exists:

| item | self | ms/frame |
|---|---:|---:|
| `svcStoreProcessDataCache` (one syscall per flush, ~2,700 a frame) | 3.04% | 1.00 |
| `memmove` (`Snapshot::build`'s block bytes) | 2.61% | 0.85 |
| `svcWaitProcessWideKeyAtomic` | 1.88% | 0.61 |
| `gx2::emit` (staging a command) | 1.45% | 0.47 |
| `introsort` + `dedupe` (submitted-uniform ranges) | 1.19% | 0.39 |
| `svcArbitrateLock`, `svcSignal`, `lock_try_acquire`, `read_tp`, `dispatch::lookup` | ~1.6% | 0.52 |

**The frame model.** Two views - this one (3,700 draws, 33.3 ms, the vsync grid) and the heavy one (6,900 draws,
35.0 ms) - give **~31 ms fixed + ~0.53 us per draw**. The heavy view's 3,200 extra draws cost ~1.7 ms, i.e. the gap to
30 fps there is ~1.7 ms, and the port's own share on core 1 is 3.9 ms: more than twice the gap. The way to 30 fps is
therefore to take port work off core 1, not to chase the game's code.

**Where the waits are (corrected by the caller data).** `svcWaitProcessWideKeyAtomic` is **1.86% `render_sync`**
(`condvarWaitTimeout < __syscall_cond_wait < gx2::render_sync`) - the game thread waiting for the render thread to
execute what it has queued (the DrawDone/swap sync) - and only 0.02% a guest mutex. All the lock glue together
(`svcArbitrateLock` + `svcSignal` + `lock_try_acquire`) is 1.17% (0.38 ms), of which `lock_spinning` from the message
queues is 0.21%. So **the plan's third item ("the lock glue, ~1 ms") was wrong** and is dropped: there is no contended
port mutex to fix; that wait is the render thread's tail, and the render thread has ~7 ms idle per frame - a latency
chain, not a lock.

**The two items worth doing, in this order:**

1. **The ranges: merge the called lists' runs instead of sorting the concatenation (0.3-0.4 ms).**
   `DisplayListIndex::publish` concatenates the list's own ranges with every called list's published ranges and then
   `dedupe()`s the lot. Each source is already in order (`dedupe` leaves every published list ordered), so the
   concatenation is a *k-way merge*: `std::inplace_merge` over the appended runs is linear-ish where `std::sort` is
   `n log n`. Verified in the code: the in-order fast path added on 2026-12-08 covers only the common case, and the
   lists that call lists are exactly the 0.81% of `introsort` still in the profile. One behaviour fix on the way:
   `dedupe`'s comment promises "one entry per address (the largest size)", but its in-order path returned early
   *without* removing same-address duplicates, so a list binding the same block itself and through a called list copied
   that block twice into the snapshot. The unified path ends in one linear pass that keeps the largest entry per
   address.
2. **The flush syscalls, batched onto the render thread (1.0 ms).** This is D2' above, which was measured neutral
   earlier tonight *while the sead workers were the frame's tail* (their wait was 3.7 ms then). The placement change
   moved them to their own core and that wait is now ~1.5 ms, with core 1 the limiter again - so the same 1.0 ms is on
   the critical path now. The code is written and reviewed (no lock, every range still cleaned, a 16,384-ticket ring
   with a synchronous fallback), so it is a re-application with its own measurement.

Verification for both: a 12 s profile in the same view - item 1 shows as `introsort` leaving the game thread's top
list and item 2 as `svcStoreProcessDataCache` going to 0.00% - plus the fps/draw pair, whose noise tonight has been
±0.2 fps (the draw count drifts between restarts, so the per-draw figure is the comparable one).

**Measured outcome (2026-12-09, evening).** Item 1 is in and pays: `introsort` left the profile and the frame went
**4.91 -> 4.84 us/draw** (-1.4%, ~0.5 ms). Item 2 was re-applied, measured and **reverted again**: the batching worked
(2,700 flushes -> 328 kernel calls, `svcStoreProcessDataCache` 3.34% -> 0.00%) and the frame did not improve - the
1.2 ms came straight back as the worker-drain spin (+1.7%) and `render_sync` waits (+2.2%). Its work is simply not on
the critical path in either direction.

**Who owns core 1 (the `[sched]` report, `WWHD_SCHED_STATS=2`, in the scene):**

    [OliveOperationMgrThread c1 p19 run 0% cpu 0% wait 84%]
    [WorkerMgr/Worker2() c2 p16 run 23% cpu 22% wait 0%]
    [update_ubo c0 p18 run 12% cpu 13% wait 1%]
    [main c1 p16 run 98% cpu 98% wait 0%]

**The main thread runs 98% of core 1 and gets 98% of its CPU** - no background core-1 guest thread is stealing it
(`OliveOperationMgrThread` sits on core 1 but waits 84%; `LayoutResMgr`, the Prepare Thread and `DVDThread A` are below
the report's 2% cut). So core 1 *is* the main thread, and the composition in the table above stands: 79% the game's own
flat code, ~10% the port, ~9.5% waits. The heavy view needs ~2 ms; the port's removable items have now all been
measured and absorbed, so the remaining levers are the **recompiled code's codegen** (the 25% `Cpu` register-file
traffic and 8.6% host spills in the instruction mix are the one large reducible bucket) and, smaller and contained, the
survey's A.4 (CR bits and XER.CA in host locals, 0.5-1.5%) and A.6 (`PPC_ENTER` in inline leaf copies, 0.2-0.5%).

### Recommendation

1. **D1** - done: it was pure port overhead with no semantic question. Measured ~1% (4.92 vs 4.99-5.01 us/draw).
2. **D2** - disproved and reverted: the game reuses the same uniform block within a frame, so a later read cannot see
   what was submitted.
3. **D2'** - implemented and measured: the batching works (2,700 flush calls -> 327, the game thread's
   `svcStoreProcessDataCache` 3.27% -> 0%), fps neutral - because the frame is bound by the sead worker round trip, not
   by the main thread's work. That is **D4** below, and it is the target now: ~3.7 ms of the frame is spent waiting for
   the workers' jobs, and 30 fps needs 1.3 ms.
4. **D5** is the current plan: with the workers on their own core, core 1 is the limiter again and its port share is
   3.9 ms against a ~1.7 ms gap - merge the ranges instead of sorting them (0.3-0.4 ms), then re-apply D2''s batched
   flushes (1.0 ms) now that the worker wait no longer absorbs them.
4. Leave the display-list recording, the register writes and the draw decoding where they are: they are guest work
   or already on the render thread.

## Review against the code (2026-12-09)

Checked while writing this, so the design does not rest on assumptions:

1. `publish_staged` does copy (`g_q_pending.insert(...)`, `gx2_core.cpp:991`) - the premise of D1 is real.
2. The staging buffer is per-thread and reused (`t_stage`, `s.words.clear()`); a move-in queue needs a free list, not
   per-frame allocations.
3. `submit_snapshot` is called per display-list call (`call_display_list`), and `Snapshot::build` copies the block
   bytes with `memcpy` - the `memmove` samples in the profile (44 of 49 on the game thread) are this path.
4. The render thread drains `g_q_pending` under `g_q_mutex` and executes; nothing in the draw path needs the snapshot
   before the `OP_CALL` is executed - the ordering constraint is only the *guest memory contents*, not the draw path.
5. `GX2DirectCallDisplayList`'s callers are the game's own code (`f_027D6EEC` in the recompiled tree; the decomp's
   display-list recorders are in `agl/` and `d/actor/*`), so the list *contents* are guest work and the port only
   snapshots what they bind.
6. The recompiler side adds nothing here: `imp_gx2_*` is a plain host call per guest call; moving work off the game
   thread does not need a recompiler change (unlike the hook ABI work).
7. The one thing this design does **not** explain: why removing 1.2 ms of syscalls and 0.9 ms of copies moved fps by
   zero. The chain effect (the DrawDone waits and the render pipeline absorbing self-time savings) is the open
   question; D1 is worth doing because the submission work is on the *producer* side of that chain, but the expected
   fps is unknown and must be measured, not assumed.

## Compatibility with deko3d (checked before implementing D2)

- **The snapshot bytes never reach deko3d directly.** Every consumer of `submitted_uniform_block` is CPU code on the
  render thread, reading at *record* time and copying into a stream slice: `draw.cpp:519` (`prepare_stage` →
  `stream_guest`), `draw.cpp:1688`/`:1849` (the ufBlock copies) and `shaders_dk.cpp:1890`/`:2098`
  (`pack_uniforms_cached`'s source). deko3d only ever sees the `DkBufExtents`/`DkGpuAddr` of a stream slice that the
  render thread allocated and wrote, so building a snapshot on the render thread would still be earlier than any
  slice that uses it.
- **No deko3d call exists on the game-thread side of submission**: `emit`/`set_reg`/staging in `gx2_core.cpp` contain
  no `dkCmdBuf`/`dkQueue`/`dkMemBlock`, so moving port op words between the two threads touches no deko3d object,
  alignment rule or command-memory accounting.
- Nothing here needs a deko3d feature the port does not already use (no MDI, no indirect draws), so the earlier
  finding that deko3d has no multi-draw is not a constraint - but it also means this design buys producer-side CPU
  time, not GPU time, and its fps is unproven until measured.
