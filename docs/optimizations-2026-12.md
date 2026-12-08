# The 2026-12 optimizations (since `3ea41921`)

What this branch does to the Switch port's frame time, how each piece works, and what was measured
and rejected. Every number below was measured on the console at stock clocks (CPU 1020 MHz, GPU 384
MHz) with the debug server on, on the sea scene at Outset.

Starting point of the round: **20-22 fps** in the heavy sea view, render thread busy **975-998 ms/s**
(the render thread, not the GPU, was the wall).

| change | effect |
|---|---|
| guest MEM2 import (`O1`) | stream traffic 2,990 → 590 KiB a frame |
| larger lookup tables (`O3`) | fewer collisions in busy views |
| snapshot block lookup | the pack's per-block lookup halved (3.65 % → 2.08 % of the render thread) |
| register-write fast path | the register copy skips bookkeeping for registers that have none |
| **continuation on uniform registers** | **20.0 → 27.2 fps**, render thread 975 → 870 ms/s |

---

## 1. Guest MEM2 imported for the GPU (zero-copy vertex, index and uniform data)

**The problem.** Wind Waker's data lives in guest MEM2. On the Wii U the GPU read that memory
directly. The port had to copy every vertex buffer, index buffer and uniform block into a deko3d
stream slice each time a draw used them: measured 2,990 KiB a frame, 28-32 ms of the render thread.

**The fix.** MEM2 is now one `DkMemBlock` over the guest memory itself, so a bind can hand the GPU the
game's own bytes:

- `runtime/src/gfx/deko/memory.cpp` imports the MEM2 region once (GPU address `0x515210000`, 1 GiB) and
  exposes `import_range(addr, size, gpu)`: the GPU address of guest `[addr, addr+size)`.
- `runtime/src/platform/switch_cache.{h,cpp}` adds the kernel's cache operations
  (`svcStoreProcessDataCache`, `svcFlushDataCache`, `svcInvalidateProcessDataCache`), which are the
  only way to keep a CPU-written buffer and the GPU coherent on Horizon (there is no hardware
  coherency and no user-visible cache maintenance otherwise).
- The game's own cache points are hooked: `DCFlushRange`/`DCStoreRange`/`GX2Invalidate` clean the
  dirty range (`import_clean`) before the GPU may read it; a GPU write into guest memory is
  invalidated before the CPU reads it (`import_invalidate`). A savestate load cleans all of MEM2
  (`savestate.cpp`), because the restored bytes are dirty in the CPU's cache.
- Everything falls back to the per-frame stream when the import could not be made (the kernel's cache
  operations are not always exposed), so no build depends on it.

Effect: stream traffic 2,990 → 590 KiB a frame; the copies dropped from 28-32 ms/s to 6 ms/s. The
write-backs cost 2.46 % of the game thread.

## 2. Larger lookup tables (the shader combination table and the texture table)

The draw path looks up a (vertex state, pixel state, programs) combination and a texture descriptor
per draw, in open tables. In busy views (Dragon Roost, the volcano, Outset's market) ~2,500 live
combinations a frame thrashed the old tables and the lookups became full rebuilds.

- the combination table is 16,384 sets × 4 ways (was 8,192 × 2; before that a 4,096-entry
  direct-mapped table);
- the texture table is 8,192 entries (was 1,024).

Both are plain arrays grown in BSS: the Switch has the RAM, and a miss costs a full lookup (3-4 µs).

## 3. The uniform-block gather: one snapshot lookup, and a hint

Every draw gathers its shader's loose uniforms ("ufBlock": the remapped constants the GLSL reads as a
flat array) from the uniform registers and from the guest uniform blocks. For a display-list draw the
block's bytes must come from the *submitted* snapshot, not from guest memory (the game may rewrite the
block before the list executes: Windfall's lighthouse lighting).

- `Snapshot::find_held` (`runtime/src/gx2/submitted_uniforms.h`) answers "the block's bytes and how
  many of them the snapshot holds" in one lookup. The pack used to call `find` and then `covers`,
  which binary-searched the same range list a second time.
- The snapshot keeps the index of the block it found last. A display list asks for its blocks in the
  order it submitted them, and `build()` lays them out in that order, so the next lookup is usually a
  short forward scan of a sequential array instead of a ~10-probe binary search. Anything the scan
  does not find falls back to the search, so the answer is identical.

Measured: the two lookups together were 5.3 % of the render thread; the block lookup alone is 2.08 %
afterwards.

## 4. The register-write fast path

A GX2 display list writes registers in small groups. For each changed register the port had to update
the shader-state generation, the register categories, the draw classifier and the same-state
continuation flag — but most registers affect none of them.

`gx2_core.cpp` now builds one table at start-up (`g_reg_nowork`): a register with no shader key bits,
no category and not a vertex-shader uniform block address needs nothing beyond the copy. A write whose
words are all in that table costs the bulk copy and one table test, and a write that can break a
same-state continuation breaks it once per write instead of once per register.

