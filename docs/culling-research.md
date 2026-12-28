# Culling research

Date: 2026-12-17. Question: does Wind Waker HD (this port) support any modern culling system, and if
not, what could be implemented with a small or moderate rewrite that measurably increases performance?

Sources read: `origin/main` of this checkout — `runtime/src/gfx/deko/*`, `runtime/src/gx2/*`,
`runtime/third_party/deko3d/include/deko3d.h`, `decomp/wwhd_src/f_op/f_op_actor_mng_2.cpp`,
`decomp/wwhd_src/agl/DrawPreparation.cpp`, `decomp/wwhd_src/hd/hd_layer_shadow.cpp`,
`decomp/wwhd_src/d/d_grass.cpp`; docs:
[gpu-optimizations-spike.md](gpu-optimizations-spike.md), [optimizations-2026-12.md](optimizations-2026-12.md),
[shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md),
[grass-batching-alternatives.md](grass-batching-alternatives.md), [deko-draw-runs-plan.md](deko-draw-runs-plan.md),
[grass-batching-o1-replay-plan.md](grass-batching-o1-replay-plan.md), [decomp-notes.md](decomp-notes.md).

**Short answer:** no modern culling exists in the game (frustum culling per actor/item, per-actor
distance scaling, cascade-fitted shadow culling, and the GPU's early-Z/zcull — nothing else). The
game's own logic-safe culling is already near the limit of what logic allows: actor visibility decides
RNG, so culling *must* stay bit-exact (see §2). What is missing is **renderer-side** visibility work,
and with moderate rewrites two things pay off: (1) **Hi-Z occlusion culling** of the main scene's
draws on the render thread, using bounds the game's cull check already computes (CPU + GPU time); and
(2) **fewer shadow draws** — shadow draws are 66 % of all draws — via per-instance shadow batching
and a tighter caster cull. A larger (but still bounded) variant replaces the CPU Hi-Z readback with a
compute pass and indirect draws, which helps GPU-bound views only.

---

## 1. What culling exists today

### 1.1 The game engine (all game-thread, logic-side, from the decomp)

| System | Where | Granularity / what it does |
|---|---|---|
| Actor frustum cull | `fopAcM_cullingCheck` `025D6CE8`, `fopAcM_checkCullingBox` `025D6B70` (`f_op_actor_mng_2.cpp` 463–500) | Per actor per camera process: cull box or sphere (`cullType` +0x2DB, box +0x34C/+0x358, `cullMtx` +0x348) against the shared `mDoLib_clipper` frustum (`024F8068`); `cullSizeFar` +0x364 multiplies the far plane (distance culling). Box transformed by the actor's `cullMtx` (the model's base TRMtx). |
| World / Bg | `daBg_Draw` | Same clipper, per Bg model. |
| HD agl draw items | `agl::DrawPreparation_l::intersectsCullVolume` `027CC288`, `intersectsBoxCullVolume` `027CEA18`, inline `isBasicDrawVisible` `027CC78C` | Per draw item: one position + radius (`mScale`) or AABB against near/far + 4 side planes. Used for particles, effects, weather, sea/other agl-drawn geometry. |
| Grass / trees | `d_grass.cpp` (`J3DUClipper` per tuft), tree sway `Unit_c` | Per tuft. |
| Particles | `pa_J3DUClipper_clip` `02838148` | Per emitter. |
| Stage distance | `dStage_stagInfo_GetCullPoint` | Per-stage far distance used by some actors. |
| Shadow cascades | cull job `027C93A8` (worker job, `interp.cpp` 1086–1132); `drawShadowCascade` `02737D54` → `drawShadowList` `027F1088` | The light's frustum is fitted to the camera-slice footprint per cascade; the cull job builds one cull view per cascade and the shadow lists are culled against it (`hd_layer_shadow.cpp` 740–803, `hd_layer_shadow.cpp` 893). Cascades 0/1 draw world+actors+effects, cascade 2 actors only. |

That is everything. **No occlusion culling anywhere** (the only depth-dependent visibility is the
sun's 5-point depth peek `dKyr_sun_move`/`peekData`, deciding a lens flare — see [performance.md](performance.md)
"Sun check"). **No mesh LOD** for actors or terrain (only `agl::PrimitiveShapes` index-count LOD for
particle shapes, `agl/PrimitiveShapes.cpp` 241–325). **No PVS/portals.** **No GPU-driven culling.**

