# Xboss0 low-fps (burst) frame: what code runs, where, and how to rework it for Switch/deko3d

Date: 2026-12-19. Status: analysis only (no runtime change in this pass).

This document answers one question from the code side: **what code is actually executed in the
slow Xboss0 frames, on which core, how the pieces interact, and which parts are worth reworking
or replacing with a Switch/deko3d-native pattern?** It uses only measurements and sources already
saved in this repository (nothing was re-run on the console for this page).

## 0. Evidence used (and its limits)

- `docs/xboss0-core-analysis.md`, raw `build/wl/diag_xboss-scene.txt` and
  `build/wl/diag_xboss_session.log`: 1800-frame Xboss0 recording, 60.5 s, 29.73 fps overall, with
  diagnostic env (`WWHD_SYNC_STATS=1`, `WWHD_LOG_FLIP_PACING=1`, `WWHD_SCHED_STATS=2`,
  `WWHD_LOG_SLOW_SWAP=40`). Diagnostics add ~0.7-1.2 ms to main/render, so use this run for
  **draw-bucket correlation, core loads and relative per-phase cost**, not for absolute A/B.
- `build/prof/opt6_hitch_report.txt` (1004 slow frames, median 34 ms, thread sampler all slow
  frames; each thread gets 35,207 samples; 1% of a thread's samples is ~0.35 ms of a 35 ms slow
  frame) and the selected-slow-frame file `build/prof/opt6_hitch_steady.txt`. This is a non-diag
  tree with the hitch profiler on; percentages are shares of slow-frame samples.
- `build/prof/current_xboss0_{game,render,worker2,update_ubo}.txt`,
  `build/prof/opt5b_xboss0_game.txt`, `build/prof/opt6_hitch_*.txt`: per-thread working profiles.
- Sources: `runtime/src/gx2/`, `runtime/src/hooks_*.cpp`, `runtime/src/gfx/deko/`,
  `runtime/src/platform/`, `runtime/src/threads.cpp`.
- Not available as a single clean file: a burst-only thread profile (calm frames and the load
  frames are mixed into the 1004 slow frames). The burst numbers are therefore taken from the
  draw-bucket slices of the saved `diag_xboss` recording: `>= 5000 draws/frame` is the burst
  bucket, `< 4600 draws/frame` is calm.

---

## 1. Executive summary

1. **Xboss0 dips are a JPA particle burst, not a steady load.** Draws ramp from ~4400 to ~5240.
   The `>= 5000` bucket (153 frames) is late in 126/153 frames (82.4%), mean frame interval
   35.7 ms, main CPU 32.4 ms (p95 34.2), render active 31.1 ms (p95 33.1). Each extra ~700-800
   particle draws costs ~5.7 ms main and ~5.2 ms render (~7.5-8 us per extra draw on each core).
2. **In the burst bucket both cores are the wall:** core 1 (game main thread) ~97% of the 33.33 ms
   frame, core 2 (render thread) ~93%. Core 0 is only 52-59% busy (JAS/audio, update_ubo,
   WorkerMgr worker2/worker3, ResMgr), leaving ~40-45% idle — the only safe offload pool if a
   dependency proof exists. Core 3 is not available to the process (process core mask `0x7`).
3. **Every extra particle draw appears on both sides.** On the main thread it is guest JPA code +
   per-particle shader/texture/sampler/fetch/attrib state setters + GX2DrawIndexedEx recorded
   into a display list. On the render thread it is command decoding (`apply_regs_now`), a draw
   that mostly goes through the full `draw_impl` path instead of `alu_continue`, uniform packing
   (`pack_uniforms_cached`), vertex stream upload/binding (`bind_vertex_streams`), and deko3d
   command recording.
4. **The port still pays for the Wii U's "register stream + display list" model everywhere.**
   In a slow frame the log shows ~28k GX2 commands executed on the render thread, ~41k GX2 calls
   recorded into display lists, ~16k single register writes merged into `OP_SET_REG_PAIRS`, 3254
   `pack_uniforms_cached` calls (197 slices + 1010 pushes, 41.6 KiB pushed), and 3089 draws that
   continued via `alu_continue` vs 1335 that fell back to the full path. Rotating those two
   systems toward deko3d (register writes applied in batches, ufBlock updated incrementally,
   continuation covering more state changes, JPA per-particle draws coalesced/native) is where
   the remaining burst margin is.
5. **Biggest render-thread self costs in slow frames (profile shares):**
   `pack_uniforms_cached` 8.0%, `draw_impl` 7.6%, `apply_regs_now` + its 1-word clone 9.7%,
   `memmove` 3.2%, `execute`+`execute_op`+`execute_one`+`bind_vertex_streams`+`alu_continue`
   together ~11.5%, `submitted_uniform_block_held` 2.3%, `prepare_stage` 2.1%, program hashing
   ~2.6%, `svcStoreProcessDataCache` 2.5% (D2' batch drain), `svcSendSyncRequest` 2.8% (deko3d
   submit/present ioctls). Render waits for the game thread in 30.4% of its slow-frame samples.
6. **Biggest main-thread self costs in slow frames:** waits are ~30% (`svcSleepThread` 12.7% =
   vsync, `svcWaitProcessWideKeyAtomic` 9.4% = GX2DrawDone render_sync, `drainWorkerQueues` 8.2%
   = waiting for sead workers), then game + binding work: `call_display_list` 2.5%, `emit` 2.1%,
   JPA per-particle hooks (`hook_02825284` 1.1%, `hook_02832B34` 0.44%, `hook_0282C9D0` 0.34%,
   `hook_02825430` ~0.2%, `hook_027BFE5C` 0.36%, `bind_texture_sampler` 0.54%,
   `jpa_uniform_pair_advance` 0.50%), J3D binding (`ModelBinding_build` 1.1%,
   `ShapePacket::submitShape` 0.65%, `updateLighting` 0.40%), HUD (`LayoutPane::updateMatrix`
   1.03% + hook 0.49%), Magma (`MagmaBall::draw` 0.60%, `prepareRendering` 0.53%), collision
   (`GroundCrossGrpRp` 0.96%, `WallCorrect*` ~1.1%), lighting/sky hooks and helpers.