## 5. Continuation on the uniform registers alone (the big one)

**Why the old fast path never applied.** The port already had a "same-state continuation"
(`same_state_continue`, `docs/grass-batching-o1-draw-time.md` 6.3) for runs of draws that differ only
in the *address* of a vertex-shader uniform block — the tall grass, one matrix block a tuft. Its
detection flag, `draw_batch::state_broken()`, is set by every register write that is not such an
address, **including writes of the uniform registers**. That is correct for a *held* run: its draws
are replayed later, when the uniform registers hold other values. But the shadow casters are the other
case: each writes its model matrix into the **uniform registers** and draws again immediately.

So 4,100 shadow draws a frame — 66 % of all draws — were re-derived from scratch, and the whole draw
path (~7 µs each) was paid for a draw whose only difference from the previous one was a matrix.

**The fix.** A second continuation, for a draw that is drawn **now**:

- `runtime/src/gfx/draw_batch.h` adds `immediate_broken()` and `alu_changed()`, next to
  `state_broken()`. gx2 sets `immediate_broken()` for every write that breaks `state_broken()` *except*
  a uniform-register write (which instead sets the bank bits of `alu_changed()`: bit 0 the pixel
  stage's bank, bit 1 the vertex stage's) and a vertex-shader block address. A full draw clears both.
  The reason the two flags can differ: a write of the uniform registers changes only what the gather
  reads, not one binding of the draw before it.
- `draw.cpp alu_continue` accepts a draw when `immediate_broken()` is clear, the drawn arguments,
  programs, frame, epochs and stream generation are the previous full draw's, it is not the occlusion
  pass, and the vertex-shader block addresses are the ones the last full draw bound (if they moved,
  the bindings moved and the current draw takes the full path). It then:
  1. re-runs `prepare_stage` for the vertex stage only (its matrix blocks may have moved; the memos make
     unchanged slots free and `bind_stage` binds only what differs),
  2. re-gathers the packed block of whichever stage's bank changed, into the slice that stage is
     already bound from (mode 2 keeps a shader's slice address for the frame, so the binding the full
     draw made is still correct),
  3. issues the draw with the recorded primitive, index list and vertex arguments.
- `draw.cpp note_alu_draw` records the reference at the end of every full draw (and is the only place
  that clears the flags). A bail-out of the full path leaves them set, so the next draw cannot continue
  from a state that was never established.

Measured on the sea scene, same spot, profiling off:

| | before | after |
|---|---:|---:|
| fps | 20.0 | **27.2** |
| render thread busy | 975 ms/s | **870 ms/s** |
| µs per draw (all draws) | 7.3 | **3.9** |
| resources µs/draw | 3.5 | **1.5** |
| ufBlock packs a frame | 12,745 | **7,938** |
| continued draws | 0 | **3,683/frame (55 %)** |

## 6. A bug fixed on the way

`Snapshot::build()` resets the per-snapshot lookup caches when it rebuilds the range list. The
`locLast_` hint used by `locate_cached` was not reset with them during an intermediate experiment,
which could answer with a stale block index after a rebuild. It is reset again.

## Measured and rejected (kept so nobody repeats them)

- **"80 % of shadow draws are redundant"** — an artefact. The grouping counter compared geometry,
  slice and the submitted-uniform *id*, not register writes; the game rewrites the matrix registers
  between those draws. Dropping "repeated" depth-only draws never fired once (no line in the log).
- **ufBlock mode 1** (a new stream slice per changed block instead of pushing the changed granules):
  18.5 fps against 22.2, and 1.5 MiB a frame streamed against 303 KiB. Pushes win.
- **Reading each block's used range into a scratch buffer** before the gather: +85 ns a pack (the block
  bytes are already hot).
- **A hash table for the snapshot lookup**: no measurable change (the lookup is not the cost); reverted.
- **A depth-only pixel-shader variant, skipping color state without a color target, grouped ufBlock
  writes**: measured no effect or slower; removed.

## What is left, in the order the profiler puts it

- **The pack** is still ~0.5 µs a draw. Its structural fix is to stop gathering at all: translate the
  shaders in the decompiler's `FULL_CBANK` mode so the shader reads the game's own block as an array,
  and bind that block instead of a packed copy (`R1` in the previous research notes). It changes the
  shaders' source and therefore the DKSH cache, so it needs an offline rebuild and a lockstep check.
- **Fewer shadow draws**: `drawShadowCascade` (`decomp/wwhd_src/hd/hd_layer_shadow.cpp:762`) draws six
  lists per cascade and cascades 0 and 1 draw the full set. 80 % of the shadow draws are in runs with
  the same geometry, differing in one per-model matrix: an instanced shadow path (a vertex-shader
  variant reading the matrix from a per-instance array by `gl_InstanceIndex`) could turn ~4,000 draws
  into ~800.
