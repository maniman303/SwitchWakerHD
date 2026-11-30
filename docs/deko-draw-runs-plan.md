# Same-state draw runs on deko3d (grass batching): design, findings, plan

Nothing of this is implemented. This page is what to build, based on the Vulkan solution, the
deko3d code as it is today, and measurements taken on the test machine (Nov 2026).

## 1. The problem

A dense Outset view draws ~7 200 times a frame - the tall grass is **one tuft per draw**, each with
its own vertex-shader matrix block - and the Switch renderer is CPU-bound there: `render thread busy
972-980 ms/s` of a 1000 ms second, ~32 ms of the 33.3 ms budget. Any extra draw work tips frames to
three vblanks (p95 36-48 ms, up to 235 of 300 frames over 34 ms in the worst window). Hitches are
draw-bound: `shaders 0.0 ms (0 DKSH loads)`, `uploads 0`, `0 stream full`, `0 frames over the 4 MiB
command slice` - it is per-draw CPU, not streaming. Measurements and the harness:
[docs/eden-automation.md](eden-automation.md).

Per draw the port spends ~5.5 us (host numbers): lookup 0.4 + indices 0.6-1.1 + resources 2.5-2.8 +
state 1.1 + submit 0.1. There is no single item left worth milliseconds; the lever is the **draw
count**.

## 2. How Vulkan does it

The gx2 side is renderer-neutral and already in the tree (`gx2/draw_runs.h`, `gfx/draw_batch.h`); the
renderer side is `gfx/vulkan/batch_draw.h`, `batch_draw_part2.h`, `batch_glsl.{h,cpp}`.

### 2.1 gx2: holding a run

- A draw is a **candidate** when it is a plain draw of one instance (`instances == 1`, 4 or 6
  arguments) and `hold_allowed()` (`gx2_core.cpp`: no pending J3D draw name).
- If the **next** draw has the same op and the same arguments (`memcmp`), the first one is held
  (`g_last` -> `Held`) instead of drawn.
- Between pieces **only the address words of the 16 vertex-shader uniform blocks may change**
  (word 0 of each `SQ_VTX_UNIFORM_BLOCK_*`, `vs_block_addr()`). Any other register write ends the run
  (`write_breaks()`), and so does any other command (`breakOp`). Max 1024 pieces.
- On flush the run is offered as **one draw with `instances = count`** and
  `draw_batch::current()` = `Batch { count, blocks /* which block addresses differ */,
  addrs[piece][16] }`, with piece 0's addresses set around it.
- **The contract that matters:** the renderer either (a) draws the run with per-piece data and sets
  `draw_batch::consumed()`, or (b) **draws nothing** and leaves it false - gx2 then replays the pieces
  one by one with their own addresses, exactly as today. A renderer that draws the instanced attempt
  without per-piece data draws **piece 0 `pieces` times**: vertex explosions, missing tufts. That is
  the one way to get this wrong that is visible in one frame.

### 2.2 Vulkan: the variant

- Keyed by `(base Shader*, blocks bitmask)`; bit 16 means the *support block* (Cemu's helper uniforms
  carrying remapped entries) is per piece too.
- Built from a **copy of the base `Shader`** with a salted key, on a **detached thread**:
  `rewrite(glsl, layout, maxUniformBufferRange, out)` -> `compile_shader(...)` -> `state = 1` (ready)
  or `2` (failed). Nothing is compiled on the render thread.
- `batch_accept()` refuses (and gx2 then replays): stereo, GamePad backdrop capture, HUD coverage,
  packet capture, a geometry shader, **instance-rate vertex attributes** (a per-instance attribute
  read would differ), the AO / sun-shadow / depth-downsample programs (they change their own uniforms
  in place), grass-distance culling, a zero block address, and a variant not ready.

### 2.3 Vulkan: the GLSL rewrite (`batch_glsl.cpp`)

Plain text on Cemu's GLSL, not on SPIR-V. For each per-piece guest block `i`:

```glsl
UNIFORM_BUFFER_LAYOUT(...) uniform uniformBlockVS<i> { vec4 uf_blockVS<i>[n]; };
```
becomes
```glsl
struct uf_blockVS<i>_piece { vec4 v[n]; };
UNIFORM_BUFFER_LAYOUT(...) uniform uniformBlockVS<i> { uf_blockVS<i>_piece uf_blockVS<i>_in[PIECES]; };
#define uf_blockVS<i> uf_blockVS<i>_in[gl_InstanceIndex].v
```

