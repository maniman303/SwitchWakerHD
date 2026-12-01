# Same-state draw runs at draw time (O1, deko3d): what ships, what the console measured, and the review

Status: implemented, default **on** (`WWHD_DK_RUNS`/`WWHD_DK_REPLAY`/`WWHD_DK_DIRECT`). Net render-thread time in
the dense grass view: **about -0.7 ms/frame** (replay -2.6, detection +1.9) when the scene is steady, at 2x
shadows. Those figures are for the hook-based detection and the 2-piece replay; 6.3 (C) moved the detection into
`apply_regs` and the renderer and 6.5 (E) replays a continuation directly (both 2026-12-01), neither measured on the
console yet.
This page is the record: the mechanism, every console A/B, then the review of the approach
against the **game's own source** (`decomp/wwhd_src`), which is where the next real win is.

Related: [grass-batching-o1-replay-plan.md](grass-batching-o1-replay-plan.md) (design and history),
[grass-batching-alternatives.md](grass-batching-alternatives.md) (the options O0-O9),
[deko-draw-runs-plan.md](deko-draw-runs-plan.md) (the instanced-variant plan),
[deko3d-plan.md](deko3d-plan.md).

## 1. What is in the tree

gx2's run machinery (`runtime/src/gx2/draw_runs.h`) is **not** used as a hold for deko3d, and deko3d no longer hooks the
command loop at all (6.3 (C), implemented): every draw executes at its recorded position and the renderer decides whether
it continues the previous one.

1. `apply_regs` (`gx2_core.cpp`), where the register file is written, keeps one flag: `draw_batch::state_broken()`
   (`gfx/draw_batch.h`). A changed word that is not a vertex-shader uniform block **address** (word 0 of
   `SQ_VTX_UNIFORM_BLOCK_*`) sets it; the uniform (ALU) registers are compared against the file while the state is still
   clean, so a write that repeats their values does not end a sequence, and once it is broken they are copied as before
   (no comparison). `execute_one` sets it for every command that is neither a register write nor a draw (`OP_NOP`,
   `OP_DEBUG_CONTEXT` and `OP_CALL` excepted), and `set_context` / `gx2_ss_load` for a state load.
2. `gfx/deko/draw.cpp` keeps `SameStateDraw` (`:668`): the last full draw's shader, arguments, program registers, block
   addresses, `stateEpoch`, `gs.epoch` and frame, and whether that draw may start a sequence at all — the renderer's
   `can_hold` (`gfx/deko/batch_dk.cpp:51-70`: the three grass vertex-program sizes 832/1120/1648, no geometry shader, and
   every bound vertex-shader block covered by the submitted-uniforms snapshot). `note_same_draw` (`:1643`) records it
   after every full draw and clears the flag: the state that draw bound is the new reference. A full draw sets the flag
   for its own duration, so one that bails out (a skipped draw, a full stream) leaves no continuation behind it.
3. `same_state_continue` (`:1604-1641`) is asked first in `draw_impl`: the same arguments, programs and block addresses,
   the same frame and epochs, and `state_broken()` clear. It changes one block (the grass: one draw a tuft, its own
   matrix block) and, with `WWHD_DK_DIRECT` on, replays it directly (6.5): copy that block into the frame stream, bind it,
   repack the support block when the shader reads it through one, and issue the draw with `instances = 1`. With it off (or
   with several blocks changed) it builds a 2-piece `draw_batch::Batch` (piece 0 = the previous draw, already drawn;
   piece 1 = this one) and calls `plan_replay`/`replay_pieces` (`:1502-1597`). A draw that is not a continuation is drawn
   fully and becomes the new start.

Switches (Dev tab, not saved; `settings.ini [dev]` only for developer variables):

- `WWHD_DK_RUNS` / "Same-state draw runs": whether a draw may start a sequence (`can_hold`), on by default (`=0` turns
  it off).
- `WWHD_DK_REPLAY` / "Replay same-state draws": `0` detects but draws every draw fully (the detection-only
  diagnostic), `1` replays. `drawruns 0` is the only true baseline.
- `WWHD_DK_DIRECT` / "Replay continuations directly": how a continuation is replayed (6.5), on by default; `0` sends it
  through the planner and its 2-piece batch, which is what the A/B's second window needs.