### 1.2 What the port adds

- **zcull** (GPU per-tile early-Z), on by default since PR #78: one pure-GPU change took Outset tall
  grass 23.4 → 29.4 fps ([gpu-optimizations-spike.md](gpu-optimizations-spike.md) 1). It is the only
  occlusion-like mechanism running today, and it is fragment-level only — vertex work, per-draw CPU,
  and command submission still happen.
- **Picture > Shadow maps** (0.5x / 1x / 2x): the only remaining player shadow option. The
  Shadow details modes (Continuous dropped cascade 0) and the Shadow fit crop hold were removed
  on 2026-12-22; see [shadow-system.md](shadow-system.md).
- **Grass draw distance** (Graphics tab): per-patch distance drop, Vulkan + native draw path only;
  the precedent for "cull draws in the renderer" including its complications (batching refusal,
  `batch_draw_part2.h` 124).
- **GamePad-only picture skip**: drops draws writing a target that never reaches the TV
  ([switch-port.md](switch-port.md) 759–810) — proves renderer-side draw skipping is an accepted
  technique in this port.
- The deko render thread does **no culling**: it replays the recorded GX2 command stream
  (`OP_DRAW`/`OP_DRAW_INDEXED` in `gx2/gx2_cmd.h`; native packets `OP_PACKET_DRAW`), classifying draws
  in `gfx/deko/draw.cpp`. Per-draw cost after the 2026-12 round: **~3.9 µs**, 6,600–7,300 draws/frame
  in dense areas (main scene ~2,700–3,000; shadows ~3,670–4,150 = ~66 % of draws and ~35 % of GPU)
  ([optimizations-2026-12.md](optimizations-2026-12.md), [gpu-optimizations-spike.md](gpu-optimizations-spike.md) 1).

### 1.3 What deko3d exposes (checked in `runtime/third_party/deko3d/include/deko3d.h`)

- `dkCmdBufDrawIndirect` / `dkCmdBufDrawIndexedIndirect` — **indirect draws exist** (single draw args
  from a GPU address; no multi-draw indirect, no count-from-CPU-per-draw batching).
- `dkCmdBufDispatchCompute` / `DispatchComputeIndirect`, `DkStage_Compute` — **compute exists**
  (unused by the port today).
- `dkCmdBufReportCounter` with `DkCounter_SamplesPassed` etc. — **sample counters exist** (used only
  for timestamps today, `backend.cpp` 769–916).
- No occlusion-query API (the agl `occlusion_query` shader technique is only a shader name in
  `decomp/wwhd_src/agl/ShaderHolder.cpp` 110–120; nothing calls a GX2 query API).

So the earlier "no MDI, no queries → no GPU options" framing was too pessimistic. What deko3d can't do
is one command issuing many draws; every draw stays one host command.

---

## 2. Constraints any culling change must respect

1. **Game logic depends on culling results.** A drawn actor consumes random numbers in its draw (the
   exact-cull machinery documents this: `interp.cpp` 787–800, `f_op_actor_mng_t60_cull.h`). Anything
   that changes *which actors the game decides to draw* breaks 30 fps determinism, saves, frame dumps
   and the perf harness. **Actor culling stays untouched.** Renderer-side skipping (deciding not to
   execute a draw the game already recorded) is safe: no guest memory, no RNG, no logic.
2. **The decomp is frozen.** All work is port-side (`runtime/src`, hooks in `tools/recomp/hooks.txt`,
   overrides under `tools/switch/guest-mod-overrides/`).
3. **Which thread is the wall differs by view** ([gpu-optimizations-spike.md](gpu-optimizations-spike.md) 1):
   dense island views (pig farm, 6,600–7,300 draws) are **render-thread bound** (~990 ms/s); tall
   grass and some village views are **GPU-bound at 384 MHz**; sea views are **main-thread bound**.
   Culling can only help the first two: a renderer-side skip saves render-thread µs, and skipping
   GPU work saves GPU ms; main-thread-bound views gain nothing from it (their time is in game code).
4. **Nothing may add meaningful CPU cost per drawn draw.** A test must cost a fraction of the ~3.9 µs
   a draw costs to prepare, or run on the GPU. Dense views are CPU-bound on the render thread.
