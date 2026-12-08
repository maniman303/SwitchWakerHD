# Why a more powerful console runs this slower: Switch vs Wii U

Research note, 2026-12-08. Measurements from the running console, code from this checkout, decomp
names from `decomp/wwhd_src`. Nothing here changes quality; every direction below is quality-neutral
and uses APIs deko3d/Horizon actually support.

## The question

Wind Waker HD ran at 30 fps on the Wii U, a 2012 console with 3 PowerPC cores at 1.24 GHz, 1 GB of
game RAM and the Latte GPU. The Switch has 4 Cortex-A57 cores, ~3 GB of game RAM and a Maxwell GPU.
Yet the port sits at 18-21 fps on the title screen and the main island. Where does that go?

## What the measurements say

From the 5 s `[dk]` lines and `[fprof]` windows of the running build (CPU 1020 MHz, GPU 460 MHz,
memory 1600 MHz, 1280x720):

```
18.8 fps, render thread busy 976 ms/s, CPU 961 ms/s  -> the render thread is ~100% of one core
GPU behind at 100% of presents                      -> but the GPU figure is not clean (below)
7,218 draws/frame, 6.8-7.6 us each -> ~49 ms/frame in the draw path alone
  lookup 0.5 + indices 0.4 + resources 2.9 + state 1.4 + submit 0.4

resources 2.9: ufBlock 1.15-1.44, targets 0.77, textures 0.57, uniform blocks 0.33, descriptors 0.07
state     1.4: target/bind ordering 0.63-0.68, fixed 0.17, vertex streams 0.56-0.75
shadow pass: 4,065 shadow-map draws/frame (56% of draws), 21 ms sampled GPU pass time
main thread: logic 22-24 ms (self 9.5), physics 12.8-13.7, shadow pass 7.6-8.0, then 13-17 ms
             waiting at DrawDone for the render thread
```

The GPU pass times (50-55 ms a frame) include gaps where the GPU waits for the render thread's next
submit; the spike doc's caveat. The GPU is not proven to be the limit, and the render thread is
provably saturated. The game thread also spends a third of its samples in
`svcWaitProcessWideKeyAtomic`, waiting for the renderer.

## Why "the Switch is faster" does not settle it

The Wii U did not run GX2 in software. Its GPU command processor took the game's GX2 commands,
the Latte fixed-function blocks did the state, TEV, blending, depth and rasterization, the shaders
ran on Latte's ALUs, and render targets lived in 32 MB of eDRAM. The game's CPU only had to *emit*
commands.

In this port, `runtime/src/gx2/gx2_core.cpp` and `runtime/src/gfx/deko/` reimplement that command
processor on the Switch CPU:

- every GX2 register write is decoded and applied (`apply_regs`; 8.9% of render-thread samples),
- every draw resolves fetch shader, vertex shader and pixel shader from the shader combination table
  (memo 60%, combination table 26% hit, texture table 55%),
- uniforms are repacked into the shader's `ufBlock` layout, textures and render targets are looked up,
  descriptor sets are written, state is diffed against the last draw,
- the draw is converted to deko3d commands, and guest vertex/index data is copied into GPU-visible
  stream memory (19 MB a frame),
- shaders are Cemu-decompiled to GLSL and translated to Maxwell code.

That is the work the Wii U's silicon did for free, and it is the bulk of the render thread. The raw
GPU has more headroom than the CPU does.

### A rough comparison

| | Wii U | Switch (handheld) |
|---|---|---|
| CPU | Espresso, 3 cores, PowerPC 750-derived, 1.24 GHz | 4x Cortex-A57, 1.02 GHz (stock for this port) |
| GPU | Latte, ~550 MHz, 32 MB eDRAM, fixed-function GX2/ TEV pipeline | Maxwell, 384 MHz stock (460 MHz in this log), unified LPDDR4 |
| Game memory | 1 GB | ~3 GB usable |
| GX2 handling | hardware command processor + fixed function | software, on the CPU, in this port |
| Memory | DDR3 + high-bandwidth eDRAM | shared LPDDR4, ~21 GB/s at 1600 MHz |

The Switch's CPU is faster per core and has a fourth core, and its RAM dwarfs the Wii U's. But the
port spends most of one core emulating hardware, while the game itself also runs. Comparing GPU
FLOPS misses the point: this workload is CPU-side command emulation.

## What the decomp profile says about game code

A 10 s thread-sampler run mapped to decomp names (the ELF may be slightly older than the running NRO,
so host-frame names are less reliable than the `f_` game names):