Code map: `gfx/draw_batch.h` (`state_broken`), `gx2/gx2_core.cpp` (`apply_regs`, `execute_one`), `gfx/deko/batch_dk.{h,cpp}`
(`can_hold`, the switches), `gfx/deko/draw.cpp` (`SameStateDraw`, `same_state_continue`, `direct_plan`/`direct_continue`,
`note_same_draw`, `plan_replay`, `replay_pieces`). `gx2/draw_runs.h` is the Vulkan renderer's run machinery and is not
used on deko3d.

## 2. How the numbers are taken

`bench rec 900` (30 s at 30 fps) returns one row per presented frame:
`dt_us render_us main_us gpu_us passes draws behind control res`. `tools/switch/perf_test.py`
(`summarise`) reduces each recording to the arithmetic means over its 900 rows:

- `render_ms = mean(render_us) / 1000` - the whole render-thread frame;
- `main_ms = mean(main_us) / 1000`; `gpu_ms = median(sampled gpu_us) / 1000`;
- `fps = frames * 1e6 / sum(dt_us)`.

`perf_test.py toggle` runs ABBA x3 (6 recordings per side, 30 s each). Its final table prints only
`main` and `fps`; the `render` figures below are the six per-recording `[off]/[on] ... render` lines
(also in `build/perf/toggle_*_frames.json`). **It does not record the shadow scale, the FXAA setting or
the scene state**, which is the measurement problem in sections 5.4 and 6.4.

"off" = `drawruns 0`; "on" = `drawruns 1` + `drawreplay 1`; "detection" = `drawruns 1` + `drawreplay 0`.
Since 6.5, `drawdirect 0`/`1` splits the replay itself: `1` (the default) replays a continuation directly, `0`
through the planner and its 2-piece batch; "off" and "detection" are the same in either.

The scene: `perf_test.py`'s `outset_grass` ("Outset, Link in the tall grass: ~6900 draws"), warped to
and recorded after the harness reports `in game`. The result files record neither the clocks nor the
shadow scale; the port's clocks are the stock 1020 MHz CPU and the fixed 384 MHz GPU profile unless
sys-clk overrides them (`[dk] clocks` in the log).

## 3. The console A/B history

All values are `render_ms`; the mean is of the recordings listed.

### 3.1 Hold-based O1 (22:32-22:48, no shadow change)

| window | render | note |
|---|---|---|
| off | 25.14 | ordinary path |
| hold + piece replay | 24.92 | net -0.21 |
| hold only (declined) | 28.31 | +3.17 over off |
| replay only | 24.95 | -3.36 vs hold-only |

The replay was strong; the hold ate almost all of it. The hold was removed (draw-time O1).

### 3.2 Draw-time O1, first build (01:49-02:06, shadows 2x)

| window | render |
|---|---|
| off | 25.76 |
| replay | 25.11 (net -0.65) |
| detection | 27.51 (+1.75) |
| replay vs detection | 25.08 (-2.43) |

### 3.3 Inline grass whitelist + early-out (02:17-02:33)

| window | render |
|---|---|
| off (steady) | 25.15 |
| replay | 24.89 (net -0.26) |
| detection | 27.31 (+2.16) |
| replay vs detection | 24.86 (-2.45) |

### 3.4 `OP_CALL`/`OP_NOP`/`OP_DEBUG_CONTEXT` skip the hook (02:41-02:57)

| window | render |
|---|---|
| off (steady; one 19.38 window excluded) | 25.56 |
| replay | 24.84 (net -0.72) |
| detection | 27.52 (+1.96) |
| replay vs detection | 24.91 (-2.61) |

### 3.5 Per-draw `hook_needed` early-out (03:02-03:09) - reverted

`hook_needed` skipped the hook for non-grass draws with no sequence pending. It changed nothing on the
relative side (net -0.71, detection +1.93, replay -2.62), so it was reverted (NRO 03:20:35) rather than
kept.

**The first A/B of that build is also the first one that shows the scene problem clearly:**