7. **Do not solve this by moving more work to core 2 or by broad deferrals.** The earlier
   off-thread cache-clean helper corrupted display lists because the game thread was still
   writing the cleaned ranges; the render-thread deferred clean batch (D2') is the known-good
   placement. Broad flush batching was absorbed by worker/render waits. Any core-0 offload needs
   an explicit ordering proof (who may still write the range, and where the dependency command is
   published).

---

## 2. Threads, cores and scheduling (the machine the frame runs on)

### 2.1 Placement (log `[thread] start ... (host core N)`)

| Host core | Threads placed there | Role in an Xboss0 burst frame |
|---|---|---|
| **core 1** | game main thread (`main`, prio 16, affinity `0x2`), plus emulated-core-1 guest threads (Prepare Thread, LayoutResMgr, SaveMgr, DVDThread, NetBossThread, OliveOperationMgr). Only one guest thread of emulated core 1 runs at a time. | Game logic, JPA draw/calc, J3D/Magma/HUD draw calls, GX2 display-list recording and list submission, `GX2Flush`, `GX2DrawDone`, `GX2WaitForVsync`. Pinned alone on core 1; active CPU in burst 32.4 ms of a 35.7 ms frame. |
| **core 2** | GX2 render thread (pinned `0x4`, prio 0x2C from `threads.cpp` / `gx2_core.cpp`). Emulated core-2 guest threads are pinned to core 0 by default (`WWHD_CORE2_HOST`, `host_switch.h`). | Queue wake/spin, D2' cache-clean drain, `execute` command stream, `apply_regs_now`, draw logic (`draw_impl` / `alu_continue`), uniform pack, vertex upload/bind, target/texture resolution, deko3d command recording, submit/present. Active in burst 31.1 ms/frame. |
| **core 0** | emulated-core-0 guest threads + all core-2 guest threads (pinned here): two `WorkerMgr/Worker1()`, two `WorkerMgr/Worker2()`, `update_ubo` (prio 0x2B, boosted above render), JASThread/JAS audio (boosted 0x2B), AX, ResMgrThread/ResMgrPackLoadThread, Audio*Thread, LayoutResMgr etc. | Async game jobs: worker2 (J3D/Magma/grass draw submission), worker3 (JPA particle draw jobs), worker4 mostly idle, update_ubo (J3D material/frame/matrix uniform uploads + cache clean). 52-59% busy in Xboss0 → ~40-45% idle. |
| core 3 | unavailable: process core mask `0x7`, `core3` / `guestcore3` switches cannot create a fourth core. | — |

Scheduling model (`runtime/src/threads.cpp`): each guest thread is a host pthread; a guest thread
runs only while it "holds" its emulated core, with per-emulated-core priority/FIFO scheduling and
preemption at function entry. Host priority for normal guest threads is 0x3B (below the render
thread 0x2C); audio and `update_ubo` are raised to 0x2B. The result in bursts is not a uniform
3-core load — it is a two-core wall (main + render) with a third core doing helper/worker jobs and
idling 40%.

### 2.2 Measured core load in the saved diag run

From `docs/xboss0-core-analysis.md` and `[cpu] cores busy` / `[sched]` lines:

- core 0: 52-59% busy (23% in the quiet title/early load only). Occupants: `update_ubo` ~17-21%,
  `WorkerMgr/Worker2` ~15%, JAS/audio ~10-20% combined, ResMgr/shader helpers.
- core 1: 80-88% average; `>= 5000 draws` bucket main CPU 32.4 ms / frame (+ diagnostics ~1 ms).
  In the `[sched]` lines `main run 80-89%` of wall.
- core 2: 80-88% average; burst render active 31.1 ms / frame.
- In the hitch profile (`opt6_hitch_report.txt`, all slow frames, each thread ~35 samples/frame):
  - worker1: 97.4% `svcWaitProcessWideKeyAtomic` (essentially unused in Xboss0).
  - worker2: 82.5% wait; active ~17.5% (emit 2.6%, `ShapePacket::submitShape` 1.9%,
    `MagmaBall::draw` 0.6%, grass `dGrass_packet_c::draw` 0.5%, plus J3D/render command setup).
  - worker3: 96.2% wait; active ~3.8% (JPA hooks, cache flush, uniform advance).
  - worker4: 99.2% wait (one JPA-ish job occasionally).
  - `update_ubo`: 87.0% wait; active ~13% (`svcStoreProcessDataCache` 4.4%,
    `uploadDirtyMaterialValues` 1.7%, `hook_027FB880` frame values 0.9%, `hook_027FC118`
    material values 0.8%, `uploadPrevious` 0.5%, `executePending` 0.4%, `hook_027FBACC` 0.35%).

---

## 3. One slow Xboss0 frame, chronologically, from the code

### 3.1 Main thread (emulated core 1 ∈ host core 1)

**3.1.1 Game frame / draw building.** The game runs its normal 30 Hz logic + draw step
(`HDGameFramework::procFrame` → `hdGameTask_calc` → `fpcM_Management` / `fpcDw_Execute`,
`dScnPly_Draw`). The visible cost is a flat mix of game functions, not one hotspot:

- **JPA particles (the burst driver).** Per emitter, the game simulates particles and draws them
  through `JPABaseEmitter::calcParticle`, `JPADraw_l::drawHDParticle` /
  `drawAlternateParticle`, `JPADraw` visitor loops, `JPABaseParticle::drawGpu`,
  `finishGpuBuffers`, `setPrmColor`, `JPADrawExecBillBoard::exec`, and the per-shape visitors
  (`JPADrawCalcScaleX::calc`, `JPADrawCalcColorAnmFrameMerge::calc`, `JPADrawCalcAlpha::calc`,
  `JPADrawExecLoadDefaultTexture::exec`, `JPADrawExecRegisterPrmColorAnm::exec`,
  `JPADrawExecCallBack::exec_adjusted`, ...). Native hooks already replace the largest ones in
  `runtime/src/hooks_jpa.cpp` / `hooks_bind.cpp`:
  - `hook_0281FBD8` (`calcParticle`) loops the node list, runs velocity/position/color update
    helpers (`f_028266C0`, `f_02826720`, `f_028268C8`, `f_0282DCBC`, ...) and callback dispatch;
  - `hook_0282D754` / `hook_0282C9D0` walk the particle list, call the draw visitors and
    `f_0282D3A0` per particle;
  - `hook_02832B34` (`JPADrawExecBillBoard::exec`) computes the billboard matrix inverse (cached
    on 12 matrix words), writes the particle vertex corners into the JPA pool buffer
    (`ppc_dcbz` + vertex stores), calls `f_02825158` (`finishGpuBuffers` via
    `hook_02825158`);
  - `hook_02825158` calls `jpa_uniform_pair_advance` (or `f_027FB678`) to swap the particle's
    uniform pair / queue the upload callback, and **defers** the two JPA pool vertex-cache
    ranges with `switchcache::defer_guest(storage, bytes)`;
  - `hook_02825284` (`JPABaseParticle::drawGpu`) binds the particle's shader state
    (`shader->apply` via `call_guest`), then `hook_027FE5B8` (`bindOwned`), and per particle
    loops calling `hook_027BFE5C` (`gl::VertexInputSet::bind`: `fast_set_fetch_shader` +
    `fast_set_attrib_buffer` per buffer) and `imp_gx2_GX2DrawIndexedEx` (`OP_DRAW_INDEXED`).
    `hook_027BE53C` (`bindTextureSampler`) and `bind_texture_sampler` issue texture/sampler
    setters (`fast_set_*_texture`, `fast_set_*_sampler`, border if custom) through
    `set_regs` (the old `set_regs_cached` register-write cache was removed on
    2026-12-20: it caused random hangs, pop-ins and broken textures);
  - `hook_02825430` (`setPrmColor`) scales the color and calls `f_027FC500`
    (`setUniformColor`) to write ALU uniform registers for the particle color;
  - the native wrappers and the guest `shader->apply` / visitor / calc code are called once per
    particle or once per draw pass; the guest `shader->apply` itself is still recompiled guest
    code (and the biggest reason `hook_02825284` is still ~1.1% self on slow frames).
- **Magma boss.** `MagmaBall::prepareRendering`, `MagmaBall::draw`, `MagmaFloor::update/draw`,
  `magmaConvertColor`, material/frame uniform uploads, `setUniformColor` (`027FC500`) and
  `MTXConcat`/`ProjectionProduct::setProduct` helpers. Some of these are executed on worker2
  (draw submission) while the main thread runs `prepareRendering`/uniform work.
- **J3D / models / grass / HUD.** `ShapePacket::submitShape` (worker2 + main),
  `J3DDrawBuffer::drawHead`, `ModelBinding_build` (`027FDA54`), `ModelPacket_update`
  (`027FB678`/`f_027F5018`), `JModel`/`updateLighting`, `hdPartsLyt_c::animate`,
  `LayoutPane::updateMatrix` (`f_028766CC_orig` + `hook_028766CC`, HUD pane matrices),
  `RenderContext_apply`, `RenderState_apply`, `RenderUniformBindEntries::bindMatrix/Material`
  (hooks `027FF88C`/`027FF9C0`), `RenderUniformBindEntries::bindFrame/Scene`
  (`027FF75C`/`027FFB48`).
- **Lighting / sky / environment.** `hook_02562F5C` (`setLightTevColorType`), `hook_02555E5C`
  (`kankyo_color_ratio_set`), `setUniformColor` (`d_kankyo_rain_cloudShadowMove`),
  `MTXConcat`, `drawVrkumo`, `wave_move`, `ProjectionProduct::setProduct`.
- **Collision / physics.** `GroundCrossGrpRp`, `GroundCrossRp`, `WallCorrect`,
  `RwgWallCorrect`, `WallCorrectGrpRp`, `daSea_packet_c::execute`; ~3.6% main in the steady
  profile, included in warm-up/slow frames.
- **Worker submission / wait on main.** Main builds the render-layer jobs and submits them to
  the sead WorkerMgr queue (`WorkerManager::submit` -> `MessageQueue::push` ->
  `coreinit_OSSendMessage`), then drains: `worker_runtime::drainWorkerQueues` (`f_02759564`)
  spins/waits for worker2/worker3 jobs. In slow frames `drainWorkerQueues` is 8.2% (~2.9 ms) of
  main, `OSSendMessage` 0.46% self, `MessageQueue::push` 3.45% inclusive. Main also waits at
  `GX2DrawDone` (`render_sync`: 9.4% `svcWaitProcessWideKeyAtomic`, 8.0% inclusive
  `imp_gx2_GX2DrawDone`) and at `GX2WaitForVsync` (`svcSleepThread` 12.7%, `park_sleep_until`,
  12.8% inclusive `imp_gx2_GX2WaitForVsync`).

**3.1.2 How a GX2 call becomes a command (main and workers).** Every GX2 API is an HLE import
(`runtime/src/gx2/gx2_*.cpp`); guest code calls `imp_gx2_GX2...` -> host C++. There are two
destinations for the command written by `gx2::emit` (`gx2_core.cpp`):

1. **Display-list recording** (`GX2BeginDisplayListEx` ... `GX2EndDisplayList`): the calling
   thread owns a `Recording` slot (`g_recs[]`, `g_rec_owner[]`), commands are written into the
   guest MEM2 list buffer (header `op | n<<8` + payload), with coalescing:
   - `OP_SET_REGS` immediately following a previous `OP_SET_REGS` with contiguous registers is
     extended in place;
   - single-word writes (shader binds and state setters write 10-16 of them one at a time)
     become/appended to `OP_SET_REG_PAIRS` (reg, value pairs).
   The per-thread counts in slow frames: ~41,210 GX2 calls recorded into lists, ~16,214 single
   register writes merged into the preceding command. `GX2EndDisplayList` publishes the list's
   uniform-block ranges and the lists it called into `submitted::DisplayListIndex`:
   `DisplayListIndex::publish` gathers called lists' range vectors, dedupes (small `std::sort`,
   large radix sort `radix_sort_by_addr`), merges sorted runs (`std::inplace_merge`) and stores
   one entry per address (largest size). This is on the game/worker threads and shows up as
   `radix_sort_by_addr` 0.42%, `dedupe`/publish.
2. **Outside a recorded list** (or from worker threads): the thread's staging buffer
   (`Staging`, one per host thread; `stage_regs` performs the same coalescing for
   `OP_SET_REGS`/`OP_SET_REG_PAIRS`) or, for threads whose `current_core() != 1`, directly the
   publish queue under `g_q_mutex`. `publish_staged` moves the staging buffer vector into
   `g_q_queue` and wakes the render thread; the log counts ~8 hand-overs per frame. `GX2Flush`
   is `emit_host(OP_FLUSH)`; `GX2DrawDone` is `emit_host(OP_DRAW_DONE)` followed by
   `render_sync(kSyncDrawDone)` (waits for the render thread to execute a fence).