5. **Player defaults and test options** follow AGENTS.md: a diagnostic ships off in the Dev tab;
   anything that changes the picture is a player setting; measured decisions come from console A/B.

---

## 3. Option A — Hi-Z occlusion culling of the main scene's draws (recommended, moderate)

Skip draws whose geometry is fully behind what already wrote depth in the previous frame. Runs
entirely on the port side; the picture stays pixel-identical wherever the test is conservative.

### 3.1 Data path

1. **Bounds at the existing cull check (game thread, result unchanged).**
   `hook_025D6CE8` already wraps `fopAcM_cullingCheck` (`test_aids.cpp` 776–820 → `interp_exact_cull`,
   `interp.cpp` 1144–1280). Alongside the unchanged original call, record for each checked actor:
   world-space bounding sphere (transform the actor's local cull box `+0x34C..+0x35B` by `cullMtx`
   `+0x348`, radius = half diagonal × max row scale; `cullSizeFar` only moves the far plane, not the
   box), and the key: the `cullMtx` guest address (normally the J3D model's `mBaseTransformMtx`, which
   is what the model's vertex-shader matrix uniform block carries). Actors using `cullType` sphere are
   the same with radius. Skip recording for fixed-matrix draws (sea, sky, effects — they have no
   actor box, so they stay uncullable anyway).
   **Snapshot it per pass** (like `gx2/submitted_uniforms.h`'s `Snapshot::build`): the render thread
   runs one display list behind the game thread, so a live shared table would race; freeze the pass's
   records at list submission and read the frozen copy on the render thread.
2. **Draw → sphere on the render thread.** When executing a draw, read the vertex-shader uniform block
   addresses already present in the registers (`mmSQ_VTX_UNIFORM_BLOCK_START*`; the 16-word block
   headers are already parsed by the draw path for `draw_batch`). If a block address hits the
   frozen table, the draw belongs to that actor's model; transform the recorded sphere by the matrix
   bytes (already in the uniform snapshot — zero guest reads). No hit → draw without testing
   (conservative). Multi-model actors: only the model whose matrix is `cullMtx` is testable.
3. **Hi-Z.** After the main scene pass, downsample the main depth to a small max-depth pyramid, e.g.
   160×90 f32 (83 KB, ~16:1 vs 1280×720). The port already copies depth pixels to CPU memory with the
   copy engine and a slot ring (`gfx/deko/depth_peek_dk.cpp`: uncached `DkMemBlock`, `CopyImageToBuffer`,
   `sync_barrier(DkBarrier_Full, Image | L2Cache)`, `frame_done` gating, answers read on the CPU a
   frame later). Build the pyramid with a tiny fullscreen pass (or reuse the game's own depth
   reduction made for AO at 640×360, `surfaces.cpp` 1714) into a GPU-readable R32F target, copy the
   top level into the ring. Cost: ~100 KB/frame of copy, negligible GPU, no CPU work.
4. **Test, per candidate draw (render thread).** Project the sphere with the **previous** frame's
   view-projection (the one that produced the depth in the Hi-Z) and with the current one, take the
   union; screen rect from center±radius, pick the pyramid mip whose texel ≥ rect size (or sample the
   4 corners' mips), and mark occluded only when the sphere's *nearest* view depth is behind the
   pyramid's **maximum** depth over the covered texels, with a margin (1–2 texels + a movement
   margin for animated actors). Expected cost ~0.2–0.5 µs per candidate draw.
5. **Skip.** If occluded, return before state setup/resource packing/submit: the entire ~3.9 µs is
   saved. Downloading the Δ: the same-state continuation path in `draw.cpp` remains valid because a
   skipped draw touched nothing.

### 3.2 Scope and safety

- **Main scene pass only** at first (the 1280×720 color+depth target, opaque draws). Exclude: the
  shadow passes (a caster outside the camera view still casts into view), translucent/alpha-blended
  draws (their occlusion is valid visually, but start simple), stencil/special-state draws, feedback
  /capture passes, the GamePad's own 854×480 view (separate depth), post/fullscreen passes.
- **Depth peek interaction:** `depth_peek_dk.cpp` reads the sun's 5 depth points from the main depth.
  Skipped draws are behind existing depth, so they cannot change the depth buffer's value at any
  pixel that was already occluded — the peek reads the same depth bytes. Validate anyway: the peel
  points can lie in the *padded sphere* region where we skipped a draw that was actually visible
  because the sphere was inflated; the conservative test avoids that by requiring full sphere
  occlusion.
- **Feedback effects** (e.g. the shoreline foam sampling last frame's color) — skipping hidden opaque
  draws does not change the visible picture; keep them out of the cull set if in doubt.
- **Camera cuts/teleports:** a cut invalidates previous depth — require the current and previous
  view-projection to differ by less than a threshold (or flush the Hi-Z on a pass change/scene load).
- **Dynamic resolution:** scale the pyramid with the internal resolution (`img.pw × img.ph`), as
  `depth_peek` does (`depth_peek::pixel(cells[i*3], depth->img.pw, 640)`).
- **Determinism:** the output is pixel-identical when the test is conservative, so unlike Shadow
  details it is not a look setting; still gate it behind a Dev/raw switch for A/B (`WWHD_OCCLUSION=0/1`),
  and default off until the console numbers say otherwise.

### 3.3 Expected effect (to be measured)

- **Dense island views (render-thread bound):** the main scene's ~2,700–3,000 draws are the candidate
  set. If 20–40 % are occluded (a plausible range; the census decides), that is ~550–1,200 skipped
  draws × 3.9 µs ≈ **2–4.5 ms of render-thread time per frame** — directly what limits those views
  (972–998 ms/s busy vs 33.3 ms budget).
- **GPU-bound views:** the skipped draws' vertex and pixel work disappears (the tall-grass view is
  zcull-limited after fragments; skipping tufts behind the terrain removes vertex work too). This
  overlaps with the grass draw-run batching work (`docs/grass-batching-o1-replay-plan.md`); a run's
  pieces are drawn one by one in the O1 replay loop, so a per-piece skip can be added there.
- **Not affected:** shadow draws (66 % of draws) and the sea/main-thread bound views.

### 3.4 What makes it "moderate"

Touches: the existing `025D6CE8` hook + a per-pass record snapshot (runtime data + freeze); the deko
draw path (lookup + sphere test + skip before the state work); a small depth pyramid pass + copy ring
(mostly cloning `depth_peek_dk.cpp`); `gfx/renderer` switch + Dev row. No shader cache/DKSH change, no
decomp change, no new pipeline formats. Estimate: a few hundred lines of new runtime code plus a
depth-pyramid shader pair (which is an offline DKSH addition only if done as a shader — a compute or
fullscreen pass; could reuse an existing downsample shader).

---

## 4. Option B — fewer shadow draws (small–moderate; the largest draw class)

Shadow draws: ~3,670–4,150 a frame in heavy views = ~66 % of draws, ~35 % of GPU time, 3.8 µs a draw
on the render thread ([gpu-optimizations-spike.md](gpu-optimizations-spike.md) 1). Two levers, neither
a "culling system":

1. **Instanced shadow draw path** (already the "what is left" recommendation in
   [optimizations-2026-12.md](optimizations-2026-12.md)): the 4,000 shadow draws are runs with the same
   geometry whose only difference is one per-model matrix (`drawShadowCascade` walks six lists per
   cascade; cascades 0/1 draw the full set). A vertex-shader variant reading the matrix from a
   per-instance array by `gl_InstanceIndex` turns ~4,000 draws into a few hundred — the same idea as
   the Vulkan grass batch (per-piece uniform block rewrite), applied to the shadow path. Saves both
   CPU (draw prep) and GPU (state changes); moderate effort, new DKSH cache entries (offline build,
   lockstep check).
2. **Tighter caster culling** (small): the cascade cull is already fitted to the camera slice (the
   light frustum contains the slice's 8 corners, so the earlier idea "cull casters against the camera
   frustum extruded along the light" is essentially what the existing light frustum does — little to
   gain). What remains is the mode-2 square crop: it is sized by the slice's far-plane *diagonal*,
   2-4x the band length. The old Shadow filtering/fit controls and Shadow details modes were removed
   ([shadow-system.md](shadow-system.md)); the current build uses the game's crop side with the
   always-on mask filter. Culling the casters to the slice's actual light-space footprint (+ ~6 %
   margin for the mask's normal offset/dither) while the map stays the game's square is a port-side
   change in the cull job `027C93A8` / `updateShadowSurface` and is picture-safe. Gain unknown until
   measured (fewer casters in cascades 1/2), effort small.
3. **Player-side options:** only Shadow maps 0.5x remains (the removed Shadow details Continuous
   dropped ~1/3 of shadow draws). Not a default change.

---

## 5. Option C — GPU-side occlusion via compute + indirect draws (moderate–large, GPU views only)

deko3d exposes `dkCmdBufDispatchCompute` and `dkCmdBufDrawIndexedIndirect` (single indirect draw,
args in a GPU buffer). With the same recorded bounds as Option A:

- The render thread uploads one descriptor per candidate main-pass draw (sphere, matrix, indirect
  arg slot) into a GPU buffer, dispatches a compute shader that tests each sphere against the
  previous frame's Hi-Z **texture** (no CPU readback), and writes each draw's
  `DkDrawIndexedIndirectData` (index count = real count, or 0 when occluded) into an args buffer.
- Each draw is then issued as `dkCmdBufDrawIndexedIndirect(...)`. The host still sets state and
  records one command per draw, so **render-thread CPU stays ~the same**; the win is GPU only (vertex
  fetch/raster skip for occluded draws; zcull already kills their fragments, this removes vertex and
  setup work). Needs a compute shader in the offline DKSH cache and a per-draw indirect args layout.

Value: only worth it if the census says the GPU-bound views (tall grass, some villages at 384 MHz)
have many occluded draws after zcull, and Option A's CPU-side test is too expensive for those views
(they are GPU-bound, so Option A costs nothing extra there anyway). Start with A; consider C only
if a GPU-bound view still needs milliseconds after A.

A full GPU-driven *state* path (binding everything from GPU descriptors) is not worth it: per-draw
CPU is a third of the frame in the densest views and a bindless-style rewrite of the state path is
large and risky.

---

## 6. Not recommended / closed

| Option | Why |
|---|---|
| Occlusion queries (`DkCounter_SamplesPassed` exists) | Per-draw queries cost CPU + GPU sync/serialization on Maxwell, need a 1–2-frame readback, and can't skip the host-side draw preparation. Hi-Z does the same test on data already produced. |
| Actor-level occlusion inside `fopAcM_cullingCheck` | Changes which actors draw → changes RNG and game logic; the exact-cull machinery exists to prevent exactly this (§2.1). |
| Multi-draw indirect / GPU-driven draw generation | deko3d has no MDI; one host command per draw remains. |
| PVS / portals | Needs per-stage authoring and tooling; not a code change. |
| Mesh LOD | No LOD geometry exists in game data; content/tooling work. |
| Reordering draws for early-Z | zcull already does early-Z; draw order changes blending/state; not worth the risk. |
| Dropping "repeated" shadow draws | Already tried in 2026-12; grouping was an artefact of comparing uniform block ids, never fired ([optimizations-2026-12.md](optimizations-2026-12.md) "Measured and rejected"). |
| Shadow caster test against the *camera* Hi-Z | Invalid: a caster outside the camera view can still cast a shadow into view. |

---

## 7. Recommended order and measurement

1. **Census first (cheap, decides A and B):** in a debug build, record the cull spheres at `025D6CE8`
   and count, per frame, how many main-pass draws hit a recorded sphere and how many would pass a
   conservative Hi-Z test against the previous frame's depth (dump a small 2D table on the console
   or run on Eden). This also tells the shadow-draw share after the 2026-12 changes. It costs a
   couple of days and avoids building a culler nothing hits. Existing tools: `WWHD_CULLLOG` (trace of
   the actor check, `test_aids.cpp` 773–820), `WWHD_DRAW_RUN_CENSUS=1` (draw classes/joins),
   `WWHD_RENDER_STATS`/`[dk] GPU passes`.
2. **Option A** for the main scene (render-thread-bound dense views, GPU-bound views). Gate with a
   Dev/raw switch; validate pixel-identity against the same camera walk (frame dumps, save state)
   before any console A/B.
3. **Option B1 (instanced shadows)** is the known big lever independent of culling; it is already the
   documented next step for the render thread and can be done in parallel.
4. **Option B2** (tight caster cull) is small; fold it into the census's shadow numbers.
5. **Option C** only if the census shows GPU-bound views with many occluded draws and A isn't enough.

Verification per change: build with the pinned toolchain, then `tools/switch/perf_test.py compare-to main`
(ABBA, 4 boots; tell the user before the console restarts), and read the `[dk] clocks` line first
(sys-clk overrides make numbers meaningless). Judge on `render thread busy`, `us per draw`,
`[dk] GPU passes` and fps of the same camera sweep — the numbers to beat are 27.2 fps / 870 ms/s in
the sea round and 29.4 fps at Outset grass with zcull.

---

## 8. Implementation recommendation — same picture, faster

The owner's rule for this recommendation: **the picture must not change** (for the same game state
and camera, the output is byte-identical to today's), **game logic must not change** (no culling
decision in game code), and the frame must get cheaper. The plan below is ordered by
gain-per-effort; each phase is shippable on its own, behind `WWHD_OCCLUSION`/raw switch first, and
promoted to a default only after the console A/B and the pixel-identity check pass.

