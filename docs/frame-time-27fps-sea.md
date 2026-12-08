# The 27 fps sea view: where the frame time goes, function by function

Measured 2026-12-08 on the Switch (handheld, CPU 1020 MHz, GPU 384 MHz), build `v1.4.4+13`, in the sea
view at Outset the console ran at the time: **27.2 fps** (frame 36.8 ms), 6,267 GX2 draws a frame,
render thread busy **838 ms/s** (30.8 ms a frame). Sampled with the port's own sampler
(`profile 20`, 24,492 samples, symbol-exact against the build's ELF), 8,164 samples on the game thread
and 8,164 on the render thread.

A `%` is the share of the thread's wall samples; × 36.8 ms gives the ms a frame. Idle and waiting are
shown too, because at this frame rate both threads spend part of the frame waiting.

## The two threads

| | game thread | render thread |
|---|---:|---:|
| game code (`f_` symbols) | 77.7 % | - |
| port runtime and libraries | 22.3 % | 100 % |
| waiting / sleeping | ~24 % (sleep 17.5 %, condvar 6.7 %) | ~16 % (condvar) |

The render thread's 30.8 ms of work is the longest thread in this view; the game thread's own work
is ~28 ms with ~8 ms of it in the port's runtime.

## The functions, biggest first (matched to the decompilation)

Every name below is the symbol the sampler resolved, followed by the decomp file and line that
implements that guest address (`/* ADDR */` markers in `decomp/wwhd_src`).

### 1. `sead::worker_runtime::drainWorkerQueues` - 3.85 % (1.4 ms)

`decomp/wwhd_src/sead/WorkerQueueSupport.cpp:27` (`/* 02759564 */`)

The main thread hands work to sead's worker threads and waits for it. Flow:

- if `mSingleThread` is 0: for each queue (`mQueueCount`): set `mReservedMode` to the queue (the
  field SEAD#14 calls mReservedMode), reset a frame-local progress index, and if the queue's
  `mCoreMask` has bit 0, call the worker wait dispatch through its vtable; then **spin** until
  `mCompleted[0..2]` summed ≥ the queue's `mTotal` (a virtual call per poll);
- then spin until every worker's `mState` is idle (`allWorkersIdleNow`);
- then, if not all idle, build a snapshot: a frame-local 256-entry counter table, read each worker's
  `mState` into it, and a delay loop;
- finally `mQueueCount = 0`, `mSubmitted = 0`.

**Memory and branches.** The cost is the polling: `mCompleted` and `mState` are written by the worker
threads on other cores, so every poll is a read of a cache line the other core owns (ping-pong), plus
the virtual `mTotal` call. The branches are the single-thread flag, the core-mask bit, the
completed ≥ total loop, the all-idle loop. It is 1.4 ms of the frame spent almost entirely waiting on
other threads; the port's threading docs list it as the reason sead workers are put on core 3
(`cores_switch.h`, `place_guest_thread`).

### 2. `svcStoreProcessDataCache` - 3.27 % (1.2 ms) - the port's own

Not the game: the MEM2 import's write-backs (`import_clean` → `switchcache::clean`), called from the
game's `DCFlushRange`/`DCStoreRange`/`GX2Invalidate` hooks. The GPU reads the game's memory directly
(zero-copy), so every range the game hands to the GPU must be cleaned from the CPU cache first. One
kernel call per range; the callers (sampled): `wave_move`'s flush (`f_02575B6C`), `f_027BEF80`
→ `f_02019D50`, `f_02574D38`, `f_02825158`.

### 3. `memmove` - 2.33 % (0.86 ms) - the port's own

Mostly one caller: `call_display_list` (`gx2_core.cpp`) copying a called display list into its parent
(163 of 192 samples in the earlier grass measurement). Also `gx2::emit` and the submitted-uniform
copy.

### 4. `cBgWMesh::GroundCrossGrpRp` - 2.19 % (0.81 ms)

`decomp/wwhd_src/SSystem/SComponent/c_bg_w.cpp:883` (`/* 0200B380 */`)

The terrain's ground check, descending the collision group tree:

```cpp
if (DispatchGrpThrough(index, chk->mGrpPassChk.get(), depth)) return 0;
if (!groundBox(&pm_grp[index].aab, chk)) return 0;
cBgD_Grp_t *group = &pm_bgd->m_g_tbl[index];
u32 node = group->m_tree_idx, found = 0;
if (node != 0xFFFF) { if (cBgW_GroundCrossRpEntry(this, chk, node)) found = 1; group = &pm_bgd->m_g_tbl[index]; }
++depth;
for (u32 child = group->m_first_child; child != 0xFFFF;) {
    if (cBgW_GroundCrossGrpRpEntry(this, chk, child, depth)) found = 1;
    child = pm_bgd->m_g_tbl[child].m_next_sibling;
}
return found;
```

**Branches:** the dispatch callback (may skip a whole group), the AABB test against the query
position, the tree-node test, the child/sibling loop (recursion into each child group).
**Memory:** `pm_grp[index].aab` (a box per group), `pm_bgd->m_g_tbl[]` (a flat array of group
records: tree index, first child, next sibling - the walk is pointer chasing through it), and the
node tree the entry test reads. Every group in range is visited; the AABB reject is what limits it.

### 5. `kankyo_color_ratio_set` - 1.42 % (0.52 ms)

`decomp/wwhd_src/d/d_kankyo.cpp:666` (`/* 02555E5C */`)

Pure colour arithmetic for the lighting pass, called per light colour:

```cpp
s16 c0 = s16_data_ratio_set(b0A, b0B, blendAB0);   // a + (s16)((b - a) * ratio)
s16 c1 = s16_data_ratio_set(b1A, b1B, blendAB0);
s16 c = s16_data_ratio_set(c0, c1, blendAB1);
s16 v = c + add;
f32 ratio = env->mAllColRatio * blend01;           // env: the global environment light
s16 r = (s16)ftoi(v * ratio);
if (r < 0) return 0;
if (r > 0xFF) return 0xFF;
return r;
```

**Branches:** two clamps. **Memory:** one read of the global environment (`g_env_light`'s
`mAllColRatio`) per call, everything else in registers. Its 0.52 ms is call frequency (per material
colour of every lit model), with the float→int conversion (`ftoi`) and the PPC-exact float ops the
recompiler emulates per call.

### 6. `lighting6::dScnKy_env_light_c::setLightTevColorType` - 1.35 % (0.50 ms)

`decomp/wwhd_src/d/d_kankyo_6.cpp:862` (`/* 02562F5C */`)

Per model: ensure the Tev lighting struct is initialized (mode test + `dKy_tevstr_init` + the
`settingTevStruct` call), read the model's material count from the model data's material table
(`+0x24`), then **loop over every material**:

- `mpMaterials + idx * 0x39C` - the material array's stride is **0x39C bytes per material**;
- if the tevstr's light mode is not 0: read the material's TevBlock and call its vtable's
  `getTevColor(3)`;
- build frame locals (12 floats of view matrix, a `cXyz` light position, a projected position),
  copy the view matrix from the J3D globals (`0x104B45C0 + 0x38`), transform the light position
  twice (`PSMTXMultVec`), then store six floats into the light object and material light,
  `tevstr+0xD8 = tevstr+0x18`, and more colour work below.

**Branches:** init mode (2 tests), `idx < 0` early out, `i16 < mMaterialNum` bounds test, light-mode
test, per material. **Memory:** the strided material array (large stride: one matrix per material is
spread over ~1 KiB), model-data headers, and writes to the tevstr's light parameters.

### 7. `ModelBinding_build` (`j3d::RenderFrameEnvironmentEntries::update`) - 1.27 % (0.47 ms)

`decomp/wwhd_src/JSystem/J3DGraph/RenderFrameEnvironment.cpp:20` (`/* 027FDA54 */`)

Per model update: takes the frame array, index, model matrix and writes the model's frame uniforms
into the uniform buffer the shape draws read. **Memory:** strided writes into the frame's uniform
buffer (each entry's slots), matrix multiply. The sampler attributes it to a function the shipped
ELF names `ModelBinding_build`.

### 8. `gx2::emit` - 1.21 % (0.45 ms) - the port's own

`runtime/src/gx2/gx2_core.cpp`: appending each command (opcode + payload) to the recorded command
stream, plus the display-list copy.

### 9. `ShapePacket::submitShape` - 1.08 % (0.40 ms)

`decomp/wwhd_src/JSystem/J3DGraph/J3DShapeSubmission.cpp:208` (`/* 027F16E8 */`)

Per shape packet (one draw's worth of shape), the J3D binding:

- resource → header → `mMaterialIndex`, `mBindingIndex`;
- `model = shapeModel(this)`, `directProgram = shapeProgram(model, materialIndex, pass)`;
- `binding = model->mMaterialState.mBindings + bindingIndex * sizeof(PacketMaterialBinding_l)`;
- `draw = shapeDrawState(model, bindingIndex)`; early out if the pass bit is not in `mPassMask`;
- `pass == 2 && mDirty` selects another program;
- a frame-local `SafeText` name; if `model->mDirectPrograms` the program frame comes from the table,
  else a named frame `"wii_pipeline"` and a fallback program;
- then the uniform slots (view/model/shape), `changeShapeShader`, and per pass/view
  `bindShapeUniforms`.

**Branches:** null resource, pass mask, dirty pass 2, direct program or not, per pass/view.
**Memory:** pointer chasing model → model data → material array → binding; each binding is a struct
with several pointers.

### 10. `JPADrawExecStripeCross::exec` - 1.02 % (0.38 ms)

`decomp/wwhd_src/JSystem/JParticle/JPADrawVisitor.cpp:1310` (`/* 02835A20 */`)

Particle "stripe cross" drawing, two passes over a linked list:

- count pass: from the head or tail (child order), walk `next`/`previous` following
  `link->mpObject`, counting visible particles (`mDeletionDelay` 0);
- prepare: vertex cache clear of **0x3A80 bytes** in the GPU pool's current swap buffer, hidden test,
  `JPAPrepareStripe`, and a `count * 2 > 750` bail-out;
- build pass: per particle, read the draw params, `angle >> 3` indexes the shared sin/cos table,
  scale by the clip's global scale and pivot, and write vertices into the pool buffer.

**Branches:** list direction (order), count < 2 (twice), deletion delay, hidden, the 750 limit.
**Memory:** linked-list traversal over scattered particle objects (pointer chasing), a 0x3A80-byte
clear of the vertex pool per call, strided writes into it.

### 11. `LayoutPane::updateMatrix` - 1.00 % (0.37 ms)

`decomp/wwhd_src/nw/lyt/PaneMatrix.cpp:98` (`/* 028766CC */`)

The HUD/menu pane tree's matrix update, per pane:

- visibility: `flags & 1` or `context->showInvisible`;
- alpha inheritance: a float↔int conversion through the classic `0x43300000` bit trick
  (`conversion->high = 0x43300000; low = alpha; combined = alpha * inherited; ftoi`), storing
  `inheritedAlpha` and skipping when alpha is 0, the pane is transparent (`flags & 2`) and
  `showTransparent` is 0;
- matrix: `changed` from `flags & 0x10` or `force`, `flags & 0x40` forces, else the parent's matrix
  (or the root matrix), `flags & 0x20` a user matrix.

**Branches:** 5 flag bits. **Memory:** pane content structs and parent pointers; the matrix output.

### 12. `dCcMassS_MngNative::Chk` - 0.99 % (0.36 ms)

`decomp/wwhd_src/d/d_cc_mass_s.cpp:263` (`/* 025170D8 */`)

The mass collision check for a moving cylinder:

- set the cylinder's centre to the actor position, compute its AAB, divide it over the area grid;
- linear scan of every area object in `mMassAreas` (walked by guest address, `mMassAreaCount *
  sizeof(dCcMassS_Obj)`):
  - a quick reject with the divide info (`massDivideChk`),
  - the object → shape, a collider-set test, then `massCrossCo(cylinder, shape, &len)`,
  - on a hit, the hit info is filled (AT/CO object, area, length);
- also the sphere and other shape checks below.

**Branches:** the AREA flag, per-object divide reject, collider-set, cross test. **Memory:** a linear
array scan with two levels of indirection per object (object → shape), the cylinder AAB. This is
O(area objects) per moving actor per frame.

### 13. `background_world::dBgW::WallCorrectGrpRp` - 0.99 % (0.36 ms)

`decomp/wwhd_src/d/d_bg_w.cpp:303` (`/* 024F3498 */`)

The wall check's recursive descent, the same shape as GroundCrossGrpRp:

```cpp
if (dispatchGroup(this, grp_id, acch->mGrpPassChk, depth)) return false;
if (!cM3d_Cross_AabCyl(tableAddress(pm_grp, grp_id), ea(acch->m_wall_cyl))) return false;
u32 tree_idx = group(pm_bgd->m_g_tbl, grp_id)->m_tree_idx;
if (tree_idx != INVALID && WallCorrectRp(acch, tree_idx)) ret = true;
depth++;
u32 child_idx = group(...)->m_first_child;
while (child_idx != INVALID) {
    if (WallCorrectGrpRp(acch, child_idx, depth)) ret = true;
    child_idx = group(...)->m_next_sibling;
}
```

**Memory:** group AAB vs the wall cylinder, the group table, the triangle table; recursion per child.

### 14. `wave_move` - 0.98 % (0.36 ms)

`decomp/wwhd_src/d/d_kankyo_rain_wave_move.cpp:45` (`/* 0256A448 */`)

The sea waves and wind: gets the environment, wind vector, wave packet, camera and player; reads the
stay room's file list for the sea level; then a **chain of stage-name string comparisons**
(`waveStage("A_umikz", ...)`, `"Opub"`, `"Orichh"`, `"Ojhous2"`, `"LinkRM"`, `"Onobuta"`, ...), each
setting a fixed sea level; then the per-frame wave simulation over the visible grid and the draw.
**Branches:** the stage chain (a strcmp per name per frame), room validity, camera presence.
**Memory:** the environment and wave packet structs, the room data, and the wave grid arrays.

### 15. `drawVrkumo` - 0.89 % (0.33 ms)

`decomp/wwhd_src/d/d_kankyo_rain_drawVrkumo.cpp:5` (`/* 02575B6C */`)

Cloud drawing: builds a `CloudWork`, repeatedly re-fetching the environment (`getEnvironment()` is
called six times in the first lines), converts the cloud and centre colours through the cloud SDK
(`convertColor`, `scaleColor` with the environment's scales), then sets up and draws the cloud
packets. **Branches:** special-stage test, colour channel loops. **Memory:** the environment
struct, colour structs, and the cloud packet buffers.

### 16. `daSea_packet_c::execute` - 0.89 % (0.33 ms)

`decomp/wwhd_src/d/actor/d_a_sea.cpp:579` (`/* 0246C088 */`)

The sea surface: copies the player position, converts it to grid indices (`Pos2Index` for x and z),
checks the room change, interpolates the flat water value (`CalcFlatInter`), sets the global wave
level (`dKy_usonami_set`), sets the draw bounds (±25,600 around the player), updates the cull flag,
then queries the water height at the player and rebuilds the grid of heights around it
(`mWaterHeightMgr.GetHeight(x, z)` reads the height grid).

**Memory:** the water height manager's grid (indexed by the converted position), the wave arrays.

### Others above 0.5 %

| function | % | decomp |
|---|---:|---|
| `kankyo_getEnvlight` | 0.76 | `d_kankyo.cpp:629`: lazy global, guard + fixed address |
| `sqrtf` (d_grass) | 0.70 | the game's square-root helper through the FPU |
| `ModelPipeline_l::updateLighting` | 0.67 | per-model light setup |
| `J3DUClipper__clip` | 0.64 | J3D frustum clipping (aabb tests per shape) |
| `BgSystemHD::dBgS::WallCorrect` | 0.62 | enters the wall recursion of #13 |
| `introsort` (snapshot dedupe) | 0.65 | the port's own: sorting a display list's uniform ranges |
| `svcArbitrateLock` | 0.87 | guest thread synchronisation (kernel) |

## The port's own side, on the render thread (30.8 ms busy)

| our function | % | ms/frame |
|---|---:|---:|
| `draw_impl` (the per-draw path) | 13.8 | 5.1 |
| `apply_regs` (register writes) | 11.7 | 4.3 |
| `pack_uniforms_cached` (the ufBlock gather) | 10.9 | 4.0 |
| `memmove` | 4.1 | 1.5 |
| `prepare_stage` (targets, textures, blocks) | 2.8 | 1.0 |
| `alu_continue` (the uniform-register continuation) | 2.3 | 0.9 |
| `find_held` (snapshot lookup) | 2.1 | 0.75 |
| `execute` / `execute_one` / `execute_op` (the command loop) | 4.5 | 1.7 |
| `bind_stage` | 1.8 | 0.66 |
| `program_hash_at` | 1.5 | 0.56 |
| `index_list` | 1.3 | 0.47 |
| the GPU-submit ioctl | 1.4 | 0.5 |

These are proportional to the 6,267 draws: about 5 µs of CPU per draw across the path.

## What that says

- The heaviest single item is the game's own per-frame work spread over hundreds of small
  functions; the biggest function is 1.4 ms and it is a wait.
- The collision descent (GroundCrossGrpRp + WallCorrectGrpRp + WallCorrect ≈ 1.4 ms) and the lighting
  chain (setLightTevColorType + kankyo_color_ratio_set + getEnvlight + updateLighting ≈ 1.9 ms) are
  the two biggest game-side families.
- The port's own cost is split between the game thread's write-backs and display-list copies
  (~2.1 ms) and the render thread's per-draw path (~16 ms of the 30.8).

## Saved for later

> Pack without the gather (FULL_CBANK + binding the game's block through the MEM2 import): removes
> most of the 3.5 ms pack. Big: shader source change, offline DKSH rebuild, lockstep check.

## Two caches that hid a whole object (2026-12-08, both fixed)

Both came from the same round of per-draw caching and both made one object vanish with no error, no
skip counter and no crash - the title screen's boat, in this case. Worth remembering when adding a cache:

- **A `static StageBindings` may only be bound when it was just filled.** `alu_continue` kept its
  vertex-stage bindings in a static and bound them after an `if` that fills them *only when the vertex
  stage changed*. A draw that continued the previous one on a **pixel**-stage change alone therefore
  re-bound another shader's uniform buffers and textures onto the current vertex shader: wrong
  matrices, mesh collapsed out of sight. Bind inside the block that resolved the stage
  (`draw.cpp`, `alu_continue`).
- **A register generation covers one category, not one meaning.** The render-target bind skip compared
  `g_reg_gen[kRegCatTargets]` - the buffers' own registers - and skipped the 8-way compare of the
  resolved set. But *which* buffers are active comes from `CB_COLOR_CONTROL` and `DB_DEPTH_CONTROL`,
  which are `kRegCatTargetState`: a draw could switch the active set without moving that generation and
  was bound into the previous set, rendering elsewhere or nowhere. Compare those two words by value in
  the gate (`draw.cpp`, the targets' `same` check) and store them at the bind.

## How this compares: general guidance, and the Twilight Princess NX port

Researched 2026-12-08. Two sources: general game/C++ optimisation guidance, and the code of
`The-Legend-of-Zelda-Twilight-Princess-Alek-s-Ultimate-NX-Edition` (Twilight Princess, whose engine is the
Wind Waker engine's sibling, on the GC API), which is a modern port with its own GPU abstraction.

### What the general guidance says

- **A CPU-bound render thread is nearly always draw-call overhead.** The fix is fewer draws, not faster
  draws: batch objects that share state, instance copies of a mesh, merge meshes and materials.
  (Epic's CPU profiling guide; Arm's draw-call batching guide: aim under ~1000 draws a frame on
  Vulkan-class APIs, under ~500 on GL ES; Unity's render-thread guidance.)
- **Keep per-draw work proportional to what changed.** Persistent material/state data on the GPU, and
  batching the bind and draw commands, is what the SRP batcher and bind-group memos do.
- **Cache behaviour decides more than instruction count.** Data touched together should live
  together; linear access beats scattered access (Godot's CPU optimisation guide, Unity DOTS tips:
  batch by task so a table is loaded once instead of once per object).
- **Fewer shader/pipeline variants**: every extra variant is compile time and a lookup.

Our port follows all four: the draw count is the wall (6,267 draws, ~5 us each), which is why the
measured wins came from continuation/batching and from memoising lookups; the remaining per-draw cost
is a flat validation/bind path.

### The Twilight Princess NX architecture (Dusklight + Aurora)

Twilight Princess NX runs on **Aurora**, a graphics abstraction whose main backend is **WebGPU**
(Dawn, with NVK on the Switch), plus an experimental **deko3d** backend. That deko3d backend's design
and code come from **SwitchWaker** (the GC Wind Waker port), whose platform layer in turn comes from
**SwitchWakerHD** - this port (aurora/lib/deko/README.md credits all three). So the GPU side of the two
projects shares an ancestor, and the interesting difference is the *GX path* above it.

Aurora's GX layer (`extern/aurora/lib/gx`):

| piece | what it does |
|---|---|
| `fifo.cpp`, `command_processor.cpp` (1,065 lines) | reads the game's GX **FIFO** on a FIFO thread, one command at a time - the hardware command processor's role |
| `pipeline.cpp` + `lookup_memo.hpp` | `LookupMemo<PipelineConfig, PipelineRef, ShaderInfo, 256, 4>`: a bounded 256-set x 4-way LRU memo of **whole resolved pipelines**, keyed by the full `PipelineConfig` bytes plus a hash and a generation (a generation change empties it) |
| `texture.cpp`, `shader.cpp` (1,991 lines), `shader_info.cpp` | texture translation, GX shader translation and shader info |
| `index_gen.hpp`, `dl.cpp` | index generation, display-list handling |

and the deko3d backend (`lib/deko`): Aurora records every frame as if for WebGPU (Dawn's Null device
as the object model) and `dk_encode.cpp` turns the recorded frame into deko3d commands, with an
offline DKSH cache (`romfs:/initial_dksh_cache.bin`) and a local one for what the console compiles.

### The pipelines side by side, for the parts we optimise

| | TP NX (Aurora) | this port (SwitchWakerHD) |
|---|---|---|
| command source | the game's GX FIFO, read on a FIFO thread | GX2 display lists, executed by a render thread (submitted-uniform snapshots) |
| per-draw state | one **whole-pipeline** memo: hash + full config compare, 1,024 entries, LRU by set | incremental binds: each stage's state is compared piece by piece against what is bound (`StageBindings`, target/shader/fixed-state caches), with register generations to skip unchanged groups |
| shader/pipeline | Dawn pipeline objects, plus an offline shader cache | translated GLSL per (programs, state) key, DKSH offline cache, combo table 16k x 4 ways |
| uniforms | WebGPU bind groups | the ufBlock gather (the remapped uniform array) + pushed granules; guest uniform blocks as UBOs |
| textures | bind-group memo | per-unit texture cache + 8,192-entry table keyed by the resource words |
| draw batching | none: each GX draw becomes one wgpu/deko3d draw | same-state runs (the grass) and the uniform-register continuation (the shadow casters): 1,100 + 3,683 draws a frame take a short path |
| GPU backend | WebGPU first; deko3d as a second, experimental path | deko3d only |

### What that suggests for us

- Their strongest idea that we do not have is memoising a **whole pipeline configuration** by its full
  bytes. Our equivalent pieces are per-stage; a whole-draw memo keyed by the configuration would only
  pay where the same full configuration repeats, which in our scenes is the continuation case we
  already special-case.
- Their FIFO design keeps the game's own command stream (as the hardware did) instead of re-deriving
  draws from display lists; it also has no equivalent of our submitted-uniform snapshot problem
  (they read the stream at the pace the game wrote it, so blocks are read as submitted).
- Where this port is ahead: draw-level batching and continuations, and a single direct GPU path with
  no record-then-encode step.
- The shared lesson from both codebases and the general guidance is the one our measurements keep
  showing: on this CPU the win is in *per-draw* work, so it comes from doing fewer draws or doing
  strictly less for each - not from micro-optimising inside one draw.

### Tried: the pipeline-memo idea, in the form our model can use (2026-12-08)

A whole-configuration memo catches nothing new here (the continuation already covers the consecutive
repeats and the binding cache the rest), but the analysis behind it found a real defect in our shader
memo: a uniform block's **address** counted as a shader-key change, so every draw whose per-model block
moved (the shadow casters, the grass) missed the memo and recomputed the whole state hash
(`gather_state` + `hash_words4` + `shader_combo_state_hash`, ~1.7 % of the render thread) - although
the translation reads a block's entries at fixed offsets and never its address. Masking the address
word in the deko3d backend's shader key (the size word stays conservative) took the render thread in the
grass scene from 738 to **716 ms/s** (30 fps held): the largest single win of the round.
