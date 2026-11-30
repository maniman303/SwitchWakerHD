# Grass batching: the alternatives, reviewed (2026-11-30)

Research note for [docs/deko-draw-runs-plan.md](deko-draw-runs-plan.md). The plan's instanced
variant is kept as option O0; this page asks what else would remove the same per-draw CPU, how each
option compares, and which one is most likely to pay first. No code is changed here.

Measurements quoted are the ones already in the tree: ~7 200 draws and `render thread busy
972-980 ms/s` in the dense Outset view ([eden-automation.md](eden-automation.md)), 4.3-4.4 us per
draw at ~6 900 draws ([switch-port.md](switch-port.md), round 42), and ~22.4 runs of ~57 pieces
(~1 276 draws) held by gx2 with an accepting hook ([deko-draw-runs-plan.md](deko-draw-runs-plan.md),
finding 1).

## Executive summary

- The measured run census bounds the prize: **~1 276 of ~7 200 draws** are in a same-state run.
  Making each piece cheap is worth **3.5-5 ms a frame** in the render-thread-bound views; the rest of
  the frame is untouched.
- **O1 (renderer-side replay, no shader variant) is the most probable first step.** It reuses the
  measured run detection, needs no new DKSH, no GLSL retention and no shader-template entry, covers
  cases the variant must refuse, and is pixel-identical if the support patch is exact. Expected:
  3.5-4.8 ms.
- **O0 (the current instanced variant) stays as phase 2.** Its incremental gain over O1 is the
  per-piece bind/draw and the support repack, an estimated **0.4-1.3 ms**, plus fewer GPU commands.
  Do it if O1 leaves the dense view over 33.3 ms.
- **O2 (native draw packets on deko3d) is the long-term architecture**, not the next milestone: it
  covers all packet sites and the register traffic, but it changes the Switch game build and depends
  on a deko port of the Vulkan packet renderer.
- Two concrete corrections to the current plan: deko's uam has **no `gl_InstanceIndex`** (use
  `gl_InstanceID` and zero Cemu's R0 prologue, or an instance attribute), and the **support block**
  cannot be handled by the plain inner-index shift if a changed block is remapped into `ufBlock`
  (measure it first).

## 1. What is actually being bought

The run census bounds every option that works through `draw_runs`: about **1 276 of ~7 200 draws**
are in a same-state run. If a batched/replayed piece costs 0.3-1.5 us instead of 4.3-4.4 us, the
saving is **3.5-5.0 ms a frame** - enough to move a 35 ms frame under the 33.3 ms budget in the
render-thread-bound views, and worth much less where the GPU is the limit (Outset's tall grass at
384 MHz is GPU-bound: 34 ms render thread, GPU behind 100%). Whatever is not in a run - most of the
shadow pass, objects whose state changes, post-processing - is untouched. (The census does not split
the runs by pass yet; the hook can log it, section 6.)

That bound matters when reading the options below: an option that only makes the grass draw cheaper
cannot save more than roughly 5 ms by itself; an option that also covers the other ~5 900 draws has a
higher ceiling but a much larger correctness surface.

## 2. How the game, Cemu and the deko3d port get there

### 2.1 The decompiled game

`dGrass_packet_c::draw()` walks each room's linked list of `dGrass_data_c` and draws every clump
separately:

```cpp
// decomp/wwhd_src/d/d_grass.cpp, ~919
GX2DrawIndexedEx(prim, count, indexFormat, indexStorage, 0, /*instances*/ 1);
```