- Game thread: 56% game code, 44% runtime/kernel. Top game units: `WorkerQueueSupport` 6.5%
  (`drainWorkerQueues` busy-wait), `d_grass` 4.5%, collision `c_bg_w`/`d_bg_w`/`d_bg_s` ~5%,
  `d_kankyo`/`d_kankyo_6` ~2.3%, `JPADrawVisitor` 1.3%, `RenderResources` 1.3%, `c_m3d` 1.2%,
  model/pose/layout math ~4%.
- Render thread: 83% port code, 17% game code (display-list execution), spread thin
  (`d_kankyo` 1.8%, `WorkerQueueSupport` 1.6%, `c_m3d` 1.3%, `d_a_sea` 1.3%, `PaneMatrix` 1.0%).

There is no single decomp function to fix. The game code is flat; the port's GX2 layer is where the
render thread's time is.

## Real, quality-preserving, supported directions

Ranked by expected effect per risk. None changes the picture, and none relies on OS features
Horizon does not have (no page protection, no fault-handler tricks).

### O1. Zero-copy guest buffers through DkMemBlock (highest structural value)

deko3d lets a memory block wrap existing storage (`DkMemBlockMaker.storage`; the image heap already
does this) and `DkGpuAddr` is 64-bit. Guest memory is one contiguous host mapping
(`PPC_MEM_BASE + ea`, `runtime.h`). A block over the guest regions would give the GPU an address for
the game's own vertex and index data, which is exactly what the Wii U's GX2 did: it read game memory
directly.

- Removes the 19 MB/frame vertex copy, most of the stream-slice pressure, and the copy thread's
  traffic.
- Cache coherency is the console's own contract: the game flushes/stores (`DCFlushRange`,
  `DCStoreRange`, `GX2Invalidate`) after writing GPU-visible data. The port would flush at submit or
  rely on the game, exactly as the Wii U did.
- Needs: a block per guest region (or a window), alignment checks, a fallback to the current stream
  copy for ranges that are not mapped, and care with the GPU's view of cached CPU memory.
- This is a supported deko3d feature, not an OS hack.

### O2. Shadow-pass specialization (the largest single pass)

The shadow pass is 56% of draws and 21 ms of sampled GPU time. 3,735 of 4,065 shadow draws keep a
full pixel shader only because of alpha test. An alpha-only pixel-shader variant (keep the alpha
expression and `discard`, drop the RGB chain that no color target ever sees) is visually identical
and would cut both shader work and per-draw uniform/texture setup. It needs a second shader variant
with its own cache identity, so it is a real piece of work, not a flag.

### O3. Shader combination and texture lookup caches

The combination table hits only 26%; the texture table 55%. Each miss pays a state hash
(1.33 us), a validation (1.31 us) or a full texture lookup (5 us). RAM is plentiful: more ways, a
better key split (program pair first, state second), and a larger texture table are safe changes.
Expected: 2-4 ms of render-thread time.

### O4. Take work off the single render thread

Core 0 is ~40% busy and core 3 only runs the copy thread. The Vulkan renderer already has a record
worker; a second command-recording thread with ordered hand-off, or pre-resolving independent
command chunks, would use cores the Wii U never had. High complexity, but the only way to break the
one-core ceiling without changing the picture.

### O5. Fewer deko3d calls per draw

State is already heavily diffed; the remaining calls per draw (shaders, targets, blend/depth state,
vertex buffers, textures, UBOs, draw) are the cost measured as `state`. Batching descriptor writes,
binding UBO ranges in one call, and avoiding rebinds when only the data address changed are
incremental but safe.

### O6. Offline precomputation into the extra RAM

Shaders and pipelines are already precompiled offline. The RAM advantage could also hold
pre-converted index lists, larger translation records, and the whole shader/pipeline set for a scene,
removing runtime conversion and lookup work. Load time grows; frame time drops.

### O7. Uniform packing

`ufBlock` is the largest resource item (1.15-1.44 us/draw). The NEON compare is in; more can be
done by grouping the op list by destination and by skipping packs whose submitted inputs are
unchanged (the input memo already does this for 46% of blocks).

## What not to do

- Page-protection / fault-handler caches on Horizon: unsupported, and the log already says write
  tracking is unavailable there. (The cross-frame cache stays a desktop feature.)
- Any change that trades away the picture: lower internal resolution, fewer shadow casters, skipped
  effects.

## How to validate

- A/B one change at a time in one scene with `[fprof]` on, and read per-pass stage ms, not only fps.
- For visual identity: lockstep frame hashes (`bench hash`) or frame dumps against the current build.
- For the zero-copy direction: compare uploaded vertex bytes and stream use before/after; a frame
  dump at the same state must be byte-identical.