so every existing access `uf_blockVS<i>[k]` reads piece `gl_InstanceIndex`'s block with the same
index. `ufBlock` (the support block) is treated the same way. `PIECES` is fixed per variant, hence the
piece count is part of the variant key; it is capped by `maxUniformBufferRange / stride`.

### 2.4 Vulkan: the draw

`batch_draw_run()` chunks the run into `layout->pieces` and calls the normal draw with
`instances = chunk` and `batch_draw()` set. In the draw, `batch_gather()` concatenates the chunk's
per-piece block bytes at the variant's stride (from the immutable display-list snapshot, else guest
memory), `batch_support()` builds one support block per piece, the variant's pipeline is bound instead
of the base's, and only if that pipeline is ready - otherwise the draw sets `declined`.

## 3. Findings for deko3d (measured / read from the code, not guessed)

1. **The runs exist and are large.** With an acceptance hook that accepts but draws nothing (the
   phase-1a experiment, code not kept), gx2 holds
   `same-state 22.4 runs of 1276.0 draws` per frame - **~22 runs of ~57 pieces**, i.e. ~1 276 of the
   ~5 000-7 200 draws are batchable. With the hook declining, the same count appears as
   `not allowed 1862.3`.
2. **`batch_on()`/`any_on()` must not cache their answer.** They are `static const` initialized at the
   *first command*, before a renderer registers `draw_batch::can_hold()`; a renderer that registers at
   its first frame (deko3d, because the hook lives in the draw path) would never get a run. On Vulkan
   `can_hold` is registered at the first draw, so the same trap is latent there. Evaluate the
   renderer side per call (`on && (vulkan || runs_requested())`).
3. **Cemu's GLSL is the same text both renderers translate.** The declarations are
   `UNIFORM_BUFFER_LAYOUT(...) uniform uniformBlockVS<i> { vec4 uf_blockVS<i>[n]; };` (the macro is
   what `gfx/deko/glsl_convert.cpp` expands into `layout(binding = N, std140)`), and the constant
   bank is accessed as `uf_blockVS<i>[<index>]` - **the bank number is glued to the name**
   (`_getShaderUniformBlockVariableName()` + `addFmt("{}{}[", name, uniformBufferIndex)` in
   `LatteDecompilerEmitGLSL.cpp`). So `batch_glsl.cpp`'s matcher applies to deko3d's source as-is.