| recording | 1 | 2 | 3 | 4 | 5 | 6 | mean (all) | mean (steady) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| off render | 20.05 | 26.11 | 26.04 | 19.94 | 19.92 | 26.16 | 23.04 | 26.10 |
| on render | 25.35 | 25.41 | 25.36 | 25.35 | 25.41 | 25.48 | 25.39 | 25.39 |
| off gpu | 27.9 | 31.7 | 31.8 | 28.2 | 28.2 | 32.0 | | |
| on gpu | 32.7 | 32.8 | 32.7 | 32.7 | 32.7 | 32.7 | | |

Three of the six **baseline** recordings are in a different GPU state (-6 ms of render, -4 ms of GPU,
same ~6 918 draws and same internal resolution). Read with all six, the feature looks 2.35 ms *slower*;
read with the three steady ones, 0.7 ms faster. That is not a defensible exclusion (see 5.4).

### 3.6 `drawreplay 0` vs `1` (03:10-03:18)

| window | render |
|---|---|
| detection (6 recordings) | 28.02, 28.00, 28.03, 28.08, 28.04, 28.00 -> 28.03 |
| replay (6 recordings) | 25.42, 25.41, 25.38, 25.44, 25.42, 25.40 -> 25.41 |

This run has no light windows: replay -2.62 ms against detection, tight on both sides.

### 3.7 What the history says

- The replay consistently saves **2.4-2.6 ms/frame** over drawing every draw fully.
- The detection consistently costs **1.8-2.2 ms/frame** over the no-detection baseline.
- The net of the feature is therefore **0.6-0.7 ms/frame**, which is inside the baseline's
  run-to-run spread in this scene (19.9-26.2 ms).
- `hook_needed`, which removed the hook from non-grass draws, did not change that: the detection cost is
  not "the hook on the other draws".

## 4. The game source view

### 4.1 The draw site

`dGrass_packet_c::draw` (`decomp/wwhd_src/d/d_grass.cpp:790-931`) is the whole cost:

- once per pass: the model's shader/display list (`GX2CallDisplayList`, `:809`), the pass's uniform
  blocks (`:816-836`, in pass 0 from the render context, in passes 1/2 from the packet), the texture
  (`:846`) and the render state (`:847-856`);
- then, for up to 64 rooms (`:877`): the room's shader packet (`mpGetShape`, only when the pass is not
  0, `:879`), and for every clump in the room's linked list that is not culled:
  `mpGetShape(packet)` (`:892-896`) - which binds the clump's matrix - and, only when the shape kind
  changes, `Shape_bind` (`:898-912`), then

  ```cpp
  GX2DrawIndexedEx(prim, count, indexFormat, indexStorage, 0, /* instances */ 1);
  ```

  (`:913-921`). One draw, one instance, per clump, from one of the packet's two shared index buffers.

`update()` (`:1091-1152`) computes the matrices first (104 wind slots), culls the 1500 clump slots
(`J3DUClipper__clip`, `mInitFlags |= 2` for a culled one) and enters the *packet* into the **opaque** draw
buffer (`:1149`). Which passes then draw that buffer is the renderer's; `draw()` is written for passes
0-3 (per-pass material collections, `:793-836`) and pass 0 takes the room block from the render context.
How many passes reach the site in the tested scene is unverified (section 8.4).

### 4.2 The per-clump state is one 48-byte matrix block

`buildShaders()` (`:1474-1551`) runs after the update, before the frame is submitted, and for every
visible clump copies `dGrass_data_c::mModelMtx` (48 bytes, at `+0x10`) into **its own packet**
`mModelPackets[i]` at `+0x74`, in **draw order** (`packetOffset += 0xA8`, `:1543-1546`). The packet is
`ModelPacket`, 168 = 0xA8 bytes, matrix at 0x74 (`include/d/d_grass.h:252-261`); the packet's
`mModelPackets[1500]` is one array at `+0x1B050`, and `mShaderPackets[64]` (0x364 each) holds the
per-room blocks.

Consequences the O1 design did not use:

- the per-instance data is **already an instance array**: contiguous, fixed stride 0xA8, matrix at
  +0x74, in exactly the order the clumps are drawn;
- the matrices are written **before submission**, which is why `submitted_uniform_covers` holds for them
  and why the replay may read the blocks from the snapshot;