All clumps share the same mesh and index buffer; what changes per clump is the uniform block that
carries its transform. The transform data already exists in guest memory: `dGrass_data_c::mModelMtx`
and `dGrass_anm_c::mAnimMtx` (48 bytes each, `decomp/wwhd_src/include/d/d_grass.h`), and
`ModelPacket::mModelMtx` is another 48-byte matrix of the same layout. The block is set immediately
before the draw
(`ModelPacket_getShape`/the engine's uniform bind), which is exactly why `draw_runs` sees a run whose
pieces differ only in the vertex-shader block address.

The decomp already has hooks for this site (`decomp/wwhd_src/include/port_native_draw.h`,
`PORT_NATIVE_GRASS`), and the Vulkan fast build has a batching path for the site's instances
(whether a given grass shader takes the shader rewrite depends on how it reads its block).
**On Switch they are compiled out**:
`cmake/Decomp.cmake` lines 225-229 turn `WWHD_NATIVE_DRAW` off for `WWHD_SWITCH`, so every clump
goes through the ordinary GX2 register path. That is the root of the cost.

### 2.2 Cemu's translation

Cemu decompiles each guest shader once per shader state and emits one GLSL text with two branches.
The relevant pieces are:

- a guest constant bank read as a whole becomes
  `UNIFORM_BUFFER_LAYOUT(...) uniform uniformBlockVS<i> { vec4 uf_blockVS<i>[n]; };`
  (`LatteDecompilerEmitGLSLHeader.hpp`, `_emitUniformBuffers`);
- accesses are emitted as `uf_blockVS<i>[<index>]` (`LatteDecompilerEmitGLSL.cpp`, ~764), with the
  bank number glued to the name;
- loose/remapped entries (uniform registers and some uniform-bank entries) become members of the
  `ufBlock` support UBO;
- the Vulkan branch defines `gl_InstanceID` as `gl_InstanceIndex` and initialises R0 with it
  (`R0i`/`R0f` = `ivec4(gl_VertexID, 0, 0, gl_InstanceID)`, `LatteDecompilerEmitGLSL.cpp` ~4044).

The deko3d path translates the **Vulkan branch** of that text (`glsl_to_deko`,
`runtime/src/gfx/deko/glsl_convert.cpp`), maps every uniform block to a deko3d UBO slot, and turns
the support UBO into one flat UBO. A per-draw cost is therefore not translation: it is looking up
the shader, uploading its guest blocks and packing the support UBO, then binding and drawing.

Cemu itself does not batch these draws: its Vulkan renderer binds each guest block as a UBO range
for the draw it is given. The port's Vulkan batch is an addition on top of Cemu's GLSL, not part of
Cemu.

This is the important "what could be remade" answer: **the decompiler does not need to change**. The
per-clump matrix is a normal guest uniform block; the batching opportunity is in the runtime, after
translation, either by drawing the existing shader with an array of blocks (O0/O1) or by replaying
the same draw with new blocks (O1/O2). What is remade is the draw submission, not the shader
translation.

### 2.3 The deko3d draw path today

`gfx/deko/draw.cpp` per draw does, in order: shader memo/lookup, `prepare_stage` for both stages
(guest uniform blocks are copied into the stream and bound; textures are looked up; the support UBO
is packed/pushed), target/fixed/vertex state (mostly memoised), and then

```cpp
dkCmdBufDrawIndexed(R.cmd, mode, indices.count, instances, 0, baseVertex - trim, 0);
```

`instances` is already a parameter (1 today). The run path's pieces all have `instances == 1`, so a
batched draw must either pass `instances = count` (the variant, O0) or replay each piece with
`instances = 1` (O1). Both are possible without changing the public draw API.

### 2.4 The GC-side reference (BlueWake)

BlueWake's renderer is in the RecompCore dependency, not in the sibling checkout, but its documented
behaviour is useful as a cross-check:

- its draw batching (`patches/recompcore/0110`, `DOL_AURORA_GXCORE_BATCH`) merges a draw with the
  pass's last command when the pipeline, vertex/pixel constants and textures are the same **and its
  vertices and indices follow on**; Adanmae went from ~6 400 to ~3 600 draws a frame, the sea from
  ~11 800 to ~4 600;
- it does **not** merge differently-transformed copies: a different transform is a different
  constant block, so it starts a new batch. `docs/status/OUTSET_DRAWS_2026-10-22.md` calls baking
  the transform into the vertices "the second step, not the first";
- "instanced scenery pairing" (`patches/recompcore/0098`) is for Smooth Motion's in-between frames
  (matching a grass/bush/palm copy to the previous frame's copy), not for rendering the copies in
  one draw;
- the GC frame in that dump is ~662 draws (the dump may not include all vegetation); a WWHD dense
  view is ~7 200. The GC-side code confirms the mechanics (same-state concatenation is safe and
  worth doing) but has no ready per-clump instancing to copy.

## 3. The options

### O0 - same-state runs + instanced variant (the current plan)

**Mechanism.** gx2 holds a run, gives the renderer `instances = count` and a `Batch` of the pieces'
16 vertex-block addresses. The renderer rewrites the vertex shader so `uf_blockVS<i>[e]` reads
`uf_blockVS<i>[stride * instance + e]`, binds all pieces' blocks as one UBO range, and issues one
instanced draw per chunk.

**Saves.** All the per-draw work except one gather/bind/draw per chunk: roughly 3.7-4.2 us per piece
(estimated from the 4.3-4.4 us total and the ~4.0 us of lookup/resources/state that collapses).

**Costs / risks.** A variant DKSH per (shader, mask, pieces), a shader rewrite that must be exact,
the 64 KiB uniform binding cap, source retention or cache readback, and the support-block rewrite if
the changed block's entries are remapped into `ufBlock`. A mistake is visible (missing tufts, vertex
explosions), which the plan's decline contract and screenshot diff are designed to catch.

**Confidence.** High for the concept (Vulkan proves it); medium for the deko-specific rewrite,
because two details in the current plan need work (section 6): `gl_InstanceIndex` is not available to
uam, and the support block cannot be handled by a plain inner-index shift.

### O1 - same-state replay inside the renderer (no shader variant)

**Mechanism.** Accept the same `Batch`, but instead of rewriting the shader, draw piece 0 normally
and then, for each remaining piece, upload only that piece's changed block(s), bind them, patch the
support UBO if the changed blocks feed it, and issue the same draw again with `instances = 1`.

This is the cheap version of the plan's own fallback: today a declined run goes back to gx2, which
re-enters `execute_one` and the whole draw path for every piece. O1 keeps the resolved state from
piece 0 and only repeats the per-piece data.

**Saves.** Everything that is provably identical between pieces: shader lookup, texture lookups,
target and fixed-state checks, vertex layout, index conversion, and the support packing when the
support block does not reference a changed block. The remaining cost is the block copy/bind, an
optional support patch, and the draw command: roughly 0.4-1.5 us per piece, i.e. **2.8-3.8 us saved
per piece, 3.5-4.8 ms a frame** at the measured run size.

**Costs / risks.** No shader variant, no DKSH compile, no GLSL retention, no 64 KiB cap, no
`gl_InstanceIndex` problem, and it is pixel-identical as long as the support patch copies exactly
what `pack_uniforms_into` copies (same shader, same blocks, `instances = 1`). Keep the plan's
refusals for the AO/sun-shadow/depth-downsample programs, grass-distance culling and captures;
unlike the variant, it need not refuse instance-rate attributes (it draws one instance at a time).
It does not reduce the GPU draw count; the command stream still has one draw per
piece, and the renderer still records `count` commands. It must be careful about the stream (reserve
or check before drawing, since it cannot decline after drawing piece 0), about `R.drawCount` and the
1024-draw submit cadence, and about traces/captures (decline when a trace or capture is active).

**Confidence.** High. Most of the code already exists: `prepare_stage` handles a block, the run's
`Batch` already has every piece's address, and `dkCmdBufDrawIndexed` already takes `instances`.
This is the **most probable first win**.

### O2 - native draw packets on deko3d (the decomp-level route)

**Mechanism.** Turn on the decomp's native packet hooks on Switch and implement the deko3d
counterpart of `gfxvk::packet_draw`: the first instance of a kind is lowered by the full draw path,
which captures the resolved shaders, targets, textures and fixed state; later instances only upload
their declared blocks (and vertex stream), bind, and draw. The Vulkan fast build already does this
for grass, trees, wood, flowers, magma, housi, wave, moya, vrkumo, JPA and layout, with
shader-rewrite batches on top.

**Saves.** The same per-instance work as O1, but for every packet site and every pass, not only for
runs gx2 happens to hold: potentially a larger fraction than the 1 276 runs (the shadow pass's J3D
casters are a separate path), and 7-13 ms if 3 500-5 000 instances each lose 2-3 us. It also removes
much of the register-write traffic (the profiler measured ~9 ms/frame of register commands, with its
own instrumentation on), which the grass runs do not.

**Costs / risks.** Very high. The native packet renderer is Vulkan-only today, is tied to the
Vulkan record worker (`WWHD_VK_SMOOTH`), and is off for `WWHD_SWITCH` for that reason
(`cmake/Decomp.cmake` 225-229 and 941-943). A deko port needs a packet lowering/state capture, a
register journal, per-site validation, and a new build configuration. It changes the game's command
stream, not just the renderer.

**Confidence.** Low for the next milestone; high as the long-term architecture if the port ever
adopts native packets on Switch. Keep it on the table, do not start it for grass alone.

### O3 - per-instance vertex stream instead of a UBO array

**Mechanism.** The Vulkan native batches' shader rewrite reads the instance block's entries from a
per-instance vertex attribute stream (`gfx/vulkan/draw.cpp`, `native_shaders`: `ivec4` attributes,
one 16-byte entry per read). For deko, the same idea would avoid the 64 KiB UBO cap and the
per-piece block gather: the blocks are copied once into one vertex buffer, and the GPU reads each
instance's entries through an instance-rate attribute.

**Saves.** Similar to O0 (one instanced draw per chunk) and lifts the piece cap. If the block is
read as a whole array with a dynamic index, the rewrite needs a local array filled from the
attributes (or a switch over the indices), which is more invasive than O0's index shift.

**Costs / risks.** A more complex GLSL rewrite, a new vertex buffer/attribute plumbing in
`VertexLayout` and the fetch shader, and the same instance-rate/geometry/streamout refusals. On
Maxwell, a local array with dynamic indexing may spill or be slower than a UBO read.

**Confidence.** Medium as a fallback if O0's 64 KiB cap or support block makes it impractical; not a
better first choice for the grass (the blocks are small and fit the UBO cap easily).

### O4 - source-level instancing for the grass packet

**Mechanism.** In `dGrass_packet_c::draw`, collect the clumps' matrices into a contiguous buffer and
issue one instanced draw per room/pass with a shader that reads the matrix array; set the material,
texture and render state once. The decomp already has the matrices and the mesh, and the native
packet path is the general form of this.

**Saves.** More complete than O0/O1: the run is defined by the game, not by gx2's "nothing else
changed" rule, so a room's grass can be one draw even if an unrelated register write would have
broken a gx2 run. It can also cover the shadow pass explicitly.

**Costs / risks.** A decomp change plus a shader variant, duplicated with whatever the runtime does;
it must preserve draw order, animation matrices and the game's culling. It is harder to validate
against the original than a renderer-only change and it couples the port to the decomp source.

**Confidence.** Medium. A reasonable second phase for grass specifically, but it does not help the
other repeated draws and it still needs the shader rewrite.

### O5 - bake the clump transform into the vertices

**Mechanism.** Concatenate each clump's transformed vertices into one large vertex buffer and draw
one mesh per cell/room with no per-instance block. This is what "static batching" does in engines
with static scenery, and what BlueWake's docs call the second step after draw fusion
(`bluewake/docs/status/OUTSET_DRAWS_2026-10-22.md`).

**Why it does not fit the grass.** The clump transform is animated: `dGrass_anm_c` holds the wind
and hit rotations and `ModelPacket::mModelMtx` is the per-frame result. Baking the *static* placement
would still need the animation applied per clump, which means a per-instance block/attribute and a
shader rewrite - i.e. O0/O3 again, plus a larger vertex buffer. Baking the *animated* vertices per
frame costs ~1 300 x 64 x 48 B = ~4 MB/frame of CPU transform and upload, on the thread we are trying
to unload.

**Where it could still help.** The "cut" (non-animated) grass variant, or distant clumps if a
distance LOD is added, could be baked once. That is a small subset; not the main lever.

**Confidence.** Rejected for animated grass; keep as a note for a future static/LOD path.

### O6 - cheaper per-draw path (no batching)

**Mechanism.** Shave the 4.3-4.4 us itself: more memos, faster lookups, prefetch, fewer binds.

**Saves.** The port has already done most of this (shader memo, target/fixed/UBO/texture memos, reg
generations, prefetch, vertex layout cache). The most recent fixed-state memos measured +0.03 and
+0.09 fps at Outset, and the remaining stage times look like cache misses, not redundant work.
A realistic remaining gain is a few tenths of a microsecond per draw, i.e. 1-2 ms at 7 200 draws,
with a lot of risk of regressions.

**Confidence.** Low as a standalone fix; useful as a complement to O0/O1 (e.g. a direct support
patch in the replay loop).

### O7 - fewer draws (quality options)

- **Grass draw distance** (already in Vulkan, `render::grass_distance`): drops distant tufts by
  their block. It reduces grass draws but changes the picture, is a player setting, and costs a
  per-tuft matrix read/distance test on the CPU. Not a default fix.
- **Shadow map LOD / fewer cascades / lower shadow resolution**: GPU and quality trade-offs, player
  choices, not this optimisation.
- **Alpha-only pixel shaders for shadow casters** (GPU spike G3): a GPU win, and a small CPU win in
  `prepare_stage`; complementary to O1/O0 but not a substitute.

**Confidence.** Useful as menu options for low-end play, not as the default grass fix.

### O8 - enable the existing index runs on deko3d

`gx2/draw_runs.h` already has index runs (consecutive indexed draws with the same primitive, index
type and base vertex, joined into one index range/ring). They are currently Vulkan-only
(`index_on()` starts with `render::vulkan()`). They merge split index ranges, not grass (the grass
uses the same vertices repeatedly), but enabling them on deko3d is a small experiment: the merged
draw is an ordinary indexed draw whose ring lives in runtime-owned guest address space, which the
deko index path already knows how to read and convert.

**Confidence.** Cheap to try, likely small. It does not touch the main run count.

### O9 - rejected for now

- **A helper thread for draw preparation**: the core 0/2 pair has ~60 % of a core free, but the
  renderer's state is order-dependent and deko3d records on one thread. The Vulkan draw threads do
  not translate to deko3d without a command-buffer redesign.
- **Command-buffer caching / replaying a recorded grass run**: deko3d has no patchable replay; memcpy
  and manual patching of GPU command memory is unsafe.
- **GPU-driven culling / multi-draw indirect**: Maxwell/deko3d has no multi-draw indirect; one
  command per draw remains. Culling on the CPU costs per draw, on the bottleneck thread.

## 4. Review

| Option | Draws removed / covered | CPU saving (est.) | Effort | Risk | Confidence | Verdict |
|---|---|---:|---:|---|---|---|
| O0 variant | ~1 276 held draws | 4.7-5.4 ms | high | medium | medium | keep; phase 2 |
| **O1 replay** | ~1 276 held draws | **3.5-4.8 ms** | **medium** | **low** | **high** | **first** |
| O2 native packets | packet instances (> runs; J3D casters separate) | 7-13 ms (if 3.5-5 k x 2-3 us) | very high | high | low (next milestone) | long-term |
| O3 attribute stream | ~1 276 | 4.5-5.3 ms | high | medium | medium-low | fallback for O0 |
| O4 source instancing | all grass per room/pass | 4-6 ms | high | medium-high | medium | later, grass only |
| O5 vertex baking | n/a for animated grass | negative | high | high | - | rejected |
| O6 micro-opts | all draws | 1-2 ms | medium | medium | low | complement |
| O7 fewer draws | grass subset | 1-3 ms (grass views) | low-medium | quality | high | menu option |
| O8 index runs | unknown, small | <1 ms | low | low | low | cheap experiment |
| O9 threading/caching | - | - | - | - | - | rejected |

The estimates are from the measured 4.3-4.4 us draw and its stage breakdown, not from a console A/B.
The only numbers that should decide anything are the console's `us per draw`, `render thread busy`
and fps in the same camera sweep.

## 5. Recommendation: replay first, variant second, packets later

**Do O1 first.** It uses the run detection that is already measured, needs no shader variant, no new
DKSH, no GLSL retention and no shader-template change, and it is pixel-identical if the support patch
is exact: every piece is drawn with the same shader and its own block, exactly as today. It also covers cases the variant
must refuse (instance-rate vertex attributes, shaders whose support block varies, a block layout the
rewrite cannot match). It should recover most of O0's CPU saving for a fraction of the work, and it
gives O0 a safe fallback: if a variant is not ready or the rewrite fails, replay the run instead of
falling all the way back to the full per-piece path.

**Then measure the residual.** If O1 brings the dense view under budget, stop. If it does not, the
remaining cost is the per-piece bind/draw and the support repack; O0 removes those. The expected
incremental gain of O0 over O1 is **0.4-1.3 ms a frame** (the per-piece loop, bind and draw), plus
the GPU command-count reduction. That is worth doing only if the console shows the frames are still
over 33.3 ms after O1.

**Keep O2 as the long-term direction.** If the port ever turns on native draw packets for the Switch,
the per-instance replay/batch is the general solution for the whole game, not just grass. It is not
the first step because it changes the game build and the command stream, and because the Vulkan
implementation depends on the Vulkan record worker.

**Keep O3/O4 as fallbacks/next phases.** O3 if the 64 KiB cap or the support block makes O0
unworkable; O4 if the game-side run definition is needed to cover the shadow pass or rooms whose
draws are split by unrelated commands. O5 is not applicable to animated grass. O6-O8 are
complements, not alternatives.

## 6. Corrections and traps for the current plan (O0)

These are the places where the plan's "reuse the Vulkan rewrite verbatim" needs a deko-specific
answer. They do not invalidate O0; they are the work O0 actually contains.

1. **`gl_InstanceIndex` is not available to uam.** `glsl_to_deko` rejects any `gl_InstanceIndex`
   left after conversion (`runtime/src/gfx/deko/glsl_convert.cpp` ~188), and uam's GLSL frontend
   declares only `gl_InstanceID` (`runtime/third_party/uam/builtin_variables.cpp` ~1022). The deko
   rewrite must use `gl_InstanceID` as the piece index. That is fine for a normal instanced draw
   (`firstInstance = 0`), but Cemu's vertex prologue also uses `gl_InstanceID`:
   `R0 = ivec4(gl_VertexID, 0, 0, gl_InstanceID)` (`LatteDecompilerEmitGLSL.cpp` ~4044). In the
   original one-instance draws R0.w is 0; in a batched draw it would become the piece index. Either
   rewrite that prologue to 0 in the variant, or feed the piece index from an instance attribute and
   leave `gl_InstanceID` alone. The first is smaller; it must be checked per shader (a shader that
   reads `gl_InstanceID` for real instancing must decline).
2. **The support block cannot be handled by an inner-index shift.** The guest block's
   `uf_blockVS<i>[e]` can be shifted; the support UBO's members (`uf_remappedVS[m]`, scalars/vectors)
   cannot. If a changed block's entries are remapped into `ufBlock`, the plan's bit 16 is real and
   needs the Vulkan struct-array rewrite (`batch_glsl.cpp` `rewrite_support_block`) or a per-piece
   support push. **Measure how many candidate runs have non-empty remapped entries for a changed
   block** before assuming the simple index shift covers the 1 276 draws. If grass reads its matrix
   as a whole `uf_blockVS` block (likely, because Cemu's uniform mode is one or the other), the
   simple shift is enough and the support block stays constant.
3. **The variant's block size must reach both the shader and the bind.** The base shader's
   `uboBytes[i]`/`uboList` describe the guest block, not the `pieces * stride` array. The variant's
   `Shader` copy must carry the scaled size for the batched block, and `prepare_stage` must not
   overwrite the array with the piece-0 guest block. The draw path needs an explicit "this block is
   the batch array" path (as the plan's step 4 says, but it is easy to leave `uboBytes` stale).
4. **The 64 KiB cap is per binding, and the piece count is part of the variant key.** At 48-96 bytes
   per piece, 682-1 365 pieces fit; the run cap is 1 024. A run longer than the chunk size needs
   several instanced draws, each with its own piece offset; the variant's `PIECES` is fixed, so the
   key includes it and the draw chunks by it.
5. **The source is gone after translation.** `shaders_dk.cpp` deletes
   `strBuf_shaderSource` (~1379-1384). The plan's `Shader::glslSource` keeps every vertex shader's
   source when runs are on; that is tens of KB per shader. Re-reading by `glslHash` from
   `shadercache_gl.bin` is the cleaner option, but it needs the source to have been written there.
   O1 avoids this entirely.
6. **A new DKSH is a new shader-template entry.** A variant the console has not compiled is either
   a one-off hitch or an offline template entry (issue #88). O1 avoids this too.
7. **The decline must happen before anything is recorded.** The plan's `if (draw_batch::current())
   return;` is right, but it must be at the very top of `draw_impl`, before any stream upload, state
   change or `R.drawCount++`. If the renderer starts drawing and then discovers it cannot finish
   (stream full, variant not ready), it cannot un-draw. For O1, preflight the run's block bytes
   (`pieces * bound`, known before the first draw) and decline if they cannot fit; or keep a
   dedicated persistent block buffer for the replay.
8. **`instances` is `count` in the batch draw.** The draw path uses `instances` for instance-rate
   vertex buffers and vertex copies. O0 passes `count` (and refuses instance-rate input); O1 must
   draw each piece with `instances = 1`, because that is what the original piece had. Do not feed the
   batch's `instances = count` into `prepare_stage` or the vertex copy for a replay.
9. **Keep `R.drawCount` and the submit cadence.** A replay loop records one draw per piece; a variant
   records one per chunk. `R.drawCount` drives the 1 024-draw submit (`draw.cpp` ~1333-1339), so a
   replay that draws 57 pieces inside one `draw()` call must increment it per piece *and* run the
   same submit check inside the loop (or submit at the end of the run); otherwise the check only
   happens after the run and the GPU is fed later than today.
10. **Refusals beyond the plan's list.** Add streamout (a vertex shader writing transform feedback
    would write per-instance data), a pixel shader reading `gl_PrimitiveID` (primitive IDs change
    across a batch), and trace/capture (the per-draw trace and frame capture expect each draw). A
    replay can accept instance-rate input (it draws one instance at a time), so it should not use
    the variant's refusal list unchanged.
11. **The run logic does not see guest memory writes.** It only compares register writes. A run is
    safe when each piece's block is at its own address (the grass pattern) or when the display-list
    snapshot pins the bytes. For other runs, an unrelated guest write to a block that is *not*
    re-addressed between pieces would be missed by both O0 and O1 (and by the Vulkan batch); note it
    as a general assumption, not a grass-specific one.

### Measure before committing to O0

The same hook that counted the runs can log, once per run (first few only):

- the changed blocks' declared `vec4` counts (`n`), so the stride and the pieces per 64 KiB chunk
  are known;
- whether any changed block has non-empty
  `dec->list_remappedUniformEntries_bufferGroups` (the support bit 16). If that is common, the
  simple inner-index shift does not cover the run and the support array/push is mandatory;
- the grass vertex shader's uniform mode and whether its clump matrix is in `uf_blockVS<i>` or in
  `uf_remappedVS[m]`;
- which pass the run is in (main colour vs shadow), so the expected saving is attributed correctly;
- the pieces per run, to confirm the ~57-piece average and the chunk count.

These five numbers decide whether O0 is the simple index shift or the full struct-array rewrite;
O1 does not need them.

## 7. Implementation sketch for O1

The shape that keeps the existing code and the decline contract:

1. In `gfx/deko/batch_dk.{h,cpp}`, the `WWHD_DK_RUNS` switch and `can_hold()` as the plan says
   (on, no geometry shader, no trace/capture). Keep a separate `WWHD_DK_REPLAY` switch for the A/B.
2. At the top of `draw_impl`, if `draw_batch::current()` is set:
   - validate the accept conditions (geometry shader, trace/capture, zero block addresses, a
     target the port's per-draw features modify) - if it fails, return without recording anything;
   - set a local `replay = current` and draw piece 0 through the normal path with `instances = 1`;
   - after piece 0's state is bound, loop `k = 1 .. count-1`:
     for every block `i` in `batch.blocks`, read `batch.addrs[k][i]`, copy up to the same bound
     size from `submitted_uniform_block(addr, size)` else `mem::ptr(addr)`, upload it (one slice
     per run, `pieces * bound` bytes, zero-padded), and `dkCmdBufBindUniformBuffers` that slot;
     patch the support UBO only if the shader has remapped entries for a changed block (copy those
     16-byte entries from the piece's block into the persistent support buffer and push the dirty
     16-byte granules); then `dkCmdBufDrawIndexed`/`dkCmdBufDraw` with the same args and
     `instances = 1`, `R.drawCount++`, and the per-draw tally.
3. `draw_batch::consumed() = true` only after the last piece was recorded. If anything fails before
   the first piece is recorded, leave it false.
4. Log the replay mode and count: runs, pieces, blocks per piece, support patches, and the residual
   `us per draw`. The `[gx2] draw runs per frame` line already reports held runs/pieces; add
   "replayed" to the deko line rather than relying on the Vulkan "drawn as one instanced draw" text.

The support patch assumes the default `WWHD_DK_UF_CACHE=2` (one copy per shader, changed granules
pushed with `dkCmdBufPushConstants`). With mode 0 or 1 the support block is a stream slice per
draw; the replay must write the patched bytes into that piece's slice instead (or decline when the
slice cannot be reused). The default is mode 2, so this is a fallback, not the main path.

Why this is cheap: `prepare_stage` already produces the per-piece `StageBindings`; the `Batch` has
the addresses; `dkCmdBufDrawIndexed` already takes `instances`; the support patch is the same code
`batch_support` uses in Vulkan. No shader or cache changes.

## 8. Measurement

Eden is enough for the first pass (`tools/eden/eden_camera_trace.ps1`, the harness in
[eden-automation.md](eden-automation.md)); the final verdict is the console
(`tools/switch/perf_test.py compare-to main` or an A/B of the two NROs).

Watch:

- `[gx2] draw runs per frame`: held runs/pieces and the replay/variant counts.
- `[dk] draws per frame` and `us per draw`: the line's "executed" count is `R.drawCount`, the GPU
  draws. O1 should keep it near ~7 200 (one draw per piece, incremented per piece) and lower the
  total draw time; O0 should lower it to the run count (one draw per chunk), and its `us per draw`
  is then divided by a smaller count, so compare the **total** draw time and fps, not the per-draw
  figure alone. Do not use the renderer entry count as proof.
- `render thread busy`, `CPU` and the cores: the target is the dense view's 972-980 ms/s.
- `stream full`, `skipped ... streamFull`, `deko3d messages`, `0 frames over the 4 MiB command
  slice`.
- Pictures: O1 must be pixel-identical to runs off (same blocks, same shader); O0 is expected to be
  within the off-vs-off noise floor, not bit-identical.
- A/B the replay switch in the same camera sweep (4 interleaved boots, medians), and only then the
  variant.

A negative result is useful too: if O1's `us per draw` barely moves, the remaining cost is the
support/ufBlock packing and the draw recording, not the lookups, and O0's incremental gain is
correspondingly smaller.

## 9. Open questions

- Which uniform mode does the grass vertex shader use, and is its clump matrix read from
  `uf_blockVS<i>` or remapped into `ufBlock`? This decides whether O0's index shift is enough or the
  support array is mandatory (section 6, item 2).
- How many of the held runs are main pass vs shadow, and what are their block sizes? This decides
  the chunk count and where the saving lands.
- Is the 1 276-draw census stable across views and camera angles, or was it one window? The plan's
  hook can log it per 600 frames.
- Does the game ever write a block's *contents* in place between two draws that keep the same
  address (outside a display-list snapshot)? If so, both O0 and O1 need the same check the Vulkan
  batch has (or inherit its assumption).

## 10. References

- `docs/deko-draw-runs-plan.md` - the current plan, its findings and verification.
- `runtime/src/gx2/draw_runs.h` - run detection, `write_breaks`, `held_flush`.
- `runtime/src/gfx/draw_batch.h` - the `Batch` contract.
- `runtime/src/gfx/deko/draw.cpp` - `prepare_stage`, the per-draw state, `instances` and
  `R.drawCount`.
- `runtime/src/gfx/deko/shaders_dk.cpp`, `dk_shaders.h` - translation, source lifetime, ufBlock.
- `runtime/src/gfx/deko/glsl_convert.cpp` - the deko GLSL conversion and its `gl_InstanceIndex`
  check.
- `runtime/src/gfx/vulkan/batch_glsl.cpp`, `batch_draw.h` - the Vulkan rewrite and per-piece blocks.
- `runtime/src/gfx/vulkan/draw.cpp` (`native_shaders`, `range_batch.h`) - per-instance attribute
  streams and the native batch design.
- `decomp/wwhd_src/d/d_grass.cpp`, `include/d/d_grass.h` - the grass draw and its matrices.
- `decomp/wwhd_src/include/port_native_draw.h`, `cmake/Decomp.cmake` 225-229 - native packets and
  why they are off on Switch.
- `runtime/third_party/cemu/Cafe/HW/Latte/LegacyShaderDecompiler/` - Cemu's GLSL emission.
- `bluewake/docs/status/OUTSET_DRAWS_2026-10-22.md`,
  `bluewake/docs/PERFORMANCE_OPTIMIZATIONS.md` - draw fusion/batching on the GC side: same-state
  concatenation, and why baking is the second step, not the first.