4. **deko3d has a simpler rewrite than Vulkan's.** Vulkan uses real uniform blocks with named members,
   so it needs the struct + array + `#define`. deko3d's OpenGL mapping exposes one flat `vec4` array
   per block, so the same effect is a **shift of the inner index**:
   `uf_blockVS<i>[e]` -> `uf_blockVS<i>[PIECE_STRIDE * gl_InstanceIndex + (e)]`, with the declared
   size scaled to `pieces * PIECE_STRIDE`. The declarations stay `vec4 [n]`, so `glsl_to_deko`'s
   binding map and the shader's reflection are unchanged - no new bindings, no struct layout to get
   wrong. Constraint: `pieces * PIECE_STRIDE * 16 <= 64 KiB` (deko3d's uniform binding cap) and
   `<= n * 16` after scaling.
5. **The source is freed after translation.**
   `shaders_dk.cpp`: `std::string glsl = shader->dec->strBuf_shaderSource->c_str(); delete
   shader->dec->strBuf_shaderSource;` - so a variant created lazily at draw time has nothing to
   rewrite. Keep it (`Shader::glslSource`) for **vertex** shaders when runs are on, or re-read it from
   `shadercache_gl.bin` by the shader's `glslHash` (the port already takes Cemu GLSL from there).
6. **The draw side is nearly free.** `draw.cpp` already ends in
   `dkCmdBufDrawIndexed(R.cmd, mode, indices.count, instances, ...)` - `instances` is a parameter
   (1 today) - and binds the program with one `dkCmdBufBindShaders(R.cmd, Vertex | Fragment,
   shaders, 2)`. A variant swaps `shaders[0]` and passes `instances = pieces`.
7. **The decline must draw nothing.** See 2.1: the deko3d draw entry must check
   `draw_batch::current()` **first** and return without recording anything when it cannot take the
   run.

## 4. What to build

### Step 0 - the hook (the acceptance conditions)

New `gfx/deko/batch_dk.{h,cpp}`: `WWHD_DK_RUNS` switch (default off), `can_hold()` (the switch on, no
geometry shader) registered into `draw_batch::can_hold()` and `draw_batch::runs_requested()` from the
deko3d draw path (`draw_frame_start()`), plus the decline in `draw_impl()`:

```cpp
if (draw_batch::current()) return;  // (declined: gx2 draws the pieces one by one)
```

`gfx/draw_batch.h` gets `runs_requested()` (a renderer that is not Vulkan asks for the runs), and
`gx2/draw_runs.h`'s `batch_on()`/`any_on()` stop caching (finding 2).

### Step 1 - keep the source

`Shader::glslSource` (in `gfx/deko/dk_shaders.h`), filled in `shaders_dk.cpp` where the GLSL is read,
for vertex shaders, when runs are on (finding 5).

### Step 2 - the rewrite

`gfx/deko/batch_glsl_dk.{h,cpp}`: for every block in the mask, find `uf_blockVS<i>[` and shift the
matching inner index (bracket-matched, the index expression can nest), and scale the declared
`vec4 uf_blockVS<i>[n]` to the piece count. Refuse (decline the run) when a block in the mask is not
declared, or when `pieces * stride` does not fit. Keep `maxRange`/`n` checks explicit.

### Step 3 - the variant

A `Shader` copy of the base with its own `glslHash` and `glslSource` = the rewritten GLSL, fed through
the existing compile path: `code_for(shader, std::move(glsl))` -> `glsl_to_deko` -> the uam worker ->
a `ShaderCode` with its own `DkShader`. Cache `(base shader key, blocks mask, pieces) -> variant`;
state `queued / ready / failed` like Vulkan (a failed variant is remembered, never retried hot). The
first run that needs a variant may decline while it compiles - that is correct and invisible.

### Step 4 - the draw

In `draw_impl()`, when `draw_batch::current()` is set and the variant is `Ready`:

- gather the pieces' blocks for every masked bank at `PIECE_STRIDE` into one `stream_alloc` slice
  (`stream_guest`/`submitted_uniform_block` as `prepare_stage` does today), zero-filled past each
  block's copied bytes;
- bind that slice at the block's slot (the `StageBindings::ubo[slot]` path) and the variant's `DkShader`
  where `shaders[0]` is bound;
- `dkCmdBufDrawIndexed(..., instances = chunk)`;
- `draw_batch::consumed() = true` **after** the draw is recorded.

Chunk by `pieces` if a run is longer than the binding cap allows.

### Step 5 - switch it on for players (only if it pays)

A variant is a DKSH the console has never compiled: either accept a one-off compile hitch or add the
variants to the shader template (issue #88) - see
[docs/shader-manifest-release-plan.md](shader-manifest-release-plan.md).

## 5. Verification

1. `WWHD_DK_RUNS=1 WWHD_VK_STATS=1`: `[gx2] draw runs per frame` must show
   `same-state N runs of M draws, N of them drawn as one instanced draw` with N > 0, and
   `[dk] draws per frame` must fall from ~7 200 by roughly the batched count.
2. No `stream full`, no `skipped … streamFull`, no `deko3d messages`, the run survives a long camera
   sweep (`tools/eden/eden_camera_trace.ps1 -HoldRightMs 20000 -HoldLeftMs 20000`).
3. Pictures: `Save-EdenShot` from the same spot with runs off and on, compared with
   `EdenNative::Diff` **against the off-vs-off noise floor** (the scene animates; the off-vs-off
   difference is the reference, the off-vs-on one must be in the same range). Cheapest useful
   discriminator for a wrong rewrite.
4. Then the console: `tools/switch/perf_test.py compare-to main` (the host's per-draw numbers cannot
   rank an aarch64 change - the index path already has NEON specialisations).

## 6. Traps

- Drawing the instanced attempt instead of declining (finding 7) - the corruption looks like random
  missing tufts and vertex explosions.
- `batch_on()`/`any_on()` cached at the first command (finding 2).
- A variant used before its `ShaderCode` is `Ready`.
- Scaling the declared block size but forgetting the index shift (or the reverse) - reads land in the
  next piece's data.
- `pieces * stride` past 64 KiB: deko3d rejects or truncates the uniform binding.
- Instance-rate vertex attributes: the run's pieces would read different attributes per instance, so
  refuse them exactly as Vulkan does.
- The run's pieces must all have non-zero block addresses (Vulkan refuses otherwise).

## 7. Harness

`tools/eden/eden_camera_trace.ps1` (Windows, self-contained) launches the NRO in Eden, advances to
gameplay (keyboard X, which is console A, three times), sweeps the right stick and reports the camera
deltas and the flip pacing; it also sets the `[dev]` variables the measurements need. Focus is
keyboard only - the emulator picture is a touch surface, so it is never clicked.
