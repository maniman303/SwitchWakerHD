# Xboss0 R4: native JPA particle draw stream (plan)

Date: 2026-12-20. Status: implementing on top of the R2-only tree.

## Goal

Cut the burst cost on both threads by replacing the per-particle GX2 command
stream (uniform-block `OP_SET_REGS`, vertex-buffer `OP_SET_REGS`,
`OP_DRAW_INDEXED`) with one compact recorded command for each run of particle
draws that shares all state except per-particle uniform blocks, vertex buffer,
and draw arguments.

Baseline (R2-only, non-PGO EU, stock clocks): Xboss0 `xboss0_a` 1200-frame rec
main 26925/31546 us, render 25124/28832 us; burst wall is main (~32.1 ms).

## What is actually emitted per JPA particle today

From `hooks_jpa.cpp`, `hooks_j3d.cpp`, `hooks_bind.cpp`:

1. `JPABaseParticle::drawGpu` calls `shader->apply`; the vtable target is
   `RenderUniformBindEntries::bindMaterial` (`027FF9C0`), already hooked in
   `hooks_j3d.cpp`: `bind_previous_uniform_block(shader, context, 3)` emits one
   7-word `fast_set_*_uniform_block` per non-(-1) stage (pixel / vertex /
   geometry). Each call also does `switchcache::flush_deferred()` and
   `note_uniform_block(addr, size)` (snapshot range).
2. `RenderTextureBindings::bindOwned` (`hook_027FE5B8`) binds owned textures;
   the per-register `set_regs_cached` made unchanged binds no-ops. **Update
   2026-12-20:** that register-write cache was removed entirely (it caused random
   hangs, pop-ins and broken textures); binds now always call `set_regs`.
3. `VertexInputSet::bind` (`hook_027BFE5C`) calls `fast_set_fetch_shader`
   (cached) and one `fast_set_attrib_buffer` 7-word `set_regs` (not cached).
4. `GX2DrawIndexedEx` emits `OP_DRAW_INDEXED` (prim, count, index type/address,
   base vertex, instances).

On the render thread each particle is a uniform-block address move + vertex
buffer move + draw; the continuation path handles most of them, but generic
command decoding, `apply_regs_now`, and repeated per-command bookkeeping run
for every particle.

## Implementation (v1)

### Main side: compact `OP_JPA_BATCH` command

- New recorded opcode `OP_JPA_BATCH` (in `gx2_cmd.h`, before `OP_COUNT`; no
  existing explicit opcode values change).
- Payload:
  - header (7 words): `record count`, then the shared draw args
    `prim, count, indexType, indexAddr, baseVertex, instances`;
  - per record (16 words): `flags` (bit0 PS block, bit1 VS block, bit2 GS
    block, bit3 attrib buffer, bit4 fetch shader) then PS `(location,size,addr)`,
    VS `(location,size,addr)`, GS `(location,size,addr)`, attrib
    `(index,data,size,stride)`, fetch-shader `(w0,w1)` (`SQ_PGM_START_FS` address
    and size words; each JPA pool has its own identical program bytes at another
    address).
- A thread-local batch builder in `gx2_core.cpp` (`gx2_fast.h` API):
  - batches only when the build is the deko3d Switch one and the run is
    compatible (same draw args and supported attrib-buffer count); max 8
    records per command, flushed early when args change;
  - `emit`, `emit_host`, direct `render_sync` fence / `framegen_camera`
    enqueues, staging publish (including core hand-over and thread exit) and
    recording start/end flush any committed batch first, preserving exact
    command order;
  - context switch/display-list boundaries flush through `emit`/end-list.
- `hook_02825284` fast path (`hooks_jpa.cpp`):
  - conditions: `kind == 0` (or `kind == 1 && primitive`), `count > 0`, valid
    pool, every drawn buffer's vertex input set has at most one attribute
    buffer, and the shader vtable target resolves through `dispatch::lookup` to
    the generated `f_027FF9C0` wrapper of `RenderUniformBindEntries::bindMaterial`;
  - directly calls `hook_027FF9C0` (the apply hook) instead of
    `call_guest`/dispatch lookup, then `hook_027FE5B8`;
  - per particle: `fast_set_fetch_shader_batch` checks the existing register
    cache (recording the two fetch-shader words only when they changed), records
    the attrib buffer in the pending record, calls
    `mod_actor_shadow_proof::draw_submitted`, and commits the record (uniform
    block binds recorded by the apply hook in batch mode);
  - the batch check runs before the large prefetch prologue and returns before
    it; only the fallback path executes the prologue;
  - any unsupported case keeps the existing path unchanged.