## Recommended next step

O1 first (biggest structural win, supported API), then O2. O3 is a small, low-risk companion.
O4 is the only direction that can beat the one-core ceiling, but it should wait until O1/O2 have
shown what the render thread still costs.

## Reference: Cemu-nx's Switch deko3d renderer

Source read 2026-12-08 at `D:\Programowanie\Switch\Cemu-nx` (Cemu ported to Switch; the Latte GX2
emulation is the same problem we solve). Relevant files:

```
src/Cafe/HW/Latte/Renderer/Deko3D/DKRendererBuffer.cpp     guest buffers, MEM2 import, streamout
src/Cafe/HW/Latte/Renderer/Deko3D/DKGuestBufferCache.{h,cpp} versioned guest-buffer snapshots
src/Cafe/HW/Latte/Renderer/Deko3D/DKIndexBufferPool.h      pooled index allocations
src/Cafe/HW/Latte/Renderer/Deko3D/DKCommandBufferManager.{h,cpp}  command buffers, fences, deferred cleanup
src/Cafe/HW/Latte/Renderer/Deko3D/DKStreamBuffer.{h,cpp}   ring stream with fence tracking
src/platform/switch/SwitchMemory.{h,cpp}                   cache clean/flush/invalidate for GPU
```

Three of its solutions map directly onto our O1/O3, with a Switch-safe design. They are recipes, not
code to copy blindly: our runtime has different ownership of MEM2, save states and frame rings.

### Recipe A: import MEM2 as a DkMemBlock (zero-copy guest buffers)

**What Cemu-nx does.** `Deko3DRenderer::bufferCache_init` (`DKRendererBuffer.cpp`):

1. Requires the launcher to expose kernel cache maintenance
   (`SwitchMemory_CanSynchronizeForGpu()`), else fails with a clear error.
2. Takes the MEM2 base/size from the MMU and the host pointer
   (`memory_getPointerFromVirtualOffset`), checks both against `DK_MEMBLOCK_ALIGNMENT`.
3. Creates a deko3d block over that storage:

   ```cpp
   state.importedMemory = dk::MemBlockMaker{device, state.importedSize}
       .setStorage(memory)
       .setFlags(DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached)
       .create();
   SwitchMemory_CleanForGpu(memory, state.importedSize);   // write back dirty lines once
   LatteBufferCache_setHostMemorySync(state.importedBase, state.importedSize);
   ```

4. A guest buffer is just a GPU address into it:
   `DkBufExtents{importedMemory.getGpuAddr() + address - importedBase, size}` when
   `IsImportedRange(address, size)`. Vertex buffers, uniform banks (`GuestBuffer(registers[0], size,
   true)`) and streamout all go through the same helper.
5. Cache maintenance around GPU use: clean (store) before the GPU reads CPU-written data; flush
   before the GPU writes; invalidate after the GPU fence signals and before the CPU reads again
   (`SwitchMemory_{Clean,Flush,Invalidate}...`). On Switch 1 these are `svcStoreProcessDataCache`,
   `svcFlushDataCache`, `svcInvalidateProcessDataCache`; on Switch 2 they are EL0 `dc cvau/civac`.

**Why it applies here.** Our guest memory is one contiguous mapping (`PPC_MEM_BASE + ea`,
`runtime.h`), and MEM2 (`0x10000000..0x50000000`) is where models, vertex and uniform data live. We
already wrap host storage in a DkMemBlock for the image heap, so the API use is established. The
measured cost this removes: `[dk] vertices 19 MB/frame` copied into the stream, 2.9 MB of stream use,
the copy thread's 28-32 ms/s, and the cache pollution of copying the same static bytes every frame.

**Constraints and risks.**
- The block must be page aligned and a multiple of the alignment; MEM2 is 1 GiB and `DkMemBlock` size
  is `u32`, so one block fits, but a smaller window (or per-heap block) is safer.
- Guest memory is `CpuCached`; every GPU read needs the range cleaned, every GPU write needs it
  flushed/invalidated. This is the console's own GX2 contract (`DCFlushRange`, `GX2Invalidate`), so
  hooking those HLE calls is the natural place, not a per-draw full-range flush.
- Save-state restore writes guest memory from the CPU; it must leave the cache in a clean state
  before the next GPU use (the same contract).
- A range that is not imported falls back to the current stream copy: never all-or-nothing.
- The GPU address range of the block must not overlap the stream/image/code blocks.