**3.1.3 Display-list call / snapshot copy.** When the game calls a recorded list
(`GX2CallDisplayList` / `GX2DirectCallDisplayList` -> `call_display_list` in `gx2_core.cpp`):

- if inside another recording, only records `OP_CALL` and adds the callee to `g_rec_calls`;
- otherwise `submit_snapshot(list, size)` looks up the list's uniform-block ranges in
  `DisplayListIndex::blocks`, obtains a free `Snapshot` object, and calls `Snapshot::build`
  (`submitted_uniforms.h`): for every readable range it copies the **current** guest bytes into a
  host buffer (64-byte NEON copies with 2-ahead line prefetch, rounded to 16 + 256-byte tail),
  then `call_display_list` emits `OP_SUBMITTED_UNIFORMS {snapshot*}` + `OP_CALL {list, size}` +
  `OP_SUBMITTED_UNIFORMS {null}`.
- Why it must copy: the Wii U GPU executes the list immediately while the block addresses are
  live; the Switch render thread executes later while the game may already have rewritten the
  same uniform blocks for the next pass/frame. `call_display_list` is 2.5% self on slow frames
  (~0.88 ms) and its `memmove`/copy shows up there; `Snapshot::find_held`/`find` and the dedupe/
  sort on worker2 are separate render-side costs (`submitted_uniform_block_held` 2.3%),
  plus `radix_sort_by_addr` 0.42% on main/worker2. The snapshot must stay on the submitting
  thread because the bytes are only valid at submission time.

**3.1.4 Main-side frame pacing / waits.** Main finishes with `GX2Flush`, `GX2DrawDone`
(waits for render_sync) and `GX2WaitForVsync` (parks to the next 33.3 ms slot unless the frame
is late). In calm frames the main thread has ~2-4 ms of idle/wait slack (`svcSleepThread` ~7% in
calm, `drainWorkerQueues` etc.), which absorbs small CPU savings. In the burst bucket main is
active ~91-97% of the frame, so cuts translate into frame margin (and may also expose the render
thread and GPU as the new tail).

### 3.2 Core 0 worker threads in the same frame

- **worker2 and worker3 (the two sead `WorkerMgr` worker threads that are active in Xboss0;
  tagged `worker2`/`worker3` in creation order in `threads.cpp`).** All worker threads are on
  host core 0 (the `WorkerMgr/Worker2()` instances are emulated-core-2 threads, pinned to host
  core 0 by `core2_prefers_core0()`; `WorkerMgr/Worker1()` instances are emulated-core-0).
  - **worker2** is active ~17.5% of slow-frame wall (~6 ms): it runs the J3D/Magma/grass draw
    jobs. It walks the J3D draw buffers and submits shape draws: `ShapePacket::submitShape`
    (1.9% of its samples), `MagmaBall::draw`, `dGrass_packet_c::draw`,
    `J3DDrawBuffer::drawHead`, `RenderState_apply`, `PixelCommandState::bindSamplerStages`,
    `ProgramInstance::bindUniformBlocks`, `IndexedMesh::draw`, layout drawing
    (`LayoutPaneInlines::draw`, `hdIngameUi_c` calls). Each draw calls the same GX2 HLE / native
    hook functions as main and records into a display list or stages commands; its `emit` is
    2.6% of its samples (~0.9 ms), `radix_sort_by_addr` 0.43%, `bind_texture_sampler` 0.37%,
    `hook_027BFE5C` 0.26%, `note_uniform_block_on` 0.22%. It feeds the same `DisplayListIndex` /
    `Snapshot` path; main waits for it in `drainWorkerQueues`.
  - **worker3** is active ~3.8%: JPA particle draw jobs (`hook_02832B34` 0.33%,
    `hook_0282C9D0` 0.21%, `hook_02825430` 0.16%, `hook_02825158` 0.06%, `hook_027FC500`,
    `JPADrawExec...` visitors), plus cache maintenance (`svcStoreProcessDataCache` 0.62%,
    `flush_deferred_slow`, `defer_guest_slow`) and `jpa_uniform_pair_advance`. It is another
    worker main can wait for.
  - **worker4.** Almost completely idle (99.2% wait); occasional JPA/cache work.
  - **worker1.** Almost completely idle (97.4% wait) in Xboss0.
- **update_ubo (guest core 0, host core 0, priority 0x2B above render thread).** Active ~13% of
  slow-frame wall (~4.6 ms): J3D per-frame uniform jobs. `uploadDirtyMaterialValues` (1.7% self,
  contains `svcStore`), native `hook_027FB880` `RenderFrameUniforms::uploadFrameValues` (0.9%),
  native `hook_027FC118` `uploadMaterialValues` (0.8%), `RenderUniformPair::uploadPrevious`
  (0.5%), `FrameWorkerSet::executePending` (0.4%), native `hook_027FBACC`
  `uploadMatrixValues` (0.35%), `PipelineFrameQueue::executeJob`, and cache flushes
  (`svcStoreProcessDataCache` 4.4%, plus `memmove` 0.24%). It is the second source of deferred
  cache-clean requests; its thread shares core 0 with worker2/3 and JAS.
- **JAS/audio & ResMgr.** JASThread/AX/ResMgr on core 0 consume ~10-20% of core 0; they are
  boosted above the render thread so audio starvation cannot back-pressure `OSSendMessage`.
- **Interaction:** main's worker queue jobs and `update_ubo`'s upload queue interleave with main's
  own GX2 recording. Worker cache-clean requests are recorded in `switchcache` and drained on
  the render thread at the start of each chunk. Main waits in `drainWorkerQueues` until worker2/3
  jobs for the frame complete; because core 0 is shared with higher-priority audio/update_ubo,
  worker wake/scheduling latency can show up directly as main wait.

### 3.3 Render thread (emulated core 2 ∈ host core 2, pinned)

**3.3.1 Queue pickup / waits.** `render_thread_main` waits on `g_q_queue` with a bounded spin
(`kQueueSpinHints = 4000` `yield` hints on `g_q_ready`) before sleeping on `g_q_cv`. On wake it
swaps the queue to `g_q_work`, sets `g_q_ready=false`, and runs `switchcache::drain_render_cleans`:
it swaps pending deferred ranges under `g_clean_mutex`, sorts by address, merges ranges within
64 bytes, and calls `svcStoreProcessDataCache` (one process-wide cache-clean syscall per
merged span). In slow frames this is 2.5% of render samples (~0.9 ms; `svcStoreProcessDataCache`)
plus the drain's `memmove`/sort. Then under `g_exec_mutex` it calls
`execute(b.data(), b.size())` for each work buffer, and finally returns buffers to `g_q_free`.
Render waits (30.4% `svcWaitProcessWideKeyAtomic` in the slow-frame profile) are the mirror of
main still building commands; in the burst bucket render active is still 31.1 ms, so render work
itself matters too.

**3.3.2 Command execution (`gx2_core.cpp::execute` / `execute_op` / `execute_one`).**
`execute` loops the words of each buffer:
- `OP_SET_REGS`: calls `apply_regs(first, values, n)` directly (fast path skips `execute_one`
  when profiler off).
- `OP_SET_REG_PAIRS`: loops each `(reg, value)` pair and calls `apply_regs(reg, &value, 1)`
  one word at a time — this is where 16k single writes/frame are executed.
- `OP_SUBMITTED_UNIFORMS`: sets `g_snap_active` to the snapshot pointer (or null); every
  subsequent uniform-block lookup in the draw path resolves through this snapshot.