- `bind_previous_uniform_block` (`hooks_j3d.cpp`) checks batch mode: when the
  apply hook is called inside a particle, it keeps the exact
  `switchcache::flush_deferred()` + `note_uniform_block(data, size)` side
  effects per stage in the original pixel/vertex/geometry order and records
  the stage bind into the pending particle record instead of emitting
  `OP_SET_REGS`.

### Render side: batch executor

- `execute` / `execute_op` handle `OP_JPA_BATCH` (fast path when the profiler
  is off; profiler path through `execute_one`/`execute_op`). Non-sequence op
  marks the previous draw continuation broken as any non-listed command did.
- `render::jpa_batch` (`draw.cpp`):
  - parses header + records; validates length;
  - `gx2::apply_jpa_particle_record` (`gx2_core.cpp`) applies:
    - uniform block writes with the existing 7-word PS/VS/GUniform-block fast
      path semantics (`apply_regs_now`, including `state_broken` /
      `ps_blocks_changed` / `vs_blocks_changed` / immediate-broken / shader
      generations);
    - the attrib buffer 7-word write with exact deko3d bookkeeping
      (`g_register_blocks.touch`, `state_broken`, `vs_buffers_changed` bit,
      same-value skip, `shadow_mark`; the same fields `apply_regs_now`'s deko3d
      branch updates for these registers);
    - the fetch-shader pair with the same register-file bookkeeping, keeping
      `fs_changed` clear when the new address holds identical program bytes (so
      a pool switch does not end `alu_continue`);
  - calls `draw(regs, prim, count, indexType, indexAddr, baseVertex, instances)`
    per record, so the first particle resolves the pipeline/pipeline state and
    the rest continue through the existing `alu_continue` path (no generic
    per-particle command decode or `apply_regs_now` call).
- Correctness gates: exact register values/order, snapshot ranges noted as
  before, `mod_actor_shadow_proof` draw counts kept, context shadow marks kept,
  no change to player settings/rendering parameters.

### Deliberately not in v1

- Instanced/shader-rewritten particle draws (needs shader variants + uam
  cache changes).
- Combined vertex upload/vertexOffset batching and pack_uniforms special-casing
  (candidate R4b if v1 leaves render tail).

## Build / test plan

1. Build non-PGO EU:
   `WWHD_TOOLCHAIN_DIR=...\699a0b2aa752`, `WWHD_PGO=OFF`,
   `python -I tools/switch/build_switch.py`.
2. Lockstep `outset_grass` 120 frames vs `build/lockstep/base_outset_grass_...`
   (repeat if the known single-frame flake appears).
3. Deploy to console, boot to gameplay, load `xboss0_a`, settle 10 s, record
   1200 frames; save `build/wl/r4_xboss0-scene.txt` + session log; compare
   mean/p95 main/render, burst frames (>=5000 draws), late >34.5 ms, draw
   counts, `[dk] resource` counters, clocks, no corrupt list/crash.
4. Repeat the Xboss0 recording once; verify `settings.ini` unchanged from
   `build/settings_before_jpa.ini`.
5. If good, run a second scene lockstep/quick check (`lava`) and report; ask
   owner for visual confirmation instead of screenshots.

## Files

- `runtime/src/gx2/gx2_cmd.h` (opcode)
- `runtime/src/gx2/gx2_fast.h` (batch API)
- `runtime/src/gx2/gx2_core.cpp` (builder, flush hooks, execute handling,
  apply_jpa_particle_record)
- `runtime/src/hooks_jpa.cpp` (drawGpu batch path)
- `runtime/src/hooks_j3d.cpp` (bind_previous_uniform_block batch record)
- `runtime/src/gfx/deko/dk_draw.h`, `draw.cpp` (jpa_batch executor)
- logs/evidence under `build/wl/`, results in `docs/xboss0-r4-result.md`.