### 8.1 Phase 0 — census (1–2 days, changes nothing)

- Reuse the existing `hook_025D6CE8` in `test_aids.cpp` (it already wraps the cull call):
  when `WWHD_CULL_CENSUS=1`, record `{cullMtx, world center, radius}` per actor into a per-pass
  vector; on the render thread, count main-pass draws whose vertex-shader uniform block address hits
  a recorded `cullMtx` and, after a depth readback exists, how many pass the conservative test.
  Log `[cull census]` every 300 frames like `run_census` (`gx2/draw_run_census.h`).
- Also split the frame's draws by target (main 1280×720, shadow, UI/post, GamePad) so the candidate
  set is exact. This decides A vs C and sizes the gain before any skipping code is written.

### 8.2 Phase 1 — Hi-Z occlusion skip for main-scene opaque actor draws (the core change)

**What is skipped:** a main-scene draw whose actor's bounding sphere is completely behind the
previous frame's depth buffer. Everything else is drawn exactly as today. No shader change, no
pipeline change, no guest writes.

1. **Bounds (game thread → command stream).** Add `record_bound(matrixAddr, center, radius)` called
   next to the unchanged `f_025D6CE8_orig` call (and the points where actors register their cull
   box; `cullType` box/sphere both reduce to a world sphere; `cullSizeFar` does not change the box).
   Freeze the vector into the command stream with a new command, mirrored on
   `OP_SUBMITTED_UNIFORMS` (`gx2_cmd.h`, `gx2_submitted_uniforms.h`): the render thread applies a
   bounds table when it reaches that command, so it sees exactly the pass's records while running
   one display list behind. No locks, no races.