- the block a clump binds carries its 48-byte matrix (three `vec4`); its exact size is the material's
  block size, which the renderer reads from the register (the replay's 256-byte binding is alignment,
  not data).

### 4.3 Why this path is the ordinary one

`cmake/Decomp.cmake` turns `WWHD_NATIVE_DRAW` **off** for `WWHD_SWITCH` ("Native draw packets use
Vulkan's record worker. deko3d keeps the ordinary GX2 command path"), so the grass site's own packet
hooks (`decomp/wwhd_src/include/port_native_draw.h`, `PORT_NATIVE_GRASS`, and the calls at
`d_grass.cpp:857-928`) are compiled out on this build. On Vulkan the site hands the render thread a
packet and one instance per clump, and the port draws the instances without the per-draw state path
(`gfx/vulkan/draw.cpp:6368+`, `native_shaders`). On deko3d every clump is a full command path entry.

### 4.4 What changes between two clumps

In pass 0, a clump's only state change is `GX2SetVertexUniformBlock` for its own matrix
(`gx2_resources.cpp:263` -> one `OP_SET_REGS` of the block window), and `Shape_bind` when the
animated/static kind alternates. `write_breaks` deliberately lets the block-address write through, so the
gx2 side does see these as continuations: the run structure in the source is "one sequence per pass, one
piece per visible clump", which is what `[dk] draw runs per frame` reports.

## 5. Mistakes in the previous revision of this page

1. **"The variant needs ~256 pieces per 64 KiB chunk because the matrix block is 256 bytes."** Wrong. 256
   bytes is deko3d's *binding alignment* (`DK_UNIFORM_BUF_ALIGNMENT`), not the data stride. The matrix is
   48 bytes, so a 64 KiB binding (`DK_UNIFORM_BUF_MAX_SIZE`) holds **1365** pieces: the whole view's
   grass in one bind, not "2-4 instanced draws".
2. **"The replay is still one draw per tuft" was framed as inherent to O1.** It is inherent to the
   *game's loop* (`dGrass_packet_c::draw`), and the source shows the data is already in instance order
   with a uniform stride (4.2). So the instanced draw is not a data-packing problem at all; it is one
   shape bind and one `instances = n` draw per room.
3. **"The baseline includes `note_same_draw`, which inflates the measured net."** Wrong: `note_same_draw`
   runs after every full draw in *both* windows, so it cancels in the comparison. It only inflates the
   absolute numbers against a build without the code. Gating it would clean the baseline but would not
   change the net.
4. **The light windows were excluded on vibes.** They are not a rare outlier: in the 03:02 run they are
   half the baseline, and excluding exactly the baseline's fast windows makes a -0.7 ms feature look like
   a win when the honest mean over all six recordings is +2.35 ms (worse). The cause is unidentified
   (GPU 28 vs 32 ms, render 20 vs 26, same draws and resolution); until it is identified, the 0.7 ms net
   is not separable from scene drift. Fix the measurement before trusting any number (6.4).
5. **"~500 replayed draws/frame"** was quoted from the log line without keeping runs and pieces apart
   (`~500 replayed (N pieces, ... support pushes)`), and it conflicts with the earlier census of ~1276
   run draws (`deko-draw-runs-plan.md`, finding 1). The two numbers are not comparable without the exact
   line. Bounds from the measured 2.6 ms: at most 2.6 / 4.3 us = ~600 pieces if a replay cost nothing,
   ~1 300 if it still costs 2.3 us; so the coverage is in the 600-1 300 range, not 500 draws.
6. **"At 2x shadows the CPU saving cannot show as frame time"** is right for `fps` but was used to wave
   away the result: `render_ms` is still the metric and it does move. State it as headroom instead: the
   render thread is at 25.6 of a 33.3 ms budget, so a 0.7 ms saving changes no frame, in either direction.
7. **The detection cost was attributed to the gx2 hook without evidence.** `hook_needed` disproved the
   "non-grass draws" part (3.5): it changed nothing. What remains is `OP_SET_REGS` (`write_breaks`
   compares the payload while a sequence is live) and the per-clump checks in `same_state_continue`.
   `[gx2]`'s `breakWrite`/`breakOp`/`notAllowed` counters distinguish them; the page never printed them.
8. **The grass predicate is a proxy that was never checked against the source.** "The three VS sizes are
   the grass" comes from the Vulkan `kGrassVs` comment, not from the decomp's material set. The source
   says the site has per-pass material collections (`grass_Collection`, `:46`) and two shapes
   (animated/static). Counting the site's draws against the replayed pieces (4.4) would tell whether the
   predicate covers all of them; the page never did.
9. **The `2x shadow` A/B was the wrong target and was known to be.** The player's saving is render-thread
   time; at 2x shadows the GPU is the frame limit (GPU 32.7 vs render 25.4). The A/B should run at the
   player-default shadow scale (or a CPU-bound view) and record the scale. The user's saved 2x stays 2x;
   the test build must not change it.

## 6. Optimizations the game source actually supports

Ordered by expected value per risk. (A) and (B) both replace the per-clump draw; (C) and (E) shrink the
existing O1.

### 6.1 (A) One instanced draw per room, from a compact matrix array

`buildShaders()` already writes the visible clumps' matrices in draw order. Write them into a **compact
48-byte array** as well (`count` matrices, ~60 KB/frame for ~1 250 clumps) and let the renderer bind that
array once: `dkCmdBufBindUniformBuffers(Vertex, slot, {base, 48 * count})`, and draw once per room with
`instances = room clumps` and the vertex shader reading `uf_blockVS<slot>[3 * gl_InstanceID + e]` (the
stride is the matrix's 3 `vec4`, provided the block carries only the matrix - check its size first). Two
shapes per room mean at most two draws per room (~22 rooms). The 64 KiB cap is not reached (1365
matrices), so there is no chunking or scratch at all. deko's uam knows the GL built-in name, not the
Vulkan one: the variant must emit `gl_InstanceID` (`gfx/deko/glsl_convert.cpp:159-190` drops the
Vulkan alias).

- Removes: ~1 250 of the ~1 250 clump draws, their block copies, their two deko commands, and the whole
  detection.
- Cost: a decomp edit (the compact array; the packet copy can stay for passes that need it), a vertex
  shader variant (an index shift, `deko-draw-runs-plan.md`'s finding 4), a shader-template entry
  (issue #88), and a per-shape split.
- Risk: medium-high, visible if wrong (missing/exploded tufts), checkable with a screenshot diff and the
  draw-run counters.
- Bound: the whole grass is ~17 % of a 7 200-draw frame (`deko-draw-runs-plan.md`), so this is a
  4-6 ms/frame lever in that view, not a 10 ms one.

### 6.2 (B) Instance-rate attributes over the game's own packet array

The same instanced draw without touching `buildShaders`: bind `mModelPackets` (`+0x1B050`) as a vertex
buffer stream with `stride = 0xA8`, `divisor = 1` (deko3d `DkVtxBufferState`, `include/deko3d.h:1111`)
and three `4x32` attributes at offsets 0x74/0x84/0x94; `instances = count` gives every clump its matrix.
No copy, no 64 KiB limit, no decomp change.

- The shader still has to read the matrix from attributes instead of `uf_blockVS`, and the existing
  Vulkan rewrite is not a drop-in: `native_shaders` refuses a block that the program reads as a buffer
  (`gfx/vulkan/draw.cpp`, "an instance block read as a buffer"). The grass VS must be checked for fixed
  read indices (three `vec4`) first.
- Upload: the array is 0xA8 x 1500 = 252 KB of guest memory; only the used prefix (0xA8 x visible) needs
  to reach the GPU, ~60 KB for the visible clumps, the same order as (A).
- Risk: medium. Cheaper than (A) if the rewrite is accepted; otherwise (A) is simpler to reason about.

### 6.3 (C) Move the detection out of the command loop

The renderer already holds everything `same_state_continue` compares except "nothing but block addresses
changed since the last draw". Maintain that as one flag set where the register file is written (the
`apply_regs` loop already walks the changed words), consumed and reset by the draw; then the renderer
decides a continuation with no gx2 hook and no per-command switch. This is worth at most the measured
1.9 ms, and its real size is not yet known (5.7): measure `[gx2]`'s counters before building it.

**Implemented (2026-12-01).** `draw_batch::state_broken()` (`gfx/draw_batch.h`) is set by
`gx2_core.cpp apply_regs` for a changed word that is not a vertex-shader block address, by `execute_one`
for a command that is neither a register write nor a draw, and by `set_context`/`gx2_ss_load`; the renderer
clears it in `note_same_draw` and reads it in `same_state_continue`. On deko3d `draw_runs::any_on()` and
`draw_runs::intercept_regs()` are now false, so the command loop has no run logic at all: no `before_op`,
no `write_breaks`, no `g_last`. `draw_batch::continues()` and `draw_batch::runs_requested()` are gone with
the hook; the sequence start (`can_hold`) moved into the renderer, which asks it once per full draw instead
of once per sequence start.

Two costs stay by construction, and both are measured by the `[dk] draw runs` line rather than by `[gx2]`
(whose counters no longer exist on deko3d):

- a changed uniform (ALU) register still ends a sequence, and the values are still compared while the state
  is clean (exactly the comparison `write_breaks` did for every write); once broken they are copied without
  one, as before;
- `can_hold` (the grass programs plus the 16-block coverage scan) now runs after every full draw, where it
  ran only when a sequence started. It is declined by one load for every draw that is not the grass.

What to read on the console: `[dk] draw runs per frame` should show the same replayed count as before, with
`state changed` accounting for the rest (that reason used to be `[gx2]`'s `breakWrite`/`breakOp`). A drop in
the replayed count is the ALU compare above, i.e. a register the game rewrites between two clumps.

**Console, 2026-12-01** (`outset_grass`, 900-frame windows, clock frozen, `control` throughout, 6 900 draws,
sys-clk at CPU 1581 / GPU 537 MHz - so the ms are smaller than they would be at the port's 1020/384):
`drawruns 0` 26.45 ms, `drawruns 1` + `drawreplay 0` 27.89 ms, the shipped window 24.81 ms - **detection
+1.44 ms/frame, replay -3.08 ms, net -1.64 ms**, reproduced with the windows in either order (sd 0.01 ms).
So the hook is gone but the detection is not: it is ~1.3 us per grass draw (1 100 candidates a frame), spent
in `same_state_continue`'s own checks - `is_occlusion`'s two program lookups are the only non-trivial part of
that list, and they are the next lever, not the hook.

Fixed on the same day: `can_hold` ran its 16-block `submitted_uniform_covers` scan after **every full draw**,
which is pointless with `drawreplay 0` (nothing will be replayed) and cost 0.9 ms in that window; the scan now
needs `replay_on()` (each replayed block is checked again in `same_state_continue` anyway).

**Where the detection's time actually is** (instrumented on that console run). `WWHD_DK_RUNS_TIME=1` (a test:
`[dk] draw runs time` in the 5 s stats) times `same_state_continue` past its `s.valid` early-out and
`note_same_draw`; `[dk] draw runs detection` counts the `is_occlusion` queries that get past the size test. The
times include the timer's own two clock reads (~50-100 ns a call), so the code is slightly cheaper than shown:

| window | `same_state_continue` | `note_same_draw` | `is_occlusion` |
|---|---|---|---|
| `drawruns 0` | 0 calls | 231 us in 6 889 calls | 0 |
| `drawruns 1, drawreplay 0` | 259 us in 6 156 calls (42 ns each) | 571 us in 6 896 calls | 0 |
| shipped | 1 077 us in 1 230 calls (0.88 us each: the replay is inside) | 1 628 us in 5 781 calls | 3 checks/frame |

So 6.3 did what it was for: the detection left in the command loop is **0.6 ms a frame** in the detection-only
window (259 us of checks + 340 us more in `note_same_draw`), not the 1.9 ms the hook cost. And `is_occlusion` costs
the grass **nothing** - the size test rejects every grass draw (the 3 queries a frame are other programs), so the
guess above that its two program lookups were the next lever was wrong; the counters disproved it (5.7).

What the A/B still reports as +1.3-1.4 ms for `drawreplay 0` is therefore mostly not detection code: the GPU time
co-moves with the window (31.4 -> 32.9 ms) and the frame sits at the GPU limit, which is the effect 5.4 warns
about. 0.6 ms of that gap is measured code, the other ~0.8 ms is the frame's own state.

The instrumented numbers also say where the remaining render-thread time is in the shipped window:
`note_same_draw` is 1.6 ms a frame for 5 781 full draws - after the replay itself (1 077 us for 1 230
continuations, ~0.9 us each including the copy, the bind and the draw), the biggest single item of the feature.
Splitting `can_hold`'s scan out of it is the next thing to measure.

**Step 1 of that follow-up (same day): the coverage scan, memoized.** `can_hold` and `same_state_continue`
asked `gx2::submitted_uniform_covers` - a binary search over every block the display list bound, hundreds in a
grass pass - for the same blocks at every sequence start and every clump: 21 324 asks a frame. A hashed 64-slot
memo left 6 992 of them searches, because the stream of per-clump addresses evicted the 15 shared entries; one
memo entry per vertex-shader block index (16 entries, keyed by the snapshot id, the address and the size) answers
the same slots over and over: **6 185 searches, 15 139 hits** (`[dk] draw runs coverage`, printed with
`WWHD_DK_RUNS_TIME=1`; the counters themselves are only driven with that switch, so the shipped build pays
nothing for them). Measured in
`outset_grass` (900-frame windows, 4 a side, interleaved ABCCBA x2): runs off 26.96 ms, detection only 27.29
(**+0.33**), shipped 24.67 (**net -2.29 ms**, from -1.6 to -2.0 before). The detection is now a third of a
millisecond, from 1.9 ms with the hook; and the shipped window's picture is pixel-identical to `drawruns 0`
(mean diff 0, bbox none).

What is left of the feature in the shipped window is then: 1 100 continuations at ~0.9 us each (the copy, the
bind, the support pack and the draw - step 2) and the ~5 700 full draws' `note_same_draw`.

**Step 2 (same day): the support pack, per continuation.** Only vertex-shader block addresses move between two
clumps and `pack_uniforms_cached` re-read every remapped entry (and the `c.regs` range, the alpha ref, the viewport
entries, the texture scales) on every call. It now takes a `sameState` flag (set by `direct_continue`, whose
grammar is exactly "no register changed but a block address"): a block that did not move copies what it copied
last time, a register-sourced entry is skipped, and the register fields are left as the last pack wrote them.
The picture is unchanged (mean diff 0 against `drawruns 0`), but the win is small: the instrumented pack is
**508 us/frame** for 1 100 continuations (0.46 us, and the draw command 108 us, the checks 412 us), and its cost
is the per-call overhead (the stream slice and the push), not the entries that were re-copied: -0.04 us per
continuation, +0.17 ms on the net (-2.29 -> -2.46 in the next boot). Kept because it is a strict
improvement, but it is not the lever the estimate suggested.

Where the feature's remaining time is, measured: the replay 1 028 us/frame for 1 230 continuations (0.84 us:
pack 0.46, draw 0.10, the rest the checks and the coverage probe) and `note_same_draw` 1 165 us for 5 784 calls.
Both are now small per call and numerous - the next real step is to stop needing one of each per draw, i.e. 6.1.

### 6.4 (D) Make the measurement trustworthy

`perf_test.py toggle` should record, per recording, the shadow scale, FXAA, internal resolution and the
`[dk]` draw/run counts, and the comparison should check that both sides have the same scene fingerprint
(GPU time, draws) before subtracting means. Run the grass A/B at the player-default shadow scale and/or in
a render-thread-bound view (the village), not at 2x shadows. Until then the 0.7 ms is a claim, not a
result.

### 6.5 (E) Make a continuation cheaper than a 2-piece run

`same_state_continue` builds a `Batch` and calls `plan_replay` for every continuation: a 16-block scan,
the remapped-group test, a scratch allocation of `2 x 256` bytes for one used piece, and a draw command
per piece. A continuation already knows its single changed block and slot; copying that block, binding it
and drawing would skip the planner. Expected 0.1-0.3 ms at ~1 250 continuations; no correctness change
(the same `plan_replay` accept conditions must still be checked once per sequence).

**Implemented (2026-12-01), `WWHD_DK_DIRECT` / "Replay continuations directly", default on.**
`same_state_continue` takes the direct path when exactly one block changed (`direct_continue` in
`gfx/deko/draw.cpp`): the block's size word is the one `plan_replay` would compute, `direct_plan` works out
its slot/remapped group/binding **once per sequence** (it is cleared by `note_same_draw`, and again when the
block or its size changes), and every following draw copies `min(size, bound)` bytes into a `bound`-byte
slice of the frame stream, zero-fills the tail, binds it to the slot, repacks the support block when the
shader reads the block through it, and issues one draw. The planner and `g_sameBatch` are still used for a
continuation that changes more than one block, and by the renderer's held-run path.

- Removed per continuation: the 16-block `run.blocks` scan and the remapped-group test (once per sequence
  now), the 128-byte `addrs[2][16]` copy, the `ReplayBlock`/`ReplayPlan` build, and half the scratch
  (`bound` instead of `2 x bound`). The accept conditions are the same ones, checked in the same order.
- The A/B: `[dk] draw runs per frame` now prints `direct` next to `pieces`; with the switch off that count is
  0 and every continuation goes through `plan_replay`. `drawdirect 0|1` on the debug server, "Replay
  continuations directly" in the Dev tab.
- Unmeasured on the console: the 0.1-0.3 ms above is the estimate from the per-continuation work removed.
- **Console, 2026-12-01**: `drawdirect 0` 25.23 ms vs `1` 24.81 ms in `outset_grass` (900-frame windows, 6 a
  side, sd 0.05) = **-0.42 ms/frame**, with 1 100 continuations a frame, all of them direct, none declined, and no
  stream slice for the block (the grass reads it through its support entry). The estimate was low by ~40 %; the
  picture was verified identical to the planner's (pixel diff 0).

### 6.6 Do not

- Micro-optimising the gx2 hook further (3.5: no effect).
- A 256-byte-stride UBO array (five times the bytes for the same matrices; 6.1 does 48).
- Baking the clump transform into the vertices: the matrices are animated every frame (4.1), so it would
  re-transform ~1 250 x 64 vertices per frame on the thread we are trying to unload.

## 7. Recommendation

The O1 is correct and small: it never changes the picture, it is on by default, and it is worth about
0.7 ms of render-thread headroom on the steady windows of the dense grass at 2x shadows - a number the
baseline's spread does not let this page confirm (5.4). Keep it, but do not call it a win on the
console's frame rate: in that scene the frame is capped and the GPU is the limit.

The source says the real lever is not a cheaper per-clump path, it is **not issuing per-clump draws**,
and the game has already built the instance data for it (4.2). 6.1 (compact array, one instanced draw per
room) is the version that needs no per-frame gathering and no 64 KiB chunking; 6.2 is the version that
needs no decomp change. If one of them lands, the grass leaves the run detector entirely and O1's net
becomes ~0 in that view; at that point `WWHD_DK_RUNS` should be re-measured (and probably defaulted off,
since its remaining value would be other run groups).

## 8. Open questions

1. Why are half of some baseline recordings in a 20 ms / 28 ms GPU state? (the shadow map, the sun, the
   camera?) `perf_test.py` does not record enough state to answer it; see 6.4.
2. How many pieces does the run detection actually cover per frame in `outset_grass`, and what breaks the
   rest: the `[dk] draw runs per frame` line and `[gx2]`'s `breakWrite`/`breakOp`/`notAllowed` counters.
   *Answered for the draw-time O1 (2026-12-01): `outset_grass` replays 1 100 continuations a frame with
   `declined: none` - nothing breaks them, the grass is one sequence per pass - and the detection's own time is
   0.6 ms (`[dk] draw runs time` with `WWHD_DK_RUNS_TIME=1`; 6.3). `[gx2]`'s counters are the Vulkan
   renderer's now.*
3. Does the grass vertex program read its matrix block at fixed indices (3 `vec4`), or as a buffer with a
   dynamic index? That decides 6.1 vs 6.2 (read the translated VS from `shadercache_gl.bin`, or log it in
   `gfx/deko/shaders_dk.cpp`).
4. Is the grass site ever drawn in a pass other than 0 (the shadow map's casters)? If so, an instanced
   path has to cover it too.