**Verification.** `[dk] vertices KiB/frame` and stream KiB/frame fall; frame dumps at the same state
stay byte-identical; `bench hash` (lockstep) unchanged.

### Recipe B: versioned guest-buffer snapshots (a cross-frame cache without page faults)

**What Cemu-nx does.** `DKGuestBufferCache` (`DKGuestBufferCache.{h,cpp}`) keeps a 64 MiB
`CpuCached | GpuCached` block of snapshots of guest buffers:

- Guest memory is divided into 16 KB pages (`PAGE_SHIFT = 16`). A segment tree over
  `2 * PAGE_COUNT` generation values tracks the newest write to each page range.
- `Invalidate(address, size)` is called from the game's own CPU cache-flush queue
  (`LatteBufferCache_processDCFlushQueue`): it fills the page leaves with a new generation and
  rebuilds the tree's maxima. GX2 invalidates arrive through the same path.
- `Get(address, bytes, epoch, draw, uploaded)` looks an entry up by address. If the page generation
  and the frame epoch are unchanged, the snapshot is reused. If they changed, it `memcmp`s the cached
  copy against guest memory: equal bytes are still reused (a flush of untouched data costs nothing),
  different ones are re-uploaded. This is the important safety valve.
- Snapshots are allocated from a heap with a GPU fence per entry; `Release`/`Reclaim` only return
  memory once the fence has completed. `GpuSource`/`TrackGpuWrite` handle the reverse direction (a
  GPU-written buffer the CPU will read).
- It is only used when `guestReadbackFence > completed`; otherwise the fast path just reads guest
  memory.

**Why it applies here.** This is exactly the cross-frame cache that our page-protection design could
not bring to Horizon: it uses the game's explicit cache-flush signals plus memcmp, not OS page
faults. Our `DCFlushRange`/`DCStoreRange` HLE calls (`hle/coreinit_mem.cpp`) and `GX2Invalidate`
already see every announced write, and our `g_uploads`/index caches are per-frame only.

**Recipe for our runtime.**
1. Keep a generation segment tree of the guest address space (16 KB pages, `2 * 2^18` values for
   4 GiB, a few MiB of `u64`).
2. Stamp it from `DCFlushRange`, `DCStoreRange`, `GX2Invalidate`, and any HLE write to guest memory
   (save-state restore, file reads).
3. Validate cached vertex/index/uniform copies by generation; on a generation change, compare the
   guest bytes with the cached copy before re-uploading.
4. Give each cached copy a frame fence and reuse its memory only after that fence completes (our
   render ring already has per-frame fences).
5. Fall back to the per-frame stream when the cache is full or the range is not trackable.

**Expected gain.** Cross-frame reuse of static vertex data (the 19 MB/frame copy), converted index
lists (186 conversions, 83k indices/frame) and uniform blocks. The copy and conversion cost, plus
stream pressure, drops; the memcmp cost only appears when a generation changed.

**Risk.** A write the game does not announce (no flush/invalidate, no HLE path) would not bump the
generation. Cemu-nx accepts this as the console's contract; we can add the memcmp on an epoch change
as an extra net. Measure with `[fprof]` upload/index counters before trusting it.

### Recipe C: pooled index allocations

`DKIndexBufferPool.h` reserves a `std::vector<uint8_t>` per converted index list, keeps up to eight
freed buffers (max 4 MiB) for reuse, and uploads the list into the dynamic stream. The pattern matters
more than the code: converted index data is small, hot and repeatedly allocated; pooling avoids
allocator churn and keeps buffers warm in cache. Combined with Recipe B, a converted list can also be
kept across frames while its source generation is unchanged.

### Smaller patterns worth considering

- **Per-stage uniform fence** (`DKRendererDraw.cpp`): a stage's packed uniform bytes are re-uploaded
  only when `variableFence != current fence || variablesDirty`, so unchanged stages cost a compare.
  Our ufBlock input memo is the same idea; the fence check is a cheaper first test.
- **Command buffer manager** with several command buffers, one fence each, growth chunks and
  fence-deferred cleanup (`DKCommandBufferManager`). Our 4-slot ring is comparable, but their
  deferred-cleanup list is a clean way to return cached buffers.
- **Memory tracker labels** (`DKMemoryTracker`) for every block, useful with our `[mem]` line.

### What the reference does not solve

Cemu-nx still pays the same per-draw translation cost: state diffing, shader lookup, uniform packing,
index decoding and command recording. Zero-copy and versioned snapshots remove copies and cache misses,
not the per-draw CPU work that dominates our render thread. The shadow alpha-only pixel shader
(O2) and the draw-path caches (O3) remain ours to do.