2. **Lookup (render thread, `gfx/deko/draw.cpp`).** At the top of the draw entry (before the
   continuation and full paths, after the existing register parsing): the VS uniform block 0 address
   (`mmSQ_VTX_UNIFORM_BLOCK_START*` word 0, already used by `draw_batch`/`alu_continue`) is the
   lookup key. Hit → transform the recorded sphere by the matrix already in the submitted uniform
   snapshot; miss → draw.
3. **Hi-Z.** After the main scene depth is complete, a small max-reduction pass (4×4 per level:
   1280×720 → 640×360 → 320×180 → 160×90 → 80×45) writes a **linearized max-depth** pyramid into an
   R32F image; the top level (~160×90, 58 KB) is copied to a 3-slot CPU ring in an uncached
   `DkMemBlock` exactly like `depth_peek_dk.cpp` (`CopyImageToBuffer`, `sync_barrier(DkBarrier_Full,
   Image | L2Cache)`, `frame_done` release). Store the frame's view-projection and near/far with the
   slot. The reduction needs one tiny shader added to the offline DKSH build; a fallback for the
   prototype is to copy the game's existing 640×360 depth reduction (`surfaces.cpp` 1714) and reduce
   it on a spare core (the core 0/2 pair has ~60 % of a core free, [grass-batching-alternatives.md](grass-batching-alternatives.md) O9).