- `OP_CALL`: recursively `execute` the display-list body from guest memory (size/4 words).
- `OP_DRAW` / `OP_DRAW_INDEXED`: calls `render::draw(g_regs, ...)` -> deko3d `draw_impl`.
- `OP_FLUSH`: `render::guest_flush()` (submit accumulated deko3d work).
- `OP_DRAW_DONE`: `draw_done` (waits idle only if lazy/`guest_writeback` needs it; otherwise
  queues submission; `GX2DrawDone` HLE already did `render_sync` from main's side).
- `OP_SWAP`: `render::swap()` -> present/pace.
- Every non-register/non-draw command goes through `execute_one` which also marks
  `draw_batch::state_broken()`/`immediate_broken()` for commands not in `keeps_sequence`
  (`OP_NOP`, `OP_DEBUG_CONTEXT`, `OP_CALL`, `OP_SET_REGS`, `OP_SET_REG_PAIRS`, `OP_DRAW`,
  `OP_DRAW_INDEXED` are the only ones that may keep a same-state continuation possible).

**3.3.3 Register application (`apply_regs` -> `apply_regs_now`).** For every changed register
write (both the multi-word `OP_SET_REGS` path and the 1-word `.constprop.0` clone used by
`OP_SET_REG_PAIRS`):
- `ensure_reg_tables`, `g_register_blocks.touch(first, n)` (tracks blocks for context
  restore/shadow flushing);
- **ALU constant fast path** (`first` in `[mmSQ_ALU_CONSTANT0_0=0xC000, 0xD000)` and
  `!g_collect_stats`): sets `draw_batch::alu_changed()` bank bits (vertex bank at
  `0xC400`), compares old/new words only while `!state_broken()` (sets `state_broken` if
  changed), ORs `g_dirty_groups |= 1 << kSgAluConst`, updates `rprof::g_reg_dirty` when
  profiling, copies words into `g_regs[]`, and calls `shadow_mark(first, n)` (lazy update of the
  active context's shadow copy at context switch);
- **7-word uniform-block path** (`OP_SET_REGS` n==7 inside PS/VS/GS uniform-block windows):
  compares seven words; if unchanged just `shadow_mark` and return; otherwise sets
  `draw_batch::ps_blocks_changed` / `vs_blocks_changed` bits, `state_broken` for PS blocks,
  per-word `immediate_broken` with `broke_reg`, updates categories and shader state/regs
  generations (`g_shader_state_gen`, `g_shader_regs_gen`), copies words, `shadow_mark`;
- **general path** for all other registers (shader program/resource words, texture/sampler,
  vertex buffer, rasterizer, targets, etc.): `same_words` compare, then per changed word set
  continuation flags and classify:
  - `SX_ALPHA_REF` -> `alu_changed |= 4` (loose ufBlock value; followable),
  - vertex-buffer words -> `vs_buffers_changed` bit,
  - PS uniform block words -> `ps_blocks_changed` bit,
  - VS block address words -> `vs_blocks_changed` bit,
  - fetch-shader program words -> `fs_changed`,
  - anything else -> `immediate_broken = true`, `broke_reg = reg` (ends `alu_continue` for the
    next draw) and `state_broken`; then `reg_classes` lookup/category counters and shader key
    generation bumps.
  On Switch/deko3d the `WWHD_HAS_VULKAN` `apply_small_regs` path and `WWHD_NATIVE_DRAW` journal
  are not used, but the shared class/bookkeeping code is still compiled in the function; both
  `apply_regs_now` and its 1-word clone are large functions (0x1838 and 0x550 bytes in
  `wwhd.elf`) with stack frames (192 / 96 bytes), called tens of thousands of times per frame.

**3.3.4 The draw path (`gfx/deko/draw.cpp`).** `draw_impl` is entered for every
`OP_DRAW`/`OP_DRAW_INDEXED` (after `render::draw`). Its order:

1. Early exits: zero count/instances, clip disabled.
2. `same_state_continue` (O1): only for a sequence that started with `can_hold()` (grass
   programs), checks the previous draw's args/programs/block addresses, `state_broken`, changed
   blocks covered by the snapshot, then `direct_continue`: copies one changed block from the
   active snapshot into a stream-allocated UBO, binds it (`dkCmdBufBindUniformBuffers`), repacks
   the support ufBlock if needed, and issues `dkCmdBufDraw*`. In Xboss0's log, **0 draw runs
   replayed** (the grass whitelist predicate does not cover the scene's JPA/J3D draws).
3. **`alu_continue`** (the actual continuation path here): if the previous draw's bindings can
   continue and only uniform registers, VS/PS uniform-block addresses, vertex buffers, fetch
   shader, index list, or alpha-ref changed (and `immediate_broken` is clear), it resolves only
   the changed stage (`prepare_stage`, `pack_uniforms_cached`, `bind_stage`, `index_list`,
   `bind_vertex_streams`) and issues the draw. Log: **~3089 draws/frame continued, ~1335
   declined** (`state changed`); top break registers in the saved diag log: `PA_SU_SC_MODE_CNTL`
   (0xA205) 502, sampler word 0 (0xF009) 406, `SQ_PGM_START_VS` (0xA216) 287 (plus
   `OP_SWAP` at frame boundaries).
4. **Full draw** (`draw_impl` body):
   - Shader selection: last-draw memo (`memo` gen/frame/epoch/prim), `recentShaders` table,
     `stateHash` (`shader_combo_state_hash`, recomputed when `g_shader_regs_gen` or primitive
     class changes), 16384x4 recent combinations keyed by hash of programs + state hash; a miss
     runs `get_fetch_shader`, `shader_state_hash` per stage, `translate`/program hash lookup
     (`program_hash_entry`, `program_hash_at`, `hash_words4`, `fnv`; program bytes hashed once
     per frame; log: memo misses ~908/frame, state hashes ~816/frame, combinations validated
     ~723/frame). In slow-frame profile program hashing is ~2.6% of render self time.
   - Indices: `index_list` (`build_indices` conversion for generated primitives / non-native
     index types; log ~3835 list lookups/frame, ~69 conversions/frame, ~98% cache hits).
   - Render targets: `TargetMemo` (register generation + target-state words + surface/texture/
     shader epochs, memo2); on miss `color_target` / `depth_target` lookups by `CB_COLORn`/
     `DB_DEPTH` addresses, `upload_surface` for texturizable/new targets, `fit_scale`/rescale,
     clear new targets (`sync_clear_begin` + clear + `sync_clear_end`), `forget_state`.
   - Scissor / HUD switch (FXAA/radial blur path).
   - `prepare_stage` for VS and PS (`draw.cpp:486`): resolves textures and uniform blocks for
     each stage (`get_texture`, surface validity/hash/upload checks, `note_uniform_block` /
     `submitted_uniform_block_held` for the snapshot, caches per-stage bindings, descriptor
     updates).
   - `pack_uniforms_cached` for VS/PS ufBlocks (`shaders_dk.cpp:2041`): gets `UniformCache` per
     shader (`sh->uf`), reads current block addresses/sizes, walks that shader's per-block/op
     lists (`slotOps`, `ops`), compares 16-byte values into `c.data`, marks dirty 16-byte
     granules, allocates/reuses a frame slice (`c.frame`, `stream_alloc`) and calls
     `dkCmdBufPushConstants` for changed runs (mode 2). In the log: 3254 calls/frame, 64%
     unchanged, 197 slices (36 KiB) + 1010 pushes (41.6 KiB, 2665 granules)/frame, ~7.9 ops/pack.
     **This is the single largest render self cost: 8.0% of slow-frame samples (~2.8 ms).**
   - `commit_descriptors`, `sync_draw_check` (orderings/barriers), target binding/state cache
     (`gs.targetsKnown`, `g_reg_gen[kRegCatTargets]`), fixed raster/depth/stencil/blend state
     (`lastFixed`, `gs.raster/depthStencil/colorKnown` state cache), `set_viewport`, scissor.
   - `bind_vertex_streams` (`draw.cpp:1728`): calls `vertex_layout` (cached per
     `(fetchShader, VS, bound buffer mask)`), then for each buffer group calls
     `stream_guest_vertices(addr+skip, copied, 16)` -> `guest_upload` (copies/detiles guest
     vertex data into the frame stream; may allocate slice), updates attrib/buffer state caches
     and binds via `dkCmdBufBindVtxAttribState`, `dkCmdBufBindVtxBufferState`,
     `dkCmdBufBindVtxBuffers`. 2.49% self + `guest_upload` 0.56% (~1.1 ms together).
   - `dkCmdBufDraw` / `dkCmdBufDrawIndexed`, `note_draw_recorded`.
   - deko3d command buffer is submitted periodically (`dkQueueSubmitCommands` ->
     `nvioctlChannel_KickoffPb` -> `svcSendSyncRequest`; 2.8% render samples); `render::swap`
     handles present/pace (`GX2WaitForVsync` on main waits for flips, render presents at swap
     interval 2 = 30 Hz).

**3.3.5 GPU passes (where the burst also spends).** From the saved Xboss0 logs, sampled GPU
active is 26.0-26.2 ms mean in steady/calm, with bursts up to ~32.5 ms max. Representative pass
costs in the diag log: main scene `draw 1280x720 color 25 depth 2062` 6.8-8.9 ms (~2466-3451
draws), `draw 640x360 color 26` chain 3.9 ms (4 draws), FXAA 2.9-3.0 ms, radial blur
1.6-1.8 ms (burst-attack frame), shadow 1024x1024 1.6-1.9 ms (~204 draws), present 1.3 ms,
HUD `draw 1280x720 color 25` 0.9-1.2 ms (~92-100 draws), `draw 320x180` 0.8 ms, `draw 640x360
depth` 0.2-0.4 ms. The GPU is a **co-limit** in bursts (p95 up to 32.5 ms, ~31% of the 33.3 ms
frame in the heaviest samples) but is not the reason calm frames are at ~26 ms; still, a CPU-only
fix that leaves GPU at 32+ ms in bursts can expose it next.

---

## 4. Hot-code ledger (where the slow-frame samples go)

Percentages below are shares of the thread's slow-frame samples from
`build/prof/opt6_hitch_report.txt` (all 1004 slow frames, ~35.1 samples per thread per frame).
Convert with `ms ≈ share * 35 ms` for an order-of-magnitude cost; the diag run's absolute ms are
in `docs/xboss0-core-analysis.md`.

### 4.1 Main / game thread (core 1)

| Code (file / function) | Share | ~ms | What it is / adjustable? |
|---|---:|---:|---|
| `svcSleepThread` + `GX2WaitForVsync` chain | 12.7% | 4.5 | frame/vsync park; wait, not CPU work. |
| `svcWaitProcessWideKeyAtomic` (+ `GX2DrawDone` 8.0% inclusive) | 9.4% | 3.3 | `render_sync(kSyncDrawDone)` waits for render thread; 60 calls/s x 1.1 ms in diag. |
| `f_02759564 drainWorkerQueues` | 8.2% | 2.9 | waits for worker2/3 sead jobs. Sensitive to worker round-trip/core-0 contention. |
| `_ZL17call_display_listjj` | 2.5% | 0.9 | `submit_snapshot` -> `Snapshot::build` uniform-block copy + list call emission. |
| `gx2::emit` | 2.1% | 0.7 | display-list / staging command append and coalescing. |
| `f_027FDA54 ModelBinding_build` | 1.1% | 0.4 | per-model J3D binding; guest code, candidate for native hook/caching. |
| `hook_02825284` (JPA `drawGpu`) | 1.1% | 0.4 | native wrapper; still calls guest `shader->apply` per particle + per-particle draw loop. |
| `f_028766CC_orig LayoutPane::updateMatrix` + `hook_028766CC` | 1.5% | 0.5 | HUD/layout per-pane matrix math. |
| `f_0200B380 GroundCrossGrpRp` + `WallCorrect*`/`RwgWallCorrect`/`WallCorrectGrpRp` | ~2.2% | 0.8 | collision/physics; flat game cost. |
| `hook_02825430`, `hook_02832B34`, `hook_0282C9D0`, `hook_02825158`, `hook_0281FBD8` | ~2.5% | 0.9 | existing native JPA hooks (visitors/draw loops/finish). |
| `bind_texture_sampler` + `set_texture`/sampler hooks | 0.8% | 0.3 | per-material/particle texture + sampler register writes. |
| `jpa_uniform_pair_advance` | 0.5% | 0.2 | swap uniform buffers + queue callback into render callback queue. |
| `svcStoreProcessDataCache` / `flush_deferred` | ~0.7% | 0.3 | remaining main-thread cache maintenance (D2' deferred batch moved most). |
| `gx2::radix_sort_by_addr` / display-list publish | 0.4%+ | 0.2 | `DisplayListIndex::publish` sorts/dedupes uniform ranges. |
| `f_027F16E8 ShapePacket::submitShape` | 0.65% | 0.2 | J3D shape submission (also huge on worker2). |
| `f_02588DF8 MagmaBall::draw` / `prepareRendering` | 1.1% | 0.4 | magma boss draw + uniform setup. |
| `hook_02562F5C` / `hook_02555E5C` / `f_027FC500 setUniformColor` | 1.5% | 0.5 | lighting/kankyo/color register setup. |
| `f_02575B6C drawVrkumo`, `wave_move`, `MTXConcat`, `ProjectionProduct` | ~1.8% | 0.6 | sky/rain/wave/projection helpers. |
| `ossendMessage`/`mutex*`, `dispatch::lookup`, `SZSDecompressor` | ~1.6% | 0.6 | message queue / job dispatch / decompression. |
| `hook_02832B34` etc. as CPU work vs waits | | | In the burst bucket total main CPU is 32.4 ms; the sum of above self work plus the long tail fills it. |

### 4.2 Render thread (core 2)

| Code (file / function) | Share | ~ms | What it is / adjustable? |
|---|---:|---:|---|
| `svcWaitProcessWideKeyAtomic` | 30.4% | 10.6 | wait for main chunks / queue; mirror of main building commands. |
| `pack_uniforms_cached` (`shaders_dk.cpp`) | 8.0% | 2.8 | per-shader ufBlock repack + push constants; big incremental-dirty candidate. |
| `draw_impl` (`draw.cpp`) | 7.6% | 2.7 | full draw path self (lookup, targets, state, draw record); excludes children. |
| `apply_regs_now` + `.constprop.0` (`gx2_core.cpp`) | 7.6% + 2.2% | 3.4 | per-command register application; 1-word pairs path is the hot part. |
| `memmove` | 3.2% | 1.1 | libc copy helper on render (saved profile does not split callers; stream/vertex/push copies). |
| `execute` + `execute_op` + `execute_one` | 3.0+1.5+1.1% | 2.0 | command stream dispatch/loop. |
| `svcSendSyncRequest` | 2.8% | 1.0 | deko3d submit/present ioctls (`nvioctlChannel_KickoffPb`, `bqDequeue/QueueBuffer`). |
| `svcStoreProcessDataCache` (D2' drain) | 2.5% | 0.9 | batched cache clean at chunk start. |
| `bind_vertex_streams` | 2.5% | 0.9 | vertex layout + stream upload + attribute/buffer binds. |
| `submitted_uniform_block_held` | 2.3% | 0.8 | snapshot uniform block lookup (hint scan + binary search). |
| `alu_continue` | 2.2% | 0.8 | continuation fast path; 3089 taken vs 1335 declined per frame. |
| `prepare_stage` | 2.1% | 0.7 | textures/uniform blocks/bindings resolution per stage. |
| `program_hash_at` + `program_hash_entry` + `hash_words4` + `fnv` | ~3.1% | 1.1 | shader program byte hashes and memo cache. |
| `bind_stage` | 1.1% | 0.4 | stage bindings apply to deko3d. |
| `index_list` + `build_indices` | ~1.4% | 0.5 | index list lookup/conversion. |
| `upload_surface` / `decode_level` / `sync_draw_check` | ~1.7% | 0.6 | target/texture surface sync, barriers. |
| `get_fetch_shader` | 0.7% | 0.3 | fetch shader lookup/hash. |
| `guest_upload` | 0.6% | 0.2 | guest vertex data copy into stream. |
| `same_state_continue` | 0.5% | 0.2 | mostly declines in Xboss0 (grass whitelist). |
| `prefetch_shader_caches`, `memcmp`, `introsort` | ~1.6% | 0.6 | cache-line prefetch/compare/misc. |

### 4.3 Per-frame counts from `build/wl/diag_xboss_session.log` (calm ~4400-4500 draws/frame)

- GX2 commands executed: ~27,100-28,300/frame. GX2 calls recorded into display lists:
  ~40,200-41,500/frame. Staged by main: ~66/frame. Register writes merged into the previous
  command: ~16,150-16,250/frame. Queue hand-overs/wakes: ~8 (3 wake-ups)/frame.
- Draws executed: ~4,419/frame. Draw runs replayed: 0.0 (same-state grass path not used).
  Continuations taken via `alu_continue`: ~3,066-3,091/frame; declined `state changed`:
  ~1,335-1,358/frame. Continuation break registers: `0xA205 PA_SU_SC_MODE_CNTL` ~402-429,
  `0xF009` (sampler word 0) ~406-412, `0xA216 SQ_PGM_START_VS` ~287; `0x10000016`
  (`OP_LAYOUT_CONTENT`?) 0, `0x1000000B` 0, `0x10000010` (`OP_SWAP`) as last break.
- ufBlock mode 2: 3254-3256 calls/frame; 64% unchanged; 197 slices (36 KiB) + 1010-1016 pushes
  (2665-2672 granules, 41.6-41.8 KiB)/frame; 7.9-8.0 ops/pack; 40-41 input-memo hits/frame.
- Lookup: memo misses ~908/frame (programs 92, other registers 815); state hashes ~816/frame
  (0.73 us each); combinations validated ~723/frame (1.07 us each); full lookups ~0.5-2.5.
- Indices: lists ~3,835/frame, hits 98%; conversions ~69/frame (~58,884 indices, ~4.4 us
  each); index/stream gen bumps 4/frame. Primitives: quads ~55/frame, others ~0.
- Draw stats: 4418 executed; 0 skipped; 6 TV draws; us per draw ~3.9-4.0 total = lookup 0.4 +
  indices 0.2 + resources 1.6 + state 0.6 + submit 0.0. Resources per draw: targets 0.35 us +
  uniform blocks 0.10 + textures 0.32 (misses 0.11: 105.8/frame, 4.5 us each; table 82-83% of
  596-618 lookups) + ufBlock 0.80 + descriptors 0.02; binds 0.10 us (textures 0.13 calls/0.13
  handles, uniform blocks 0.11 calls/0.12 buffers of 0.77 slots); guest uniform blocks 0.03/draw
  (71% already in stream, 71% by memo); state 0.31 ordering/targets/binds + 0.09 fixed (17%
  skipped) + 0.24 vertices.
- Memory/stream: command memory per frame 512 KiB; stream 363.7 KiB/frame (0 full); uploads
  7377 KiB vertices + 229 KiB indices + 228 KiB uniforms; 167 reused stream bytes 0.4? (log
  says "stream 326 KiB (167 reused, copy 4.0 ms/s)").

### 4.4 Burst vs calm (the reason these tables matter)

| Bucket | Frames | late >34.5 ms | dt mean | main mean / p95 | render mean / p95 |
|---|---:|---:|---:|---:|---:|
| < 4600 draws (calm) | 1434 | 15.8% | 33.3 ms | 26.7 / 28.1 ms | 25.9 / 27.2 ms |
| 4600-4800 | 131 | 13.7% | 33.2 ms | 29.0 / 30.4 ms | 27.9 / 29.6 ms |
| 4800-5000 | 82 | 22.0% | 33.7 ms | 30.4 / 31.9 ms | 29.4 / 31.2 ms |
| **>= 5000 (burst)** | **153** | **82.4%** | **35.7 ms** | **32.4 / 34.2 ms** | **31.1 / 33.1 ms** |

The burst adds ~700-800 JPA particle draws (and their per-particle state/calc/visitor work),
costing ~5.7 ms main and ~5.2 ms render, i.e. ~7.5-8 us per extra draw on each core. That is
the number the structural changes below must beat.

---

## 5. Analysis: Wii U assumptions vs Switch/deko3d patterns

The port reproduces the Wii U's API-level model faithfully (same register layout, display-list
recording, shader decompiler), but Switch/deko3d rewards different patterns:

| Wii U / game assumption | What the port does now | What deko3d/Switch rewards instead |
|---|---|---|
| GX2 calls write Latte registers into hardware-consumed command buffers; state is cheap and evaluated by the GPU per draw | Every GX2 HLE setter calls `emit`/`set_regs`/`set_reg_pairs`; every recorded command is later replayed on one CPU render thread into `g_regs` and converted to deko3d state/pipeline/UBO objects; ~28k commands + 16k single writes/frame, `apply_regs_now` 3.4 ms and `execute*` 2 ms on render | Fewer, structured commands (state-bundle/draw-packet), batched register application per command or per draw, dirty-mask bookkeeping instead of general per-word tables, state resolution at packet/stream level. The Vulkan build already has `WWHD_NATIVE_DRAW`/`native_pass`/`native_j3d_desc` packets for exactly this; **it is compiled out for deko3d (`cmake/Decomp.cmake`)**. |
| Per-particle draw = shader apply + texture/sampler/fetch/attrib setters + draw, all tiny, fired thousands of times | Main/worker JPA loops call guest `shader->apply`, fast setters, `GX2DrawIndexedEx` per particle (800 extra in bursts); render sees 1335 draws decline `alu_continue` because state changed, runs full `draw_impl` (~4 us/draw lookup+resources+state) + `pack_uniforms_cached` + `bind_vertex_streams` | Instance/batch or packetize same-pipeline draws: bind pipeline/targets/samplers once, stream per-particle uniforms (push constants/instance buffer) and per-particle vertex/index slices; or a native JPA draw command that carries the particle's state compactly and is expanded on render without guest `shader->apply` and per-particle full draw resolution. Must preserve ordering/blending/visibility exactly. |
| Uniforms are GPU registers/blocks read directly from guest memory by the GPU | `ufBlock` (loose uniforms) packed from `g_regs` per draw by walking per-shader op lists, compared 16 bytes at a time, mode 2 pushes changed granules into a frame-wide UBO slice (3.3k packs, 41.6 KiB pushes/frame); guest uniform blocks snapshotted per list call (`Snapshot::build`, 0.9 ms main + lookup 0.8 ms render) | Update packed uniform buffers incrementally from register-write events (dirty granule mask per shader/stage, push only what changed), cache by register-state generation, avoid rescanning unchanged op lists; copy only uniform blocks a shader actually reads instead of every bound range. |
| Cache is coherent / fast for CPU→GPU; DCFlush is a cheap hint | Switch needs `svcStoreProcessDataCache`/invalidate per range; D2' batches deferred ranges and drains them on the render thread (0.9 ms render), update_ubo also flushes (1.5 ms) | Smaller/overlapping range sets (merge per pool/write), maintain dirty ownership proofs, do not clean ranges the game may still write (previous off-thread helper crash). Any offload to core 0 needs a publish/ordering handshake. |
| Three Espresso cores run game threads + GPU command stream independently; display lists execute immediately on GPU | Main/render pinned to cores 1/2; all workers + audio + update_ubo on core 0; main waits on workers and render; render waits on main chunks. Core 0 idle 40% in bursts | Use core 0 for work that is provably independent (pure render-side math on immutable inputs, shader/uniform precompute, cache drain with ownership proof, lookup tables) or shorten the worker round-trip; don't push work onto core 2. Keep main on core 1. |
| Display-list uniform blocks are valid at GPU-execution time | Port snapshots every bound block at call time (required because the game rewrites blocks between calls/frames); D2/D3 deferral proved unsound | Snapshot only blocks read by the list's shaders; where a list's blocks are not rewritten (page-write watch / copy-on-write / explicit versioning) reuse; otherwise keep copy on the submitting thread. |
| GPU work is deferred to a hardware command processor | Render thread records deko3d commands and submits periodically; present is paced; GPU does 26 ms average / up to 32.5 ms in bursts | Burst GPU passes (radial blur, main scene with +800 draws, 640x360 chain, FXAA) become visible as co-limit once CPU is cut; optimize pass structure/barriers/draw grouping while keeping the picture identical. |

The practical conclusion: **the biggest remaining wins are not more guest-wrapper hooks** (those
already remove register-save/frame overhead and have been shrinking to ~0.1-0.4 ms steps). The
remaining costs are in the **port's per-command/per-draw bookkeeping on the render thread**
(`apply_regs_now`, `pack_uniforms_cached`, full-draw resolution, snapshot lookup, vertex
stream binding) and in the **sheer count of JPA particle draws/state changes** on both main and
render. The best Switch/deko3d pattern is to **reduce the number of semantically distinct
commands/draws and process the remaining stream in batches**, not to further micro-optimize
individual guest wrappers.

---

## 6. Rework / optimization candidates (prioritized, with code locations)

These are analysis proposals; none is implemented in this pass. Each states expected effect
from the measured ledger, risk, and the gate to keep it.

### R1. Batched/specialized register application on the render thread
- **Where:** `runtime/src/gx2/gx2_core.cpp`: `execute` (`OP_SET_REG_PAIRS` loop calls
  `apply_regs` with count 1), `apply_regs`, `apply_regs_now` (and its `.constprop.0` clone),
  `shadow_mark`, `g_register_blocks.touch`.
- **Why:** `apply_regs_now` + clone = 9.7% of slow-frame render samples (~3.4 ms), for ~28k
  commands/16k single writes; the function is 0x1838/0x550 bytes with 192/96-byte frames and
  redoes global checks per word; the single-word path pays full function-call/stack cost per
  pair. Much of `g_register_blocks`/`shadow_mark`/class-table work exists for context restore
  or Vulkan and can be hoisted/batched per command.
- **Shape:** write an `apply_reg_pairs`/`apply_single_regs` fast path for `OP_SET_REG_PAIRS`
  that processes all pairs in one tight loop: hoist `ensure_reg_tables`, special-case the
  ALU-constant bank (set bank bits once per run, copy words, OR dirty group once, update shadow
  range once), and fall back to the general path only for changed non-ALU registers; avoid
  touching `g_register_blocks` for every ALU word (or mark blocks once per command range);
  compile out unused Vulkan branches/tables from the shipping path where `WWHD_HAS_VULKAN` is
  false. Keep exact semantics for `draw_batch` flags (`state_broken`, `immediate_broken`,
  `broke_reg`, `alu_changed`), `g_shader_state_gen`/`g_shader_regs_gen`, and shadow/context
  flush.
- **Expected:** 1-2 ms render in bursts; also shrinks `execute` dispatch overhead.
- **Risk:** medium (continuation detection and shader-state generations must stay bit-exact);
  gate with `WWHD_HOOK_CHECK`/lockstep and `render_us`/`draw_impl` stats + [dk] draw-run
  counters.

### R2. Incremental dirty tracking for `pack_uniforms_cached`
- **Where:** `runtime/src/gfx/deko/shaders_dk.cpp` (`pack_uniforms_cached`, `UniformCache`,
  `g_ufStats`) + `runtime/src/gx2/gx2_core.cpp` (`apply_regs_now` ALU writes).
- **Why:** 8.0% of render slow-frame samples (~2.8 ms); 3254 calls/frame, 64% unchanged; each
  call walks block addresses and op lists (7.9 ops/pack) and compares 16-byte values. The render
  thread already sees every uniform-register write in `apply_regs_now`, and the shader's op
  list maps ops to source registers/blocks.
- **Shape:** assign each uniform register bank offset (or block address/size word) a change
  stamp/bitmap in `apply_regs_now`; per `UniformCache` cache the last-seen stamps for its
  register ops and block slots; on a call, if no relevant stamp/address changed and the frame
  slice exists, skip the op walk entirely (the existing input memo is nearly never hit because
  it is keyed on snapshot id + stability). For changed runs, push only the dirty granules.
  Rebuild the full block on shader/frame change. Keep exact byte order and mode 2 push
  semantics.
- **Expected:** 1-2 ms render.
- **Risk:** medium-high (any missed stamp produces stale uniforms, which lockstep/frame checks
  catch; start with a debug check comparing incremental result to the current full walk for a
  few frames).

### R3. Extend draw continuation past the current register whitelist
- **Where:** `runtime/src/gx2/gx2_core.cpp` (`apply_regs_now` general path), `runtime/src/gx2/draw_batch.h`,
  `runtime/src/gfx/deko/draw.cpp` (`alu_continue`, `prepare_stage`, fixed-state block),
  `runtime/src/gfx/deko/batch_dk.cpp`.
- **Why:** 1335/4424 draws per frame decline continuation, mostly on `PA_SU_SC_MODE_CNTL`
  (~410), sampler word 0 (~406), `SQ_PGM_START_VS` (~287). A declined draw runs full `draw_impl`
  (~4-5 us) instead of `alu_continue` (~0.2-0.8 us). The full path already has a deko3d state
  cache (`gs` fixed/raster/depth/blend) and `prepare_stage`/`bind_stage` for textures/samplers,
  so much of the needed work is already implemented as caches.
- **Shape:** make the continuation record dirty fields for additional followable changes:
  sampler/texture resource register writes (rebind changed texture/sampler slots via existing
  `prepare_stage`/`bind_stage`), raster/fixed state words (re-run only the fixed-state cache
  comparison/state bind for the changed words, using the existing `lastFixed`/epoch mechanism),
  and shader program changes (re-run shader lookup + bind shaders only, keep targets/vertices).
  `PA_SU_SC_MODE_CNTL` and `SQ_PGM_START_VS` are followable if the renderer re-resolves only
  those state pieces. Do not make continuation unconditional semantics weaker; keep the
  immediate-broken fallback.
- **Expected:** 0.5-1.5 ms render by converting a large fraction of 1335 full draws into
  continuations; also reduces full-draw lookup/state churn.
- **Risk:** medium-high; the deko3d continuation must never reuse stale pipeline/target/texture
  state. Gate with lockstep on deterministic scenes and [dk] draw-runs declined counters; add an
  A/B switch as with existing `WWHD_DK_ALU_EXTEND`.

### R4. Native JPA particle draw stream / batching for deko3d (structural, highest ceiling)
- **Where:** `runtime/src/hooks_jpa.cpp` (`hook_02825284 drawGpu`, `hook_0282D754`,
  `hook_0282C9D0`, `hook_02832B34`, `hook_02825430`, `hook_02825158`,
  `jpa_uniform_pair_advance`), `runtime/src/gfx/deko/draw.cpp`, `runtime/src/gx2/gx2_core.cpp`
  (emit/command format), `runtime/src/gfx/deko/shaders_dk.cpp`.
- **Why:** each extra particle is ~7.5-8 us main and ~7.5-8 us render. Guest code per particle
  does `shader->apply` (still recompiled guest code via `call_guest`), per-owned bind
  `hook_027FE5B8`/`bind_texture_sampler`, `VertexInputSet::bind`, uniform-register writes, and
  a `GX2DrawIndexedEx`; render does `pack_uniforms_cached`, `bind_vertex_streams`, and usually
  a full `draw_impl` (for the 1335 declined draws) or `alu_continue`. A deko3d-native packet,
  analogous to the Vulkan build's `native_draw`/`native_j3d_desc` (which are compiled out here),
  can carry a compact description of a particle draw pass: shader/shape identity, texture/sampler
  bindings, vertex buffer slices, and per-particle uniforms/transforms, and let the render
  thread bind the shared pipeline/state once and stream draws with push constants or
  instancing. Even the minimal version (recognizing consecutive JPA draws with identical
  pipeline/texture/target state and only per-particle uniform/vertex data, emitting one batch
  record instead of N full commands) cuts both sides.
- **Expected:** the only lever that directly attacks the +800 draw cost (target 2-4 ms on each
  side); incremental hooks alone can recover at most a few tenths.
- **Risk:** high: exact draw order, alpha blending, per-particle visibility/culling, index
  buffers, uniform block values, state side effects. Must preserve guest side effects of
  `shader->apply`, texture dirty updates, pool swaps, and output bytes. Gate with lockstep
  hashes on grass/coast/boss frames, `WWHD_HOOK_CHECK`, and a feature flag + A/B.

### R5. Snapshot copy / lookup reductions
- **Where:** `runtime/src/gx2/gx2_core.cpp` (`call_display_list`, `submit_snapshot`),
  `runtime/src/gx2/submitted_uniforms.h` (`Snapshot::build`, `find_held`, `DisplayListIndex`),
  `runtime/src/gfx/deko/shaders_dk.cpp`/`draw.cpp` (`prepare_stage`, `pack_uniforms_cached`).
- **Why:** `call_display_list` 2.5% main (~0.9 ms) is the copy of every uniform block bound by a
  list; `submitted_uniform_block_held` 2.3% render (~0.8 ms) looks them up; `radix_sort_by_addr`
  0.4% main/worker2; `Snapshot::build` copies ~550 KiB/frame. D2/D3 deferral/memo on the same
  bytes is unsound (blocks are rewritten between calls), so don't retry it.
- **Shape:** filter block ranges to those actually read by the shaders the list draws (use the
  shader's `uboList`/`uboBytes`/`dec` information available after shader lookup; or record
  block reads at record time where possible). Skip zero/never-read blocks; coalesce adjacent
  ranges into one copy (fewer memcpy calls, better prefetch); for blocks whose pages are
  write-protected (existing `write_watch` mechanism) track dirtiness and copy only when changed
  — verify write-watch covers all game stores to those pages first. Keep the per-call snapshot
  contract for any block the shader reads.
- **Expected:** 0.3-0.8 ms main + 0.3-0.6 ms render; modest but low-risk if filtered to
  shader-read blocks, bigger if write-watch reuse is proven.
- **Risk:** medium for filtering (missing a block read by a shader variant can change output;
  validate with lockstep + `WWHD_HOOK_CHECK`/frame hashes); high for write-watch reuse.

### R6. Main-side command emission / wrapper cost
- **Where:** `runtime/src/gx2/gx2_core.cpp` (`emit`, `set_regs`, `set_reg`,
  `stage_regs`, `Recording`), `runtime/src/gx2/gx2_resources.cpp` (`uniform_regs`,
  `fast_set_*`; the old `set_regs_cached` cache was removed on 2026-12-20 because
  it caused random hangs, pop-ins and broken textures), `runtime/src/gx2/gx2_core.cpp`
  (`call_display_list`).
- **Why:** `emit` 2.1% (~0.7 ms) plus `call_display_list` 2.5%; `set_regs` builds a stack
  buffer and `emit` copies it again; `uniform_regs` copies values into a 0x400-word stack array
  then `emit` copies again; per-command `recording()` thread-slot lookup and coalescing checks
  run for every command (~41k calls recorded/frame).
- **Shape:** direct-write into the current recording/staging buffer (a writer cursor with
  `begin_command`/`grow`), avoiding the temporary stack copy for `set_regs`/`uniform_regs`;
  cache the thread's active `Recording*`/`Staging*` pointer in a variable valid for the frame
  (invalidate on Begin/End, context switch, publish); batch contiguous register writes from
  native hooks and JPA paths into one `emit` instead of one per setter. Keep exact coalescing
  and command word order.
- **Expected:** 0.4-0.8 ms main; also reduces main CPU contention with workers/queue.
- **Risk:** low-medium (buffer bounds/overflow handling; keep overflow logs exact).

### R7. Targeted cache-maintenance reduction (JPA vertex pools, update_ubo)
- **Where:** `runtime/src/platform/switch_cache.cpp` (`defer_guest_slow`,
  `flush_deferred_slow`, `drain_render_cleans`), `runtime/src/hooks_jpa.cpp`
  (`hook_02825158`), `runtime/src/interp.cpp`/`hooks_j3d.cpp` (`update_ubo` upload hooks).
- **Why:** render spends 2.5% on D2' drain and update_ubo 4.4% on `svcStore`; main's remaining
  `svcStore`/`flush_deferred` is ~0.7%. The JPA `finishGpuBuffers` defers two pool ranges per
  call (`layout+0x140` storage / `+0x14C` bytes for `active + 2*i`, i=0,1); consecutive
  particles often write contiguous regions of the same pool buffers, and the current deferred
  list gets merged only at drain time with a 64-byte gap threshold. D2' already batches clean
  ranges on render; the remaining cost is number/layout of ranges and bytes.
- **Shape:** instrument exact range addresses/sizes from `defer_guest_slow` per frame (JPA vs
  J3D vs Magma vs update_ubo), then merge contiguous/overlapping ranges closer to the writer
  (e.g., per-particle-pool write cursor or a per-range dirty coalescer that preserves the
  `defer_guest` ordering point), and avoid deferring ranges that are wholly contained in a
  larger range already pending. Consider moving the pure clean call to core 0 only with a
  handshake proving no writer may touch the range until the clean completes (the previous
  off-thread helper crashed exactly because that proof was missing).
- **Expected:** 0.3-0.8 ms split across render/core0; do not retry broad same-thread flush
  batching (absorbed) or unsafe offload.
- **Risk:** medium (cache coherence bugs show as corrupted display lists/textures; gate with
  long runs, no `corrupt display list command`, lockstep).

### R8. Core-0 utilization and worker round-trip
- **Where:** `runtime/src/threads.cpp` (`set_thread_cores`, `worker_boost`, wake paths),
  `runtime/src/platform/host_switch.h`, main's `drainWorkerQueues` caller /
  `MessageQueue::push`, `runtime/src/gx2/gx2_core.cpp` queue spin.
- **Why:** core 0 is ~40-45% idle in bursts while main spends 8.2% (~2.9 ms) in
  `drainWorkerQueues` and 9.4% in `GX2DrawDone`; `workerboost`, `tick_us`, `core2host` were
  previously neutral/worse and should not be repeated without new evidence. `update_ubo` is
  boosted to 0x2B on core 0 and shares it with worker2/3 and JAS; wake latency and core sharing
  can delay worker jobs.
- **Shape:** measure which job completions main actually waits on (worker2 vs worker3 vs
  update_ubo) per burst frame and whether the wait is wake latency or CPU share; only then
  adjust (e.g., avoid blocking main on jobs it can defer, move pure render-side work to core 0
  with a proof, or reduce worker job granularity). Do not move work to core 2; core 3 is
  unavailable.
- **Expected:** uncertain; potentially 0.5-1 ms of main wait if worker round-trip can be
  shortened safely, otherwise stop.

### R9. GPU burst co-limit (after CPU cuts)
- **Where:** `runtime/src/gfx/deko/backend.cpp` (passes/FXAA/radial blur), `surfaces.cpp`
  (640x360 chain), `draw.cpp` (main scene draw pass, state/barriers), `gpu_sync.cpp`.
- **Why:** GPU active is 26 ms calm, up to 32.5 ms burst; radial blur appears only in burst
  frames (1.6-1.8 ms), main scene pass grows with draws, 640x360 chain is 3.9 ms and FXAA
  2.9-3.0 ms always. Once R1-R4 cut CPU, GPU may become the tail.
- **Shape:** trace the 4-draw 640x360 pass and radial blur/FXAA passes under burst conditions,
  remove only redundant barriers/state or merge equivalent passes while preserving the picture;
  do not change player quality/FXAA/shadow/resolution settings. Use existing deko3d switches
  (depth compression/tiled cache etc.) only with burst A/B + lockstep/picture review.
- **Expected:** 0.5-2 ms GPU if a real redundancy is found; otherwise leave as-is.

### R10. Remaining native JPA hooks (incremental)
- **Where:** `runtime/src/hooks_jpa.cpp`, `tools/recomp/hooks_perf.txt`: guest visitors still
  hot in profiles (`f_028363FC JPADrawCalcScaleX::calc` 0.66% main in opt5b, `f_028328C0
  JPADrawExecLoadDefaultTexture::exec` 0.56%, `f_02831054 CalcColorAnmFrameMerge` 0.46%,
  `f_028371F8 JPADrawCalcAlpha` 0.44%, `f_0282DCBC JPADraw::calcParticle` 0.55%, etc.).
- **Why:** existing hooks already paid off; these guest functions still pay frame/register
  overhead and are called per particle.
- **Shape:** only after R1-R4 (or as independent small wins), add native hooks preserving exact
  math/order (PPC paired-single rounding); verify with `WWHD_HOOK_CHECK=1` per hook and lockstep.
- **Expected:** each ~0.05-0.2 ms main; cumulative maybe 0.3-0.6 ms.
- **Risk:** medium (arithmetic precision must match bit-exact).

### R11. Main JPA guest `shader->apply` / per-particle sequence caching
- **Where:** `runtime/src/hooks_jpa.cpp` `hook_02825284` (`call_guest(vtable+0x2C, ...)` per
  particle), `runtime/src/gfx/deko/draw.cpp`, `runtime/src/gx2/gx2_resources.cpp`.
- **Why:** every particle calls into guest code to apply its shader state; many consecutive
  particles share the same shader/context/textures and only differ in per-particle uniforms.
  A safe early-exit/caching layer (same vtable target + unchanged cached state, or a native
  implementation of the common `shader->apply` paths) would cut guest calls and redundant setter
  work on main, and avoid the state-breaking writes that decline render continuations.
- **Shape:** instrument the vtable target and how often consecutive `hook_02825284` calls use
  the same `shader`, `context`, and state words; if high, add a native fast path with exact
  side effects (or cache the last applied state keyed on relevant fields), falling back to
  guest `shader->apply` on any difference.
- **Expected:** 0.3-0.8 ms main if hit rate is high; risky if state side effects are missed.
- **Risk:** high; gate with `WWHD_HOOK_CHECK`, lockstep, and render continuation counters.

---

## 7. Do not repeat (measured dead ends)

| Attempt | Result / reason |
|---|---|
| Off-thread cache-clean helper on core 0 | Crashed at title with corrupt display-list commands; render cleaned ranges while main was still writing them. Reverted; D2' stays on render thread. |
| Broad same-thread flush batching / generalized NoSync deferral | `svcStore` fell but `drainWorkerQueues`/`svcWait` grew; absorbed, neutral/negative. |
| Deferring `Snapshot::build` to render thread / memoizing unchanged snapshots (D2/D3) | Unsound: game rewrites the same uniform-block addresses between calls within one frame; wrong uniforms, not just stale matrices. |
| Display-list register-write dedup on main | Cut executed commands ~30k→22k and render CPU ~0.44 ms, but main regressed +0.22 ms from per-write shadow checks; wrong direction in bursts (main at 97%). Reverted. |
| Same-state grass runs for Xboss0 | Log shows 0 replayed runs; the whitelist (`grass_program`) does not cover JPA/J3D draws. |
| `workerboost`, guest core 3, tick_us, core2host placement | Previously neutral/worse; no core 3 in process (`0x7` mask). |
| More single-function wrapper hooks alone (J3D/JPA bind wrappers) | Measured ~0.1 ms/frame steady each; cost is in memory/state work and draw count. |
| Vulkan/PGO/LTO/clock/quality/FXAA/shadow changes | Not allowed as fixes (non-PGO EU build, stock clocks, player picture/settings unchanged). |

---

## 8. Suggested experiment order and gates

1. **R1 (batched register application)** and **R2 (incremental ufBlock)** first: both are
   render-thread-only, attack the two largest render self costs (3.4 ms + 2.8 ms), and need no
   guest-semantics changes. A/B on a 60 s Xboss0 recording; gate `render_us` and burst bucket
   (`>= 5000 draws`) p95, lockstep on `outset_grass`.
2. **R3 (continuation coverage)** next if render is still the tail: use [dk] draw-runs
   continued/declined counts and break-register histogram; keep a switch to revert.
3. **R6 (emit/writer)** and **R7 (cache-range targeting)** are cheap main/render-side wins; do
   them after R1/R2 so their effect is not hidden by render wait.
4. **R4 (JPA native draw stream / batching)** is the structural answer to the +800-draw burst;
   design it against the exact JPA state/visibility order, with lockstep and frame hashes. This
   is the only candidate expected to move both cores by multiple ms.
5. **R11/R10** only if R1-R4 leave a gap; **R8** only with per-wait instrumentation; **R9**
   after CPU, with GPU burst p95 and visual confirmation from the owner.

Validation for every step:
- Non-PGO EU build, stock clocks (`[dk] clocks: 1020/384/1331`), player settings unchanged.
- 60 s Xboss0 `wl_rec.py LABEL 1800` (fast path: `perf_test.boot_to_gameplay(con, reload=True)`
  then `raw bench load xboss0_a`), report calm vs burst bucket and late-frame counts.
- Lockstep on a deterministic scene (`outset_grass`), repeating if the known pre-existing
  single-frame nondeterminism appears; `WWHD_HOOK_CHECK` for any new hook.
- All four `scene_bench2.py` spots when the change is kept, and console `settings.ini` restored
  byte-identical to `build/settings_before_jpa.ini`.
- Ask the owner to confirm picture/visual behavior for any rendering-path change; agents never
  take screenshots.

---

## 9. Quick code map

| Area | Files / functions |
|---|---|
| Main frame/game | `runtime/src/threads.cpp`, `runtime/src/interp.cpp`; game guest code via recompiled `f_*` |
| JPA hooks | `runtime/src/hooks_jpa.cpp` (`hook_0281FBD8`, `hook_0282D754`, `hook_0282C9D0`, `hook_02832B34`, `hook_02825284`, `hook_02825430`, `hook_02825158`, `jpa_uniform_pair_advance`) |
| Bind hooks | `runtime/src/hooks_bind.cpp` (`hook_027BFE5C`, `hook_027BE53C`, `hook_027FE5B8`) |
| J3D uniform hooks | `runtime/src/hooks_j3d.cpp` (`hook_027FB880`, `hook_027FBACC`, `hook_027FC118`, `hook_027FF75C/88C/9C0/B48`) |
| Lighting hooks | `runtime/src/hooks_lighting.cpp` (`hook_02562F5C`, `hook_02555E5C`) |
| GX2 API / register stream | `runtime/src/gx2/gx2_core.cpp` (`emit`, `stage_regs`, `execute`, `execute_one`, `execute_op`, `apply_regs`, `apply_regs_now`, `call_display_list`, `submit_snapshot`, `GX2DrawDone`, `GX2WaitForVsync`), `runtime/src/gx2/gx2_resources.cpp`, `gx2_fast.h`, `draw_runs.h` |
| Display-list index / snapshot | `runtime/src/gx2/submitted_uniforms.h` (`DisplayListIndex`, `Snapshot`) |
| deko3d draw | `runtime/src/gfx/deko/draw.cpp` (`draw_impl`, `alu_continue`, `same_state_continue`, `direct_continue`, `prepare_stage`, `bind_stage`, `bind_vertex_streams`, `index_list`, `note_same_draw`, target/state cache), `batch_dk.{h,cpp}`, `dk_*.h` |
| Uniform packing | `runtime/src/gfx/deko/shaders_dk.cpp` (`UniformCache`, `pack_uniforms_cached`, `program_hash_*`, `hash_words4`, `shader_combo_state_hash`) |
| deko3d backend/passes | `runtime/src/gfx/deko/backend.cpp`, `surfaces.cpp`, `gpu_sync.cpp`, `memory.cpp` (`guest_upload`, `stream_alloc`), `descriptors.cpp` |
| Cache maintenance | `runtime/src/platform/switch_cache.{h,cpp}` (`defer_guest_slow`, `flush_deferred_slow`, `drain_render_cleans`) |
| Threads/cores | `runtime/src/threads.cpp`, `runtime/src/platform/host_switch.h`, `runtime/src/platform/cores_switch.*` |
| Evidence files | `docs/xboss0-core-analysis.md`, `docs/xboss0-30fps-plan.md`, `docs/xboss0-30fps-status.md`, `build/wl/diag_xboss-scene.txt`, `build/wl/diag_xboss_session.log`, `build/prof/opt6_hitch_report.txt`, `build/prof/current_xboss0_*.txt` |