4. **Conservative test (pure function, unit-tested).** A new header (`gfx/cull_sphere.h` or similar)
   with a plain function `bool sphere_occluded(const HizView&, const Sphere&, const VP& prev, const
   VP& cur)`:
   - transform the sphere into view space with the **previous** frame's view-projection (that is
     the camera the Hi-Z matches) and with the current one; take the union of the two screen
     rects (covers camera motion this frame — no separate motion constant);
   - if the sphere touches or crosses the near plane, or any corner of the rect is off-screen or
     outside the recorded Hi-Z, return false;
   - screen rect → pixel rect in the Hi-Z's resolution (scaled by the depth surface's internal
     resolution, as `depth_peek::pixel` does) → pick the mip whose texel covers the whole rect →
     compare the sphere's nearest linear depth (`centerZ - radius`) against the **maximum** linear
     depth over the covered texels minus a **2-texel margin**; occluded only if strictly behind.
   - Pad the sphere by ~1 % + 1 unit before the test (animated actors and quantization).
5. **Skip.** If occluded, return before any state setup/resource pack/command: the whole ~3.9 µs is
   saved and the previous bound state is untouched, so the next draw's same-state continuation is
   unaffected (`note_alu_draw`/`alu_continue` state stays valid).
6. **Gate the skip only to what is provably safe at first:** main 1280×720 target only (identify via
   `main_depth()`/surface pool check), color write on, depth test on with less/equal, depth write on,
   blending disabled, stencil inactive, primitive triangles (list/strip), no capture/feedback/pass
   switch, not the GamePad view, not the shadow pass. Everything else falls through unchanged.

**Same-picture proof and checks:** the pure test header gets a unit test (`runtime/tools/`,
`ctest -R cull`) covering: sphere fully behind / straddling / in front of a wall, near-plane cross,
off-screen, the union of two camera matrices, mip selection conservatism, and the margin. On the
console/Eden: deterministic frame dumps (same save-state slot, fixed seed) with `WWHD_OCCLUSION=0`
and `=1` must be **byte-identical** over a scripted walk; `WWHD_T60_PAGEHASH` clean; save-state
reload works; the sun depth peek keeps the same answers (the skipped draws are behind existing
depth, so the depth bytes are unchanged). The log gets `[dk] occlusion: %u candidates, %u culled,
%.1f us` in the 5 s stats.

**Expected result:** 2–4.5 ms/frame off the render thread in dense island views (if 20–40 % of the
~2,700–3,000 main-pass draws are occluded), plus the GPU work of the skipped draws in the GPU-bound
views. No gain in the sea views (main-thread bound); the cost there is one table lookup per draw
(only main-pass draws whose VS block address matches a recorded cull-matrix entry are ever tested).

### 8.3 Phase 2 — tighter shadow caster cull (small, same picture)

Enable a **cull-only** tight volume for shadow cascades 1/2 without touching the shadow map's
projection or the mask (so texel density and the picture are unchanged):

- Compute the cascade slice's light-space footprint (the removed `shadow_fit_tight_side`
  function, margin 1.06; see the historical derivation in
  [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md)) for the
  Default path too.
- Apply the tighter bounds only where the cull job (`hook_027C93A8`) and the cull path read the
  workspace bounds/projection (`ShadowContext+0x10C` / `mWorkspace.mDiameter` in `hook_027C8270`),
  leaving the painter's map and the mask's lookup exactly the game's. Verify with frame dumps
  identical on/off across a camera sweep; a caster missed by the tight bounds is a visible hole, so
  the margin is deliberately conservative and the census counts dropped casters per cascade.
- Expected: fewer shadow draws in cascades 1/2 (they are ~66 % of all draws, so every 5 % cut is
  ~200 draws/frame); effort small.

### 8.4 Phase 3 — instanced shadow draws (moderate; the big draw-count lever, picture-identical)

This is not culling but it is the largest same-picture win available for the render thread: the
shadow casters' draw runs differ only in one per-model matrix written to the **uniform registers**
([optimizations-2026-12.md](optimizations-2026-12.md) §5, "What is left"). Add a vertex-shader
variant that reads the matrix from a per-instance array (`gl_InstanceIndex`) and feed it from a
gathered per-instance block, turning ~4,000 shadow draws into a few hundred. It reuses the
same-state-run/`draw_batch` hold and the per-piece block gathering that the Vulkan grass batch
already implements (`docs/deko-draw-runs-plan.md`), so it is a moderate extension of existing
machinery. The new shader goes into the offline DKSH cache (built on a computer, never in play) and
must pass the frame-dump identity check against the non-instanced path. Ship as a default only with
the A/B.

### 8.5 Phase 4 (optional) — GPU compute Hi-Z + indirect draws

Only if the census shows GPU-bound views with significant occlusion after zcull: move the Phase 1
test into a compute shader against the Hi-Z texture and issue occluded draws with
`dkCmdBufDrawIndexedIndirect` with `indexCount = 0` (args in a GPU buffer). Same picture, no CPU
readback; render-thread CPU stays unchanged (state is still bound per draw), so it only buys GPU
time. See §5.

### 8.6 Why this keeps the picture identical

| Mechanism | Picture effect | Logic effect | Why it is safe |
|---|---|---|---|
| Phase 1 Hi-Z skip | None when conservative: the sphere's nearest point is strictly behind the max depth of all covered Hi-Z texels by ≥ 2 texels, so no fragment the draw would have written can pass the depth test; shadows/peek are depth-based and unchanged | None: game thread records only, actor draw decisions untouched | Union of previous+current projection, padded sphere, near-plane/off-screen rejection; only plain depth-tested opaque draws |
| Phase 2 tight caster cull | None: the mask samples only inside the slice footprint (+ 6 % margin); casters outside it contribute no sampled texel | None: shadow lists are render-only | Pure bounds change; frame-dump A/B |
| Phase 3 instanced shadows | None: identical vertices, matrices and shader math; same draw order | None | Frame-dump A/B against the per-piece path |

### 8.7 Acceptance for each phase

1. `ctest -R cull` (pure test header) green; build with the pinned toolchain, last line
   `built build\switch-dk\wwhd.nro`.
2. Off vs on on the same save state and scripted walk (Vulkan/desktop and console/Eden):
   deterministic frame dumps byte-identical (the port's usual check, e.g. the 60 fps bit-identity
   test); `[dk] clocks` line read; `tools/switch/perf_test.py compare-to main` A/B (ABBA, 4 boots,
   tell the user before the console restarts).
3. Report `render thread busy`, fps, `us per draw`, `[dk] GPU passes`, and the occlusion counter;
   keep the phase only with a console win and no artifact in the sweep. Test switches go in the
   Dev tab (behind "Show developer options"), not the player's settings, per AGENTS.md.

---

## Appendix: file/address map

| Item | Address / location |
|---|---|
| Actor cull (already hooked) | `025D6CE8`, `025D6B70`; `test_aids.cpp` 776–820, `interp.cpp` 1144–1280; `f_op_actor_mng_2.cpp` 365–500 |
| Actor cull fields | `cullType` +0x2DB, `cullMtx` +0x348, box +0x34C / +0x358, `cullSizeFar` +0x364 (`f_op_actor.h` 126–146) |
| Shared frustum setup | `mDoLib_clipper::setup` `024F8068` ([decomp-notes.md](decomp-notes.md) 844–852) |
| agl item cull | `027CC288`, `027CEA18`, `027CC78C` (`agl/DrawPreparation.cpp`, `agl/DrawBasicRendering.cpp`) |
| Shadow cull job / draw cascade | `027C93A8` (`interp.cpp` 1123), `02737D54` (`hd_layer_shadow.cpp` 740–803), list `027F1088` |
| Shadow crop snap | `027C8270` (`interp_fx.cpp`); crop hold/Dev row removed (`shadow-system.md`) |
| Depth peek copy ring (template for Hi-Z readback) | `gfx/deko/depth_peek_dk.cpp` |
| Main depth surface detection | `depth_peek_dk.cpp` `main_depth()` (1280×720, newest `gpuWritten`) |
| Draw command opcodes | `gx2/gx2_cmd.h` (`OP_DRAW`, `OP_DRAW_INDEXED`, `OP_PACKET_DRAW`) |
| Draw path / continuation | `gfx/deko/draw.cpp` (~3.9 µs/draw, `note_alu_draw`, `alu_continue`) |
| deko3d indirect/compute/counters | `runtime/third_party/deko3d/include/deko3d.h` (`dkCmdBufDrawIndexedIndirect`, `dkCmdBufDispatchCompute`, `DkCounter_SamplesPassed`) |
| Perf harness | `tools/switch/perf_test.py`, [perf-test.md](perf-test.md) |
