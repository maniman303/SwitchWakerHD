# O1: same-state replay in the deko3d draw path

Design and review for the option selected in
[grass-batching-alternatives.md](grass-batching-alternatives.md): accept the runs gx2 already holds,
draw piece 0 normally, then re-draw the remaining pieces with only their changed uniform blocks and
support block. No shader variant, no DKSH compile, no GLSL retention.

This document is **pseudo-code and review, not a patch**. Line numbers are from commit `0750ad06`
("Plans for grass batching") and will move. Every claim about the current code is checked in
section 13.

What was actually built, the console A/Bs, and the review against the game's source (including the
mistakes in this plan) are in [grass-batching-o1-draw-time.md](grass-batching-o1-draw-time.md).

## 0. Reading guide

Sections 1-3 are the idea and the hookup. Sections 4-11 are the implementation, one topic each.
Sections 12-16 are the review: validation against the current code, the whole-solution invariants,
measurement, risks, and the file-by-file change list. Section 17 is the complete pseudo-code skeleton.

The implementation is deliberately split so each step is independently testable:

1. hook + decline (no picture change, measures the candidate count and the hold overhead);
2. accept + draw-only replay (works for runs whose shader reads none of the changed blocks);
3. block scratch and per-piece UBO binds (the main path);
4. support/ufBlock patch (needed only when a changed block is remapped into `ufBlock`);
5. counters, Dev tab, logging.

Steps 1-3 are the useful O1. Step 4 is conditional on the measurement in section 10.

## 1. The idea in one page

gx2's `draw_runs` already proves a strong fact about a held run: between two pieces **nothing changed
except the address words of the 16 vertex-shader uniform blocks** (`draw_runs.h`, `write_breaks`).
Everything else the draw path resolves is therefore the same: fetch shader, vertex shader, pixel
shader, textures, samplers, render targets, fixed state, viewport, scissor, index buffer, vertex
buffers, primitive, count, base vertex, and the instance count (1).

O1 uses that fact:

```text
piece 0: the existing draw_impl(), with instances = 1
piece k: bind the changed vertex uniform blocks at their existing slots
         patch the support block's remapped entries if the changed block feeds it
         record the same draw command with instances = 1
```

The saved work per piece is the shader lookup, the texture lookups, target/fixed-state checks, index
conversion, vertex-layout resolution and - when the support block does not vary - the support pack.
The remaining work is a `memcpy` of a 48-96 byte block, one `dkCmdBufBindUniformBuffers`, an optional
support push, and the draw command.

The estimated saving from the measured 4.3-4.4 us draw is **2.8-3.8 us per piece**, about
**3.5-4.8 ms a frame** at the measured ~1 276 held pieces
([grass-batching-alternatives.md](grass-batching-alternatives.md), section 1).

## 2. The contract from gx2

### 2.1 What gx2 holds

`gx2/draw_runs.h`:

- a candidate is a plain draw with `instances == 1` and 4 or 6 arguments;
- the next draw joins if the op and all arguments are byte-identical
  (`held_join_or_flush`, `memcmp`);
- a register write that changes anything except a vertex-block address word
  (`SQ_VTX_UNIFORM_BLOCK_START + i*7`) flushes the run (`write_breaks`);
- `Batch::count` is the pieces, `Batch::blocks` is a bitmask of the 16 blocks whose address differs,
  and `Batch::addrs[k][i]` is piece k's address for block i;
- at most `draw_batch::kMaxPieces == 1024` pieces.

### 2.2 What the renderer receives

`held_flush`:

```cpp
set_vs_block_addrs(b.addrs[0]);          // the register file holds piece 0
draw_batch::consumed() = false;
draw_batch::current() = &b;
a[instSlot] = b.count;                  // the draw is offered with instances = count
exec_draw(g_held.op, a, g_held.n);      // -> draw() -> draw_impl()
draw_batch::current() = nullptr;
done = draw_batch::consumed();
```

So `draw_impl` sees `instances == count`, `draw_batch::current() == &b`, and the register file at
piece 0's block addresses. If the renderer leaves `consumed()` false, `held_flush` draws every piece
through `exec_draw` with `set_vs_block_addrs(b.addrs[k])`, i.e. the full existing path.

### 2.3 The decline/consume invariant

The contract is binary:

- **decline**: draw nothing in this call, leave `consumed()` false; gx2 replays every piece;
- **accept**: draw every piece, set `consumed()` true; gx2 draws nothing more.

There is no "draw some pieces and decline". O1 must therefore:

1. decide and preflight **before the first draw command**;
2. after piece 0 is recorded, have no remaining failure path.

The plan's finding 7 says the same; O1 makes it stricter because it records piece 0 before the loop.

### 2.4 What the run does not guarantee

The run proves *register* equality, not *guest memory* equality. A block whose address is unchanged
but whose bytes the game rewrote between pieces is not detected. For the grass this is safe (each
clump has its own block address). O1 inherits the same assumption as the current path and the Vulkan
batch; it is listed in section 15.

## 3. Hookup: switches, registration, Dev tab

### 3.1 The current gap: `batch_on()` is Vulkan-only and cached

At HEAD:

```cpp
// gx2/draw_runs.h
inline bool batch_on() {
    static const bool on = [] {
        const bool v = render::vulkan() && draw_batch::switch_on("WWHD_VK_BATCH_RUNS");
        ...
    }();
    return on;
}
inline bool any_on() { static const bool on = batch_on() || index_on(); return on; }
```

Two problems for deko3d:

- `render::vulkan()` is false, so `on` is false before the deko renderer can register anything;
- the answer is cached at the **first command**, before `draw_frame_start()`/the first draw.

O1 changes this to evaluate the renderer side per call:

```cpp
inline bool batch_on() {
    static const bool enabled = [] {
        const bool v = draw_batch::switch_on("WWHD_VK_BATCH_RUNS");
        LOG("[gx2] same-state draw runs switch %s (WWHD_VK_BATCH_RUNS)", v ? "on" : "off");
        return v;
    }();
    static const bool vulkan = render::vulkan();   // stable for the session
    return enabled && (vulkan || draw_batch::runs_requested().load(std::memory_order_relaxed));
}
inline bool any_on() { return batch_on() || index_on(); }
```

`runs_requested()` is a new flag a non-Vulkan renderer sets (section 3.3). The `[gx2]` line now
reports the **switch**, not the renderer; the deko side logs its hook separately. Do not read the
first `[gx2]` line as "runs active": it is printed before the renderer installs the hook.

### 3.2 The decomp-fast default would turn the Switch off

`draw_batch::switch_on()` currently does:

```cpp
#if defined(WWHD_DECOMP_FAST)
    return false;
#else
    return true;
#endif
```

The Switch target defines `WWHD_DECOMP_FAST` (`cmake/Decomp.cmake`), and the comment assumes the
decomp-fast build's draws are native packets. **On Switch they are not**: `WWHD_NATIVE_DRAW` is
forced off for `WWHD_SWITCH` (`Decomp.cmake` 225-229), so the draws are translated and the runs are
relevant. Without a change, `batch_on()` stays false even after the deko hook.

Fix in `draw_batch.h`:

```cpp
#if defined(WWHD_DECOMP_FAST) && !defined(WWHD_HAS_DEKO3D)
    return false;   // the Vulkan decomp-fast build's native packets: no translated draws to join
#else
    return true;
#endif
```

`WWHD_HAS_DEKO3D` is defined for the Switch `wwhd` target (`cmake/SwitchPort.cmake` line 137), and
only there. On the desktop Vulkan decomp-fast build it stays undefined and the old default holds.

Alternative: bypass `switch_on` in `draw_runs.h`. The macro guard is cleaner because it keeps the
documented reason next to the default.

### 3.3 `runs_requested`

Add to `gfx/draw_batch.h`:

```cpp
#include <atomic>
// A renderer that has no run support built in (deko3d) asks for same-state runs explicitly.
// Atomic: the render thread installs/toggles it; the game thread's command processor reads it.
extern std::atomic<bool> t_runsRequested;
inline std::atomic<bool>& runs_requested() { return t_runsRequested; }
```

Define in `gx2_core.cpp` inside `namespace draw_batch`:

```cpp
std::atomic<bool> t_runsRequested{false};
```

Why atomic rather than the plan's plain bool: the Dev tab can turn the runs on/off while the game
runs, and the write is on the render thread while `batch_on()` is read on the game thread. A plain
bool would be a data race; an atomic load per command is cheap (the run logic already does far more
work per command).

### 3.4 `gfx/deko/batch_dk.{h,cpp}`

New files (the deko sources are globbed by `cmake/SwitchPort.cmake` line 82, so no CMake edit):

```cpp
// batch_dk.h
namespace deko_batch {
bool runs_on();                 // the Dev tab / WWHD_DK_RUNS switch
bool replay_on();               // the Dev tab / WWHD_DK_REPLAY switch
void set_runs(bool on);
void set_replay(bool on);
bool can_hold(const uint32_t* regs);
void install();                 // idempotent: can_hold() once, runs_requested from runs_on()
}
```

```cpp
// batch_dk.cpp
#include "Cafe/HW/Latte/ISA/RegDefines.h"   // Latte::REGADDR::VGT_GS_MODE
namespace {
std::atomic<bool> g_runs{env_on("WWHD_DK_RUNS", false)};
std::atomic<bool> g_replay{env_on("WWHD_DK_REPLAY", true)};
bool g_installed = false;
}
bool runs_on() { return g_runs.load(std::memory_order_relaxed); }
bool replay_on() { return g_replay.load(std::memory_order_relaxed); }
void set_runs(bool on) {
    g_runs.store(on, std::memory_order_relaxed);
    draw_batch::runs_requested().store(on, std::memory_order_relaxed);
}
void set_replay(bool on) { g_replay.store(on, std::memory_order_relaxed); }

bool can_hold(const uint32_t* regs) {
    // (same condition the Vulkan hook uses: no geometry shader; the renderer's accept has more)
    return runs_on() && regs[Latte::REGADDR::VGT_GS_MODE] == 0;
}

void install() {
    if (!g_installed) {
        g_installed = true;
        draw_batch::can_hold() = &can_hold;     // once, before any held run (renderer init/first frame)
        LOG("[dk] same-state draw runs hook installed (WWHD_DK_RUNS=1 turns it on)");
    }
    draw_batch::runs_requested().store(runs_on(), std::memory_order_relaxed);
}
```

`install()` is called **once from the renderer's init** (`backend.cpp`, the end of `init()`, before
the game starts recording) and again from `draw_frame_start()` (`draw.cpp` line 1087, called by
`backend.cpp` line 1235) to refresh the atomic for the Dev tab. The `g_installed` guard means the
`can_hold` pointer is written before any game command, not from the render thread while the game
thread may already be recording. The first frame's atomic refresh is only for live toggles.

With the init call, the first display lists already see the initial switch. If the renderer init is
not available on some host build, the `draw_frame_start` call is enough for correctness (a null
`can_hold` means no run is held until the pointer is set; the first frame simply draws normally).
Putting it at init removes the one-time cross-thread pointer write.

`can_hold` is also called on the game thread; it reads only the atomic and the register array.
It does **not** check trace/capture, textures, or the support block: those are renderer-side and
belong in the accept predicate (section 4).

### 3.5 Why not a plain bool like the plan's Step 0

The plan's Step 0 used a plain `t_runsRequested` set from the first draw. That is enough for a
start-time switch, but the Dev tab's A/B (and the debug server) toggle at run time. The atomic costs
one relaxed load per candidate decision and removes the cross-thread write/read race. The
`can_hold` pointer is still set once; `can_hold` itself reads the atomic, so the pointer never
changes.

### 3.6 Dev tab and debug server

`gfx/switch_renderer.h`, `enum DrawOpt`, add:

```cpp
kOptDrawRuns,     // same-state draw runs: hold pieces between draws (WWHD_DK_RUNS)
kOptDrawReplay,   // replay held runs in the renderer (WWHD_DK_REPLAY)
```

`gfx/deko/backend.cpp`:

- `draw_opt(which)`: `kOptDrawRuns -> deko_batch::runs_on()`, `kOptDrawReplay -> deko_batch::replay_on()`;
- `set_draw_opt(which, on)`: `deko_batch::set_runs/set_replay`;
- the `names[]` array gets two entries and the `static_assert` is updated.

`platform/overlay_switch.cpp` (lines 499-530):

- names: "Same-state draw runs", "Replay held runs";
- help:
  - "Holds consecutive draws that differ only in their vertex-shader matrix block (the grass) and
    draws them again with only that block changed.";
  - "Draws a held run piece by piece with its own block. Off: the old full path for every piece
    (the A/B's middle window).";
- `static_assert(sizeof names / sizeof names[0] == gfxsw::kDrawOpts)`.

`platform/debug_switch.cpp` (after `asynccopy`):

```cpp
debugsrv::Reply drawruns(const debugsrv::Args& a) { return draw_opt_reply("drawruns", gfxsw::kOptDrawRuns, a); }
debugsrv::Reply drawreplay(const debugsrv::Args& a) { return draw_opt_reply("drawreplay", gfxsw::kOptDrawReplay, a); }
```

The A/B sequence is: baseline (runs off), hold-only (runs on, replay off), O1 (runs on, replay on),
baseline. The log marks each change with its frame (`set_draw_opt` already does).

Release policy: following `AGENTS.md`, the feature ships **off** (`WWHD_DK_RUNS` unset/false) and
the options live in the Dev tab, not in a saved player setting, until the console A/B pays. The
toggles are not saved.

## 4. The accept predicate

### 4.1 Where it runs

The decision is split in two, so a refusal happens as early as possible:

- **Cheap declines at the top** (before the shader lookup, target trace and target preparation):
  `!runs_on()`, `!replay_on()`, `g_traceFrame`, `g_captureDraws`, `g_capture`, a geometry shader.
  The trace/capture check must be here, not later: the target trace block at `draw_impl` line 1589
  notes a draw before the shader-ready point, and a later decline would leave an extra trace entry
  for the batch attempt. A target trace is known only at line 1590 (`targetTraced`), so add one more
  early return there, before `target_trace().note_quiet`.
- **Shader-dependent declines after `vs` is ready** (after line 1661, before the index conversion,
  target preparation and draw): AO programs, zero block addresses, support mode, scratch cap/full.
  At that point `vs.uboSlot`, `vs.uboBytes`, `vs.dec` and `vs.uniforms` are known; the index list,
  texture uploads and clears have not happened.

The `Batch` pointer is captured at the very top (before any call that could change it):

```cpp
const draw_batch::Batch* const run = draw_batch::current();
```

`draw_impl` already writes to the register file (`((uint32_t*)r)[VGT_PRIMITIVE_TYPE] = prim` at line
1428); that is a register write the fallback path also makes, so a decline after it is harmless.

### 4.2 What O1 can accept

- **instance-rate vertex attributes**: yes. O1 draws each piece with `instances = 1`, so an
  instance-rate attribute reads instance 0 exactly as the original piece did. This is the main
  difference from O0, which must refuse them.
- **streamout**: yes, for the same reason: each piece writes its own streamout with instance 0.
- **a pixel shader reading `gl_PrimitiveID`**: yes; each piece is its own draw, so primitive IDs
  restart at 0 as before.
- **a support block that varies**: yes, if `WWHD_DK_UF_CACHE == 2` (section 10). The replay calls
  `pack_uniforms_cached` with the piece's addresses, which is the same code the full path uses.
- **a block the shader does not read**: yes, and cheaply: the piece is drawn with piece 0's state;
  the unread block cannot change the picture. If no changed block is read, the replay is a
  draw-only loop.

### 4.3 What O1 must decline

| Condition | Why | Where checked |
|---|---|---|
| `g_traceFrame`, `g_captureDraws`, `g_capture`, `targetTraced` | the per-draw trace and frame capture expect one entry per draw; the target trace notes a draw before the shader-ready point | top of `draw_impl`, and `targetTraced` before `note_quiet` |
| geometry shader (`VGT_GS_MODE != 0`) | gx2's `can_hold` refuses it; the deko path may not support it | `can_hold` and a defensive accept check |
| `is_occlusion(r, true) \|\| is_occlusion(r, false)` | the AO path patches the support block in place (`aoNoise`) | accept |
| a zero address for a read, changed block | O1's scratch layout and the "no failure after piece 0" rule; the plan's O0 refuses it too. The grass blocks are non-zero | accept |
| `supportMask != 0 && g_ufMode != 2` | modes 0/1 allocate a support slice per draw; the replay would need a per-piece allocation and could fail mid-run | accept (section 10) |
| `scratchBytes > kReplayScratchMax` | keeps a pathological run from eating the 32 MiB stream | accept |
| `stream_alloc(scratchBytes)` fails | cannot preflight; decline before drawing | accept |
| `!vs->dec` / no uniforms / no `uboSlot` data | the plan cannot compute the blocks | accept |
| `run->count > draw_batch::kMaxPieces` | impossible (`Batch` is capped); defensive | accept |

`is_occlusion` is a deko-specific program hash check (`draw.cpp` line 397). It is used for the AO
fix at lines 2046-2057. Today it is the only in-place support change in the deko path; if the deko
renderer grows a sun-shadow/depth-downsample in-place uniform like Vulkan's program kinds, add it
here.

### 4.4 Pseudo-code

```cpp
// draw.cpp: at the top, before the target trace block
const draw_batch::Batch* const run = draw_batch::current();
if (run && (!deko_batch::runs_on() || !deko_batch::replay_on() ||
            g_traceFrame || g_captureDraws || g_capture ||
            r[Latte::REGADDR::VGT_GS_MODE]))
    return;                     // cheap decline: nothing recorded

// ... shader lookup; after targetTraced is computed, before note_quiet ...
if (run && targetTraced) return;

// ... shader readiness (line ~1661) ...

ReplayPlan plan;
if (run) {
    if (!plan_replay(r, *run, *vs, plan)) {
        return;                 // shader-dependent decline: nothing drawn
    }
    instances = 1;              // the pieces' own draws each had one instance
}
```

`plan_replay` (section 5) logs the decline reason into the deko stats. It is the only place that
decides; after it returns true, the rest of `draw_impl` may not change its mind.

## 5. The run plan: blocks, sizes, scratch

### 5.1 Which blocks matter

`Batch::blocks` is every block whose **address** differs, including blocks the shader never reads.
Only blocks the vertex shader actually reads can affect the draw:

```cpp
changed   = run.blocks;
boundMask = changed & { i : vs.uboSlot[i] >= 0 };       // bound as a UBO
supportMask = changed & { i : a remapped group of i exists and vs.uniforms.offset_remapped >= 0
                             and vs.bindings.ufBlockSlot >= 0 };
readMask  = boundMask | supportMask;
```

The remapped-group test is the Vulkan `batch_accept` test:

```cpp
for (const auto& g : vs.dec->list_remappedUniformEntries_bufferGroups) {
    const uint32_t i = g.kcacheBankIdOffset / 4 / 7;
    if (i < 16 && (changed >> i & 1)) supportMask |= 1u << i;
}
```

If `readMask == 0`, the pieces draw identically; the replay is a draw-only loop and needs no
scratch.

### 5.2 Sizes and bounds (exactly `prepare_stage`)

For every `i` in `boundMask` (and for the zero/size check of `supportMask`):

```cpp
size_i  = min(r[blockStart + i*7 + 1] + 1, 0x10000);
want_i  = vs.uboBytes[i] ? min(vs.uboBytes[i], size_i) : size_i;
bound_i = min((want_i + 255) & ~255u, 0x10000);       // deko3d constant buffer rounding
copy_i  = min(size_i, bound_i);
```

These are the same four lines as `prepare_stage` (`draw.cpp` 444-446). The run guarantees the size
word did not change between pieces (`write_breaks` only ignores the address word), so `size_i`,
`bound_i` and `copy_i` are valid for every piece.

### 5.3 Scratch layout

One `stream_alloc` for the whole run, not one per piece:

```text
scratchBytes = run.count * sum_{i in boundMask} bound_i
offset_i     = cumulative offset of block i's array (run.count * bound_i)
piece k block i: scratch.gpu + offset_i + k*bound_i, size bound_i
```

For the grass (`bound_i` 48 or 96 bytes, ~57 pieces), a run is 2.7-5.5 KiB. The measured census
(~1 276 pieces) is ~60-120 KiB a frame. The cap `kReplayScratchMax` should be generous but small
enough not to starve the stream; 1 MiB covers 16 blocks x 1024 pieces at 64 bytes and declines
pathological 64 KiB blocks.

Why one allocation: it is the only operation that can fail, so it is the preflight. Per-piece
`stream_guest`/`stream_upload` could fail after piece 0 and break the invariant.

Placement: the pseudo-code allocates in `plan_replay`, before `prepare_stage`/`index_list`. That is
the strongest preflight but reserves stream memory before piece 0's own allocations. A refinement is
to compute the plan early and allocate the scratch **after `prepare_stage` and before the draw
command**: still before the first draw (the decline contract holds), and it cannot starve piece 0.
Keep the first version simple; move it only if the stream-full counters move.

Alignment: `DK_UNIFORM_BUF_ALIGNMENT` is `0x100` (`deko3d.h` line 148). `bound_i` is a multiple of
256, and the offsets are sums of 256-byte multiples, so every `DkBufExtents` address and size meets
`dkCmdBufBindUniformBuffers`/`dkCmdBufPushConstants` requirements. `DkBufExtents.size` is `uint32_t`;
`bound_i <= 0x10000` (`DK_UNIFORM_BUF_MAX_SIZE`).

### 5.4 Zero blocks, unread blocks, and the cap

- A zero address for a block in `readMask`: decline. The plan's O0 refuses zero; O1 follows for the
  same reason: `prepare_stage` would bind the shared `zero_block()` (`draw.cpp` 370-379), and a
  per-piece zero-volume draw is a malformed draw that is better left to the full path.
- A changed block outside `readMask`: ignore; no scratch, no bind.
- `scratchBytes > kReplayScratchMax`: decline (log `scratch cap`).
- `scratchBytes == 0`: `drawOnly = true`; no allocation.

### 5.5 Pseudo-code

```cpp
struct ReplayPlan {
    const draw_batch::Batch* run = nullptr;
    uint32_t count = 0;
    uint32_t boundMask = 0, supportMask = 0;
    struct Block { uint8_t index; uint8_t slot; uint32_t size, bound, copy, offset; };
    Block blocks[16]; uint32_t blockCount = 0;
    uint32_t scratchBytes = 0;
    gfxdk::StreamAlloc scratch;
    bool drawOnly = false;
};

bool plan_replay(const uint32_t* r, const draw_batch::Batch& run, Shader& vs, ReplayPlan& p) {
    if (!deko_batch::runs_on() || !deko_batch::replay_on()) return decline(kRunsOff);
    if (g_traceFrame || g_captureDraws || g_capture) return decline(kTrace);
    if (r[Latte::REGADDR::VGT_GS_MODE]) return decline(kGeometry);
    if (is_occlusion(r, true) || is_occlusion(r, false)) return decline(kAo);
    if (!vs.dec) return decline(kNoShader);

    p.run = &run; p.count = run.count;
    uint32_t changed = run.blocks;
    uint32_t readMask = 0;
    for (i = 0; i < 16; ++i) {
        if (!(changed >> i & 1)) continue;
        if (vs.uboSlot[i] >= 0) { p.boundMask |= 1u << i; readMask |= 1u << i; }
        if (has_remapped_group(vs, i)) { p.supportMask |= 1u << i; readMask |= 1u << i; }
    }
    if (!readMask) { p.drawOnly = true; return true; }

    // zero addresses: refuse before drawing
    for (i in readMask) for (k = 0; k < run.count; ++k)
        if (!run.addrs[k][i]) return decline(kZeroBlock);

    if (p.supportMask && g_ufMode != 2) return decline(kSupportMode);

    // sizes and scratch layout
    uint32_t total = 0;
    for (i in p.boundMask) {
        Block& b = p.blocks[p.blockCount++];
        b.index = i; b.slot = vs.uboSlot[i];
        b.size = min(r[blockStart + i*7 + 1] + 1, 0x10000);
        b.bound = min((want(vs, i, b.size) + 255) & ~255u, 0x10000);
        b.copy = min(b.size, b.bound);
        b.offset = total;
        total += run.count * b.bound;
    }
    if (total > kReplayScratchMax) return decline(kScratchCap);
    if (total) {
        p.scratch = stream_alloc(total, DK_UNIFORM_BUF_ALIGNMENT);
        if (!p.scratch) return decline(kScratchFull);
        p.scratchBytes = total;
    }
    return true;
}
```

`decline(reason)` increments a counter and returns false; the caller returns before the draw.

## 6. Piece 0: the normal draw

### 6.1 `instances = 1`

After the plan is accepted, set `instances = 1`. This must happen **before** the vertex-stream copy
and the draw command, because `instances` drives the instance-rate group sizes
(`draw.cpp` 2448-2452) and the draw itself (2554-2556). The register file already holds piece 0's
block addresses, set by `held_flush`.

The rest of `draw_impl` is unchanged: shader lookup, `prepare_stage` (piece 0's blocks and support),
textures, targets, fixed state, vertex streams, state binds, and the draw command.

### 6.2 What piece 0 establishes for the loop

- `stages[kVertexStage]` / `stages[kPixelStage]`: piece 0's `StageBindings`, including the bound
  UBOs and textures (`draw.cpp` 1986-2066);
- `gs.ubo`, `gs.uboKnown`: the bound UBOs (`bind_stage`, 636-650);
- `gs.indexAddr`, `gs.indexFormat`, `gs.restart`, `gs.vtx`: the index/vertex state;
- `gs.vs`, `gs.ps`: the bound shaders;
- `indices`: the converted index list (count/format/address), shared by all pieces;
- `mode`, `indexed`, `baseVertex`, `trim`, `count`: the draw arguments.

None of these are re-derived in the loop. The loop only changes the per-piece uniform data.

### 6.3 Where the first draw's counters go

The existing tail (2560-2620) marks/tallies the target once, increments `R.drawCount`, and traces.
O1 needs the draw count per piece (section 11), so the tail's `R.drawCount++` becomes conditional:

```cpp
// at the very end, where R.drawCount++ was:
if (!run) note_draw_recorded();     // normal draw: one GPU draw
// a held run: piece 0 and the loop pieces call note_draw_recorded() themselves
```

`mark_gpu_written`, `tally`, `g_frameDraws++` and the trace/capture block stay once for the run.
`mark_gpu_written` bumps a surface's write counter, not a draw count; one bump is enough for the
texture caches. `tally`/`frameDraws` are statistics; the doc can add `run->count - 1` to the target's
`frameDraws` if the stats are wanted.

## 7. The replay loop

### 7.1 Per-piece block upload and bind

For each `k = 1 .. run.count-1` and each `Block b`:

```cpp
const uint32_t addr = run.addrs[k][b.index];
uint8_t* const base = static_cast<uint8_t*>(p.scratch.cpu);
uint8_t* dst = base + b.offset + k*b.bound;
const uint8_t* src = gx2::submitted_uniform_block(addr, b.size);
if (!src) src = static_cast<const uint8_t*>(mem::ptr(addr));
memcpy(dst, src, b.copy);
memset(dst + b.copy, 0, b.bound - b.copy);
DkBufExtents ext = {p.scratch.gpu + b.offset + k*b.bound, b.bound};
dkCmdBufBindUniformBuffers(R.cmd, DkStage_Vertex, b.slot, &ext, 1);
gs.ubo[kVertexStage][b.slot] = ext;
gs.uboKnown[kVertexStage] |= 1u << b.slot;
```

Why this is the same data the full path would bind:

- `prepare_stage` reads `submitted_uniform_block(addr, size)` first, else `stream_guest(addr, ...)`
  (which reads `mem::ptr(addr)`); lines 464-469. The code above does the same source selection.
- `copy = min(size, bound)` and zero-fill past the guest bytes, exactly as `stream_upload`'s
  `zeroTail`/`stream_guest`'s `zeroTail` do (lines 466-468).
- The `bound` size is rounded to 256, as deko3d requires (`DK_UNIFORM_BUF_ALIGNMENT`).

`gs.ubo`/`gs.uboKnown` must be updated because `bind_stage`/`bind_runs` compare against them; leaving
them at piece 0's extents would make the next draw's `bind_stage` skip a bind it needs.

### 7.2 Support block patch

Only if `p.supportMask != 0`. The support block is Cemu's loose/remapped UBO (`ufBlock`), packed by
`pack_uniforms_cached` (`shaders_dk.cpp` 1920-2091). The safe, exact O1 first version is to call the
same function per piece with the piece's addresses temporarily in the register file:

```cpp
uint32_t saved[16]; save_vs_addrs(r, saved);          // piece 0 (what gx2 set)
for (k = 1; ...) {
    ...
    if (p.supportMask) {
        set_vs_addrs(r, run.addrs[k]);                 // render thread, restored below
        StreamSlice u = pack_uniforms_cached(g_ufMode, /*vertex*/ true, vs, r,
                                             g_drawScale, g_drawScale,
                                             g_unitScale[kVertexStage], /*aoNoise*/ false);
        // mode 2: u is the shader's persistent block; the pushes updated it; no bind.
        // (mode 0/1 is refused by plan_replay when support varies)
        restore_vs_addrs(r, saved);
    }
    ...
}
restore_vs_addrs(r, saved);
```

Why this is exact:

- `pack_uniforms_cached` reads the block addresses from `regs[UniformCache::blockRegs[slot]]` and the
  block bytes through `submitted_uniform_block`/`ppc_ptr`, exactly as the full path
  (`shaders_dk.cpp` 1949-1998);
- it reads the same register constants, alpha ref, point size, viewport and texture scales; those are
  unchanged by the run;
- it compares its cached inputs, packs the changed values into `c.data`, and pushes only the changed
  16-byte granules with `dkCmdBufPushConstants` (mode 2, lines 2051-2091). The push is part of the
  command stream, so each piece's draw sees its own values;
- `aoNoise` is false because the AO program is refused.

Cost: `pack_uniforms_cached` walks the shader's uniform ops (~0.88 us a draw in the round-40
measurement). That is the main reason O1's support-varying case is slower than O0's support array.
The doc keeps a later optimization: a `patch_support_block` that copies only the remapped entries of
the changed block into `c.data`, marks those granules and pushes them (the same copy
`batch_support` does in Vulkan), avoiding the full op walk. Do that only if the measurement shows
the support pack matters.

### 7.3 The draw command

Same arguments as piece 0, except `instances = 1`:

```cpp
if (indexed) {
    dkCmdBufDrawIndexed(R.cmd, mode, indices.count, 1, 0,
                        int32_t(baseVertex) - int32_t(trim), 0);
} else {
    dkCmdBufDraw(R.cmd, mode, count, 1, baseVertex - trim, 0);
}
```

`firstInstance = 0`, so `gl_InstanceID` is 0 in every piece, exactly as the original draws. This is
why O1 does not need the O0 `gl_InstanceIndex`/R0 rewrite at all.

The index buffer, primitive restart, vertex buffers, shaders, textures, targets and fixed state are
the ones piece 0 bound. No rebind is needed. `gs.indexAddr`/`gs.indexFormat`/`gs.restart` stay as
piece 0 set them.

### 7.4 Counters and submit

Per piece (including piece 0, see section 11):

```cpp
note_draw_recorded();     // ++R.drawCount and the every-N-draw submit check
```

Per run:

```cpp
++g_res.replayRuns;
g_res.replayPieces += run.count;
g_res.replayBlocks += p.blockCount * run.count;
g_res.replayBytes += p.scratchBytes;
```

`R.counts.draws` stays one per renderer entry (`draw()` wrapper); the `[dk]` "executed" count uses
`R.drawCount`, so it stays approximately 7 200. Add a "draw entries" figure to the log to show the
reduction (section 11.3).

### 7.5 Pseudo-code

```cpp
void replay_pieces(const uint32_t* r, const draw_batch::Batch& run, const ReplayPlan& p, Shader& vs,
                   DkPrimitive mode, uint32_t count, bool indexed, const IndexList& indices,
                   uint32_t baseVertex, uint32_t trim) {
    uint32_t saved[16];
    save_vs_addrs(r, saved);                 // piece 0
    for (uint32_t k = 1; k < run.count; ++k) {
        for (uint32_t j = 0; j < p.blockCount; ++j) {
            const ReplayPlan::Block& b = p.blocks[j];
            ... upload/copy/bind at b.offset + k*b.bound ...
        }
        if (p.supportMask) {
            set_vs_addrs(r, run.addrs[k]);
            const StreamSlice u = pack_uniforms_cached(g_ufMode, true, vs, r, g_drawScale, g_drawScale,
                                                       g_unitScale[kVertexStage], false);
            restore_vs_addrs(r, saved);
            assert(u);  // piece 0's prepare_stage made this shader's frame copy
        }
        if (indexed) dkCmdBufDrawIndexed(...);
        else dkCmdBufDraw(...);
        note_draw_recorded();
    }
    restore_vs_addrs(r, saved);
    // preflight: there is no failure path after piece 0
}
```

The caller:

```cpp
if (indexed) { ... piece 0 draw ... } else { ... }
if (run) {
    note_draw_recorded();                    // piece 0
    replay_pieces(...);
    draw_batch::consumed() = true;
}
```

If `run->count == 1`, `replay_pieces` does nothing and `consumed` is set; the one piece was drawn.

## 8. State coherence

### 8.1 `gs.ubo` / `gs.uboKnown`

Updated after every per-piece bind (section 7.1). Without this, the next draw's `bind_stage` may
skip a needed bind because `gs.ubo[stage][slot]` still holds piece 0's address, which is not what the
command buffer has.

### 8.2 `stages[]`

`stages[kVertexStage].ubo[slot]` still holds piece 0's extents after the loop. The next `draw_impl`
calls `prepare_stage`, which resets `out.texMask = out.uboMask = 0` and refills every slot
(`draw.cpp` 435-477), so the stale entries are never read. Do **not** call `bind_stage` in the loop:
it would re-scan textures and use `stages[]`, which is not updated.

### 8.3 Marks and tallies

- `mark_gpu_written` and `tally` once, for piece 0. The target's `addrWrites` counter needs a change,
  not a count; the texture cache compares it for equality.
- `s->frameDraws` is a statistic; add `run.count - 1` if the surface's draw count should include the
  replayed pieces.
- `g_frameDraws` is only the trace/capture draw index (line 243); traces/captures are declined, so
  one increment for the run is enough.
- `R.perf.gamepadDrawNs` is a statistic; once (piece 0) is fine; the loop time is inside
  `R.perf.drawNs`.

### 8.4 Traces and captures

Declined in `plan_replay` before the draw. The fallback path (gx2 replay) traces each piece normally.
No per-piece trace code is added to O1.

### 8.5 Shader/state epochs

No `forget_state`, target bind, pass change, texture upload, or shader load happens inside the run.
`gs.epoch` cannot change between pieces because no other command runs. If a future draw thread hands
a run to another thread, this assumption must be revisited; today deko3d records on one thread.

## 9. Memory and streams

### 9.1 `stream_alloc` contract

`gfxdk::stream_alloc(size, alignment)` returns `StreamAlloc { cpu, gpu }`, one frame's stream memory
(`dk.h` 38-41, 57; `memory.cpp`). It is empty when the 32 MiB frame slice is full. The replay uses it
as a **preflight**: allocate the whole run's block scratch before the first draw command; if it
fails, decline and let gx2 use the full path. (The pseudo-code allocates in `plan_replay`, before
piece 0's own allocations; section 5.3 has the after-`prepare_stage` refinement.)

Writing to `scratch.cpu` is the same host-visible write `stream_upload` does; the GPU reads the bytes
after the frame's submit. No explicit flush is added; the port does not flush stream memory today.

### 9.2 Alignment and caps

- `DK_UNIFORM_BUF_ALIGNMENT = 0x100` (`deko3d.h` 148);
- `DK_UNIFORM_BUF_MAX_SIZE = 0x10000` (`deko3d.h`);
- `dkCmdBufPushConstants` debug checks: `uboAddr` 256-aligned, `uboSize` 256-aligned, `offset`/`size`
  4-aligned, `offset + size <= uboSize` (deko3d source `gpu_base.cpp`);
- `dkCmdBufBindUniformBuffers` takes a `DkBufExtents { DkGpuAddr addr; uint32_t size; }`
  (`deko3d.h`).

`bound_i` is 256-aligned and capped at 64 KiB; offsets are 256 multiples. The plan satisfies all of
these.

### 9.3 Command memory

Each replayed piece adds one UBO bind command and the draw command; the support case adds push
constant commands. The frame's command slice is 4 MiB (`dk.h` 30) and the current 7 200-draw frames do
not overflow it. A run of 57 pieces adds roughly the same number of commands the current path already
records (the draw commands are unchanged; the bind commands are new). The first console measurement
must check `0 frames over the 4 MiB command slice` (already logged by the port).

O0's instanced variant would reduce command bytes; O1 does not. This is a reason O0 remains phase 2.

### 9.4 Async vertex copies

`stream_guest_vertices` may copy vertex data on the copy thread (`dk.h` 115-125). The run reuses
piece 0's vertex slices; no new vertex copy is started. `stream_copies_finish()` is called before
`dkQueueSubmitCommands` (backend), so the copies are complete before the GPU reads them. Nothing in
O1 changes that.

## 10. `ufBlock` and mode 2

### 10.1 What `pack_uniforms_cached` does

`WWHD_DK_UF_CACHE` has three modes (`draw.cpp` 300-308):

- `0`: `pack_uniforms` into a new stream slice every draw;
- `1`: a copy per shader, a new slice only when a value changed;
- `2` (default): a copy per shader in one slice per frame; changed granules are pushed with
  `dkCmdBufPushConstants`, so the UBO address is stable and no rebind is needed.

Mode 2 is what makes O1's support patch cheap and safe: `pack_uniforms_cached` writes the piece's
values into `c.data` and pushes only the changed granules into the command stream. The next draw
reads its own pushed values; the UBO address does not change.

### 10.2 Temporary addresses

`pack_uniforms_cached` reads the guest block addresses from `regs[UniformCache::blockRegs[slot]]`
(`shaders_dk.cpp` 1953-1958) and the block bytes through `submitted_uniform_block`/`ppc_ptr`
(1964-1980). O1 temporarily writes the 16 vertex-block address words in the live register file:

```cpp
set_vs_addrs(r, run.addrs[k]);   // (uint32_t*)r, as draw_impl already does at line 1428
pack_uniforms_cached(...);
restore_vs_addrs(r, saved);
```

The renderer is the only writer of the register file at this point; deko3d has no draw threads. The
words are restored before the next piece and before `draw_impl` returns, so the fallback path and the
next draw see piece 0/gx2's values. This mirrors the Vulkan fallback's temporary address writes
(`gfx/vulkan/batch_draw_part2.h` 196-203), which are also undone before returning.

### 10.3 Modes 0/1

If the support block varies and `g_ufMode != 2`, decline. Modes 0/1 would allocate a slice per piece
(`stream_upload`), which can fail mid-run and violates the "no failure after piece 0" invariant. If a
later console run shows that mode 1 is materially faster for some scene, the support patch can be
extended with a preallocated per-piece support slice array, but that is a separate change.

If the support block does **not** vary (the likely grass case: the matrix is read as `uf_blockVS<i>`,
not remapped into `ufBlock`), no support call is made and the mode does not matter.

### 10.4 AO noise

`g_aoMode == 2 && sh->vertex && is_occlusion(r, true)` makes `pack_uniforms_cached` multiply the
first remapped constant's `.w` by 1.5 (`draw.cpp` 2046-2057; `shaders_dk.cpp` 1981-1988). O1 declines
the AO programs; if it ever accepts them, the `aoNoise` flag and the per-piece block must be handled
explicitly. The sun-shadow/depth-downsample in-place uniforms Vulkan refuses are not special-cased in
the deko path today; if the deko renderer grows one, add it to `plan_replay`.

### 10.5 Pseudo-code

```cpp
// in replay_pieces(), after the block binds:
if (p.supportMask) {
    set_vs_addrs(r, run.addrs[k]);
    const StreamSlice u = pack_uniforms_cached(g_ufMode, true, vs, r, g_drawScale, g_drawScale,
                                               g_unitScale[kVertexStage], false);
    restore_vs_addrs(r, saved);
    // mode 2: u.gpu is the shader's persistent block; the push updated it. Piece 0's
    // prepare_stage already made that block, so u is valid here; debug-assert(u).
    // mode 1/0: refused by plan_replay when support varies.
}
```

## 11. Draw count, stats, logging

### 11.1 `R.drawCount` vs `R.counts.draws`

Two counters exist:

- `R.counts.draws` (`draw()` wrapper, line 1331): renderer entries, one per `draw()` call;
- `R.drawCount` (`draw_impl` tail, line 2620): executed GPU draws, used by the stats, the submit
  cadence and `work_counter()` (texture eviction).

O1 must increment `R.drawCount` once per **piece**, because the GPU still executes one draw per
piece. `R.counts.draws` stays one per run entry. The `[dk] draws per frame` "executed" figure is
`R.drawCount`, so it stays ~7 200; the renderer entry count falls. Section 11.3 adds the entry count
to the log so the reduction is visible.

### 11.2 Submit cadence

The current submit check is in `draw()` after `draw_impl`:

```cpp
static uint64_t lastSubmit = 0;
if (submitDraws && R.drawCount - lastSubmit >= submitDraws) {
    lastSubmit = R.drawCount;
    submit_commands("draws");
}
```

With a run of 57 pieces inside one `draw_impl`, this check would only run after the whole run. Move
it to a helper and call it per piece:

```cpp
void note_draw_recorded() {
    ++R.drawCount;
    static uint64_t lastSubmit = 0;
    const uint32_t submitDraws = g_submitDraws.load(std::memory_order_relaxed);
    if (submitDraws && R.drawCount - lastSubmit >= submitDraws) {
        lastSubmit = R.drawCount;
        submit_commands("draws");
    }
}
```

- normal draw: `note_draw_recorded()` at the end of `draw_impl`;
- run: `note_draw_recorded()` for piece 0 and each replayed piece;
- the `draw()` wrapper no longer checks (or it checks only when `!draw_batch::current()`).

The GPU is then fed at the same 1 024-draw cadence as today, including inside a run.

### 11.3 Logging

Add to the 5 s deko stats (near `log_resource_stats`/`draws per frame`):

- `[dk] draw runs per frame: N replayed as M renderer entries (P pieces), Q declined: a state,
  b trace, c ao, d zero block, e support mode, f scratch cap/full; blocks per piece X, bytes/frame Y`;
- add the renderer entry count to `[dk] draws per frame` so "executed" (GPU draws) and "entries" can
  be compared directly;
- keep the `[gx2] draw runs per frame` line (with `WWHD_VK_STATS=1`) for held runs/pieces and the
  hold-side break reasons. Its "drawn as one instanced draw" wording is O0-specific: change it to
  "drawn by the renderer" (or log the mode), so an O1 session's log is not read as a failed variant.

The A/B is easier if each decline reason has a counter; the first implementation can log only the
top reasons.

### 11.4 `us per draw`

`R.perf.drawNs` is a `SampledTime` around `draw_impl` (`draw.cpp` 1421-1422), so it includes the
replay loop. The stage `lap`s only cover piece 0's resource/state work; the loop's binds/pushes are
outside them. Two consequences:

- compare the **total** draw time (`R.perf.drawNs`) and `render thread busy`, not the per-stage
  breakdown alone;
- if the stage breakdown is used, add a `g_res.replayNs` timer around `replay_pieces`.

The `us per draw` denominator is `R.drawCount`; with per-piece increments it stays ~7 200, so a
falling total means the replay is working.

## 12. Switch/A-B and release policy

- `WWHD_DK_RUNS` (on by default: a measured performance feature; `=0` turns it off): installs the hook and lets
  gx2 recognize same-state continuations.
- `WWHD_DK_REPLAY` (default on when runs are on): accepts with O1.
- Dev tab: "Same-state draw runs", "Replay held runs"; not saved. `AGENTS.md`: test options go in
  the Dev tab, off by default, and a new diagnostic ships off.
- Debug server: `drawruns [0|1]`, `drawreplay [0|1]` for scripted A/B.
- Console/perf harness: start with `WWHD_DK_RUNS=1`, then toggle `WWHD_DK_REPLAY`; the log marks the
  frame of each change.
- Keep the feature off for players until the console A/B shows a real frame-time gain and no picture
  difference. The eventual default is a separate decision.

The A/B windows:

1. baseline: runs off, replay off;
2. hold-only: runs on, replay off (measures the hold overhead and the full fallback);
3. O1: runs on, replay on;
4. baseline again.

## 13. Validation against the current code

Each assumption in this plan, and the code that proves it at `0750ad06`:

| # | Assumption | Evidence | Status |
|---|---|---|---|
| 1 | A `Batch` carries every piece's 16 block addresses and the changed-block mask | `gfx/draw_batch.h` 21-26 | valid |
| 2 | gx2 sets piece 0's addresses, `current()`, and `instances = count` before the call | `gx2/draw_runs.h` 139-143 | valid |
| 3 | gx2 replays every piece if `consumed()` stays false | `gx2/draw_runs.h` 144-154 | valid |
| 4 | Only vertex block address words may change inside a run | `gx2/draw_runs.h` 94-103, 161-169 | valid |
| 5 | `draw_impl` receives `instances` from `draw()` | `gfx/deko/draw.cpp` 1329-1332, 1418 | valid |
| 6 | `instances` drives instance-rate vertex copies and the draw command | `draw.cpp` 2448-2452, 2554-2556 | valid |
| 7 | `prepare_stage` binds a guest block with `submitted_uniform_block` else `stream_guest`, zero-tail, 256-byte bound | `draw.cpp` 444-478 | valid |
| 8 | `bind_stage`/`bind_runs` compare against `gs.ubo`/`gs.uboKnown` | `draw.cpp` 636-650, 227-228 | valid |
| 9 | `pack_uniforms_cached` is callable per draw and mode 2 pushes changed granules | `gfx/deko/dk_shaders.h` 179-181; `shaders_dk.cpp` 1920-2091 | valid |
| 10 | `stream_alloc` returns one-frame CPU/GPU memory and can fail | `dk.h` 38-41, 57; `memory.cpp` | valid |
| 11 | `DK_UNIFORM_BUF_ALIGNMENT` is 0x100 and max size 0x10000 | `deko3d.h` 148; `DK_UNIFORM_BUF_MAX_SIZE` | valid |
| 12 | `dkCmdBufBindUniformBuffers` takes `DkBufExtents`; `PushConstants` checks alignment/size; `DrawIndexed` has `firstInstance` | `deko3d.h` 1261, 1308; deko3d `gpu_base.cpp` | valid |
| 13 | `R.drawCount` is the GPU draw count and the stats/submit denominator | `draw.cpp` 1333-1339, 2620; `backend.cpp` stats | valid |
| 14 | `g_frameDraws` is only trace/capture; `mark_gpu_written` bumps a write counter | `draw.cpp` 243, 2560-2576; `dk_surfaces.h` 152 | valid |
| 15 | The AO programs change the support block in place | `draw.cpp` 397-418, 2046-2057 | valid |
| 16 | `g_traceFrame`, `g_captureDraws`, `g_capture` exist and can be checked | `draw.cpp` 47; `capture.cpp` 36 | valid |
| 17 | `draw_frame_start` runs every frame before draws | `draw.cpp` 1087; `backend.cpp` 1235 | valid |
| 18 | `batch_on()` is Vulkan-only and cached at the first command | `draw_runs.h` 27-46 | **needs change** |
| 19 | `switch_on()` defaults false in `WWHD_DECOMP_FAST`, including Switch | `draw_batch.h` 38-48; `Decomp.cmake`, `SwitchPort.cmake` | **needs change** |
| 20 | No `runs_requested()` exists at HEAD | `draw_batch.h` | **needs addition** |
| 21 | Deko sources are globbed, so a new `batch_dk.cpp` needs no CMake edit | `cmake/SwitchPort.cmake` 82 | valid |
| 22 | The Dev tab has one entry per `DrawOpt` and static_asserts the arrays | `overlay_switch.cpp` 499-530 | **needs update** |
| 23 | `deko3d` records on one thread; there are no deko draw threads | `dk.h` 4 ("one render thread") | valid |
| 24 | Native draw packets are off for `WWHD_SWITCH`, so translated draws/runs matter | `Decomp.cmake` 225-229 | valid |

The three **needs change** items are the hookup work, not optional polish. Item 19 is the easiest to
miss: without it the deko build compiles the feature but `batch_on()` is false forever.

## 14. Whole-solution validation

### 14.1 Invariants

1. **Decline before drawing.** `plan_replay` runs before the index conversion, target preparation and
   draw. A false return records nothing and leaves `consumed()` false. (The register write at line
   1428 and shader memo lookups are not draws and are what the fallback path also does.)
2. **No failure after piece 0.** The only fallible operation (scratch allocation) is preflighted;
   zero blocks, trace/capture, AO and non-mode-2 support are refused; mode 2 pushes cannot allocate
   for the same frame; the draw/bind/push calls have debug-only checks.
3. **Every piece reads its own data.** The block scratch is indexed by `k`; the support call uses
   `run.addrs[k]`; the draw uses `instances = 1`.
4. **No state-cache lies.** Every per-piece bind updates `gs.ubo`/`gs.uboKnown`; `stages[]` is
   overwritten by the next draw; no texture/target/fixed-state cache is updated because none changes.
5. **Draw accounting is right.** `R.drawCount` per GPU draw; `R.counts.draws` per renderer entry;
   the submit check per recorded draw.
6. **The fallback is intact.** Runs off or any decline path uses the existing gx2 replay; O1 adds no
   new state that the fallback depends on.
7. **No guest-visible change.** The register file is temporarily written on the render thread and
   restored; no guest memory is written; no save-state-visible field changes.
8. **No new shader/cache artifact.** O1 uses the existing DKSHs; no variant, no source retention, no
   template entry.
9. **The GPU sees the same command order.** Piece 0, then 1..N-1, each with the original state and
   its own block. The only difference is that the commands are recorded in one `draw_impl` call.
10. **The picture is identical** if the support patch is exact; the replay draws the same draws with
    the same bytes in the same order. The screenshot test compares against the off-vs-off noise
    floor, and O1 should ideally be bit-identical.

### 14.2 Static checks after implementation

- Build the Switch NRO (`tools/switch/build.sh`) and the Eden/host build; no new warnings.
- `grep` the deko draw path for `draw_batch::current()`: only the plan/replay uses it.
- Confirm the `[dk] same-state draw runs hook installed` line and a later held-run count > 0 with
  `WWHD_DK_RUNS=1` (the first `[gx2]` line reports the switch, not the renderer; do not use it alone).
- Confirm `runs_requested()` is set before the first held run (the hook line's frame vs the first
  `[gx2]` held count).
- Confirm the Dev tab arrays' `static_assert` passes.
- Confirm the replay's `DkBufExtents` addresses are 256-aligned and sizes 256-multiple (a debug
  assertion or a one-off log).
- Confirm no `dkCmdBufPushConstants` debug message appears (`WWHD_DEKO3D_DEBUG_LIB`).

### 14.3 Dynamic checks (Eden first)

1. `WWHD_DK_RUNS=1 WWHD_VK_STATS=1`: `[gx2] draw runs per frame` shows held runs/pieces; `[dk] draw
   runs` shows the replay/decline counts.
2. Run the camera sweep (`tools/eden/eden_camera_trace.ps1 -HoldRightMs 20000 -HoldLeftMs 20000`):
   no crash, no `stream full`, no `deko3d messages`, no frame over the command slice.
3. Screenshots: runs off vs replay on from the same spot, compared with `EdenNative::Diff` against
   the off-vs-off noise floor. O1 should be pixel-identical; a difference points at the support patch
   or a block offset.
4. Toggle `WWHD_DK_REPLAY=0` in the same spot: the picture must match the runs-off baseline (the
   fallback path); `R.drawCount` stays ~7 200 and `R.counts.draws` is about the baseline's (the
   declined batch entry is negligible).
5. Toggle `WWHD_DK_REPLAY=1` with runs on: `R.drawCount` stays ~7 200 (one GPU draw per piece);
   `R.counts.draws` falls (one renderer entry per run).
6. Toggle `WWHD_DK_RUNS=0`: the baseline returns; no held runs.
7. Force the decline paths: trace on, AO pass, a run with a zero block (a test shim or a debug
   counter), `WWHD_DK_UF_CACHE=1` with a support-varying shader, a tiny scratch cap. Each must fall
   back without a picture change.
8. Long soak: scene changes, save state, menus, HUD, FXAA, dynamic resolution, GamePad/Off-TV.

### 14.4 Console checks

`tools/switch/perf_test.py compare-to main` or an A/B of two NROs, 4 interleaved boots, same scenes:
`outset_grass_us`, `outset_lookout_us`, `lava`, `windfall`, `dragonroost`. Read:

- `us per draw` total and the draw stage split;
- `render thread busy` (the target view is at 972-980 ms/s);
- fps and frame pacing;
- `[gx2] draw runs` and `[dk] draw runs` counts;
- `0 stream full`, `0 frames over the 4 MiB command slice`, no `deko3d messages`.

The verdict is a frame-time/fps change in the dense view, not a draw-count change alone. In the
GPU-bound grass view (384 MHz) O1 may buy little; the target is the render-thread-bound views.

### 14.5 Scenario matrix (what the plan does in each case)

| Case | `run.blocks` | Shader reads | Plan result | Picture |
|---|---|---|---|---|
| Grass, matrix in `uf_blockVS` | one or more | `uboSlot[i] >= 0` | **bound replay**: scratch + per-piece UBO bind | same blocks as each piece |
| Grass, matrix remapped into `ufBlock` | one or more | remapped group for i | **support replay** (mode 2): per-piece `pack_uniforms_cached` push | same support bytes as each piece |
| Block the shader does not read | any | no slot, no group | **draw-only replay**: piece 0's state, `count-1` draws | identical draws (the block is unread) |
| Zero address on a read block | any | bound/remapped | **decline** | gx2 full fallback |
| Support varies, `WWHD_DK_UF_CACHE=1` | any | group | **decline** | gx2 full fallback |
| AO program | any | `is_occlusion` | **decline** | gx2 full fallback |
| Trace or capture frame | any | any | **decline** | per-draw trace/capture as before |
| `WWHD_DK_RUNS=0` or `REPLAY=0` | not held / any | any | **no hold** / **decline** | baseline |
| Scratch allocation fails | any | bound | **decline** | gx2 full fallback |
| Run of one piece | - | - | drawn by the normal path only | same |

### 14.6 Counter matrix (what each window should show)

| Window | `R.counts.draws` | `R.drawCount` | `[gx2]` runs | `[dk]` replay | Expected picture |
|---|---:|---:|---|---|---|
| Baseline (runs off) | ~7 200 | ~7 200 | 0 | 0 | reference |
| Hold-only (runs on, replay off) | ~7 200 + runs | ~7 200 | held, declined | 0 drawn, N declined | baseline |
| O1 (runs on, replay on) | ~7 200 - pieces + runs | ~7 200 | held, replayed | N runs, M pieces | baseline (ideally identical) |
| O1 with a support-varying shader | same as O1 | ~7 200 | held | support pushes counted | baseline |
| Trace frame | n/a | ~7 200 | held? declined by trace | 0 drawn | traced per draw |

This matrix is also the quickest way to spot a hookup bug: if O1's `R.counts.draws` does not fall,
the renderer is not accepting; if `R.drawCount` falls, the per-piece increment is missing; if the
hold-only window's picture differs from baseline, the fallback was disturbed.

### 14.7 Documentation fit

| What O1 uses | Authoritative text | How O1 uses it |
|---|---|---|
| One-frame stream memory | `docs/deko3d-plan.md` (stream/command memory); `dk.h` 38-41, 57, 103-114 | `stream_alloc` for the run's block scratch |
| Uniform binding range | `DkBufExtents` (`deko3d.h` ~699); `dkCmdBufBindUniformBuffers` (`deko3d.h` 1261); deko3d `cmd_bind_common.cpp` | one `DkBufExtents` per piece at the block's existing slot |
| Per-draw constant updates | `deko3d.h` 1312 (`dkCmdBufPushConstants`); deko3d `source/maxwell/gpu_base.cpp` (alignment/size checks) | mode 2 support: `pack_uniforms_cached` pushes the piece's changed granules |
| Draw with `firstInstance` | `deko3d.h` 1308 (`dkCmdBufDrawIndexed`) | `instances = 1`, `firstInstance = 0`, same args as piece 0 |
| Uniform alignment and max size | `deko3d.h` 148-149 (`DK_UNIFORM_BUF_ALIGNMENT`, `DK_UNIFORM_BUF_MAX_SIZE`) | 256-byte bounds and offsets; 64 KiB cap |
| Run contract | `gfx/draw_batch.h`; `gx2/draw_runs.h`; `docs/deko-draw-runs-plan.md` section 2 | accept/decline, `consumed`, no draw on decline |
| Per-draw budget | `docs/switch-port.md` (round 42: 4.3-4.4 us), `docs/eden-automation.md` (972-980 ms/s) | the saving estimate and the target |
| Console A/B | `docs/perf-test.md` (`perf_test.py compare-to`) | final verdict |
| Eden harness | `docs/eden-automation.md`; `tools/eden/eden_camera_trace.ps1` | first dynamic pass |
| Test options in the Dev tab, off by default | `AGENTS.md` ("Defaults are for the player"; "Options and A/B switches ... go into the in-game menu") | `kOptDrawRuns`, `kOptDrawReplay`; not saved |

## 15. Risks and open questions

1. **The support block may vary for the grass.** If the clump matrix is remapped into `ufBlock`
   instead of read as `uf_blockVS<i>`, O1's support path is on the critical path and costs
   `pack_uniforms_cached` per piece (~0.88 us). The plan still works; the saving falls. Measure the
   shader's uniform mode and the `supportMask` count before judging O1.
2. **Guest memory can change between pieces without a register write.** O1 inherits the current
   path's and Vulkan batch's assumption. The grass's per-clump addresses make it safe; a run of
   draws that reuse an address with rewritten bytes would need a check the run logic cannot provide.
3. **The run census may not be stable.** The 1 276 figure is one measurement window. Logged counters
   per 600 frames will tell.
4. **The command buffer grows.** O1 adds per-piece bind/push commands; check the 4 MiB slice and the
   GPU's command-processing cost. O0 would reduce commands; if the console shows the GPU front-end
   is the limit, O0's phase 2 becomes more attractive.
5. **`pack_uniforms_cached` per piece may thrash its cache.** It compares `c.lastBlockAddr`; the
   addresses change every piece, so it repacks every time. That is the expected cost; a later
   `patch_support_block` can avoid the op walk.
6. **The Dev tab toggle and the game thread.** `runs_requested` is atomic; `can_hold` is registered
   once. If a future build has draw threads, the temporary register writes and `gs` updates must be
   per-thread; deko3d today records on one thread.
7. **`R.drawCount` and the submit cadence.** Moving the submit check into `note_draw_recorded` must
   not double-submit normal draws; the wrapper's old check must be removed in the same change.
8. **The stats' `us per draw` can mislead.** O1 keeps the denominator at ~7 200; O0 would lower it.
   Compare total draw time and fps across options, not the per-draw figure alone.
9. **The release default.** The feature ships off; turning it on for players needs a console A/B and
   a decision, not just the Eden result.
10. **The `WWHD_DECOMP_FAST` switch default** is a build-configuration trap; add a compile-time or
    startup log check that the deko build's `batch_on()` is true with the env on.

### 15.1 Failure modes and the check that catches each

| Symptom | Likely cause | Check |
|---|---|---|
| Missing tufts / pieces after a run | `consumed` set true but the loop did not record every piece; `run.count` mismatch | `[dk] draw runs` pieces vs `[gx2]` held pieces; screenshot |
| Every piece drawn at piece 0's transform | block bind not recorded, wrong slot, or `gs.ubo` stale | trace one run's `DkBufExtents` addresses; screenshot |
| Vertex explosions | `instances` not 1 (the batch count leaked into the vertex copy/draw) | `[trace]` draw `inst %u`; screenshot |
| Wrong lighting but right positions | support block not patched, or mode 0/1 with support variation | `[dk]` support pushes; `WWHD_DK_UF_CACHE`; screenshot |
| Double-drawn pieces | declined after piece 0, or `consumed` false after drawing | gx2 fallback count vs `[dk]` executed count |
| Later pieces missing | an early return after piece 0 (stream/index) | `[dk]` skipped/stream counters; no draw should be skipped after acceptance |
| GPU waits / late submits | `note_draw_recorded` not called per piece | submit count per frame; `R.drawCount` |
| `stream full` after a run | scratch not capped/preflighted | `stream full` counters; `kReplayScratchMax` |
| Dev tab does nothing | `switch_on` default, `runs_requested` not set, or `can_hold` null | `[gx2]` switch line; deko hook log; `[gx2]` held count |
| Only AO scenes differ | AO not declined | `is_occlusion` decline counter; AO screenshot |
| Picture differs only in one block-driven pass | a block read as `uf_blockVS` but treated as support-only, or vice versa | log `readMask`/`supportMask` for the first runs |

## 16. File-by-file change summary

| File | Change |
|---|---|
| `runtime/src/gfx/draw_batch.h` | add `runs_requested()` (atomic); fix `switch_on()`'s `WWHD_DECOMP_FAST` default for `WWHD_HAS_DEKO3D`; update comments |
| `runtime/src/gx2/gx2_core.cpp` | define `std::atomic<bool> t_runsRequested{false}` |
| `runtime/src/gx2/draw_runs.h` | make `batch_on()`/`any_on()` evaluate the renderer side per call; use `runs_requested()`; change the "drawn as one instanced draw" log wording to "drawn by the renderer" |
| `runtime/src/gfx/deko/batch_dk.h` | new: `runs_on`, `replay_on`, `set_runs`, `set_replay`, `can_hold`, `install` |
| `runtime/src/gfx/deko/batch_dk.cpp` | new: atomics, env switches, `can_hold`, `install`; decline/replay counters can live here |
| `runtime/src/gfx/deko/draw.cpp` | `draw_frame_start()` calls `install()`; `draw_impl()` captures `run`, calls `plan_replay`, sets `instances=1`, records piece 0, calls `replay_pieces`, sets `consumed`; `note_draw_recorded()`; new stats/log |
| `runtime/src/gfx/deko/dk_draw.h` | if the counters/helpers are shared, declare them; otherwise only `draw.cpp` changes |
| `runtime/src/gfx/switch_renderer.h` | `kOptDrawRuns`, `kOptDrawReplay` |
| `runtime/src/gfx/deko/backend.cpp` | `init()` calls `deko_batch::install()` once before play; `draw_opt`/`set_draw_opt` cases and names |
| `runtime/src/platform/overlay_switch.cpp` | Dev tab names/help + `static_assert` counts |
| `runtime/src/platform/debug_switch.cpp` | `drawruns`, `drawreplay` commands |
| `cmake/SwitchPort.cmake` | none: `gfx/deko/*.cpp` is globbed (verify `CONFIGURE_DEPENDS` picks up the new file) |
| `docs/deko-draw-runs-plan.md` | link to this plan / note O1 as the first phase |
| `docs/grass-batching-alternatives.md` | already links O1; update after measurement |

No decomp change, no Cemu change, no shader cache/template change.

## 17. Appendix: complete pseudo-code skeleton

```cpp
// ---------------------------------------------------------------------------
// gfx/draw_batch.h
// ---------------------------------------------------------------------------
#include <atomic>
extern std::atomic<bool> t_runsRequested;
inline std::atomic<bool>& runs_requested() { return t_runsRequested; }

inline bool switch_on(const char* name) {
    const char* e = std::getenv(name);
    if (e && *e) return std::strcmp(e, "0") != 0;
#if defined(WWHD_DECOMP_FAST) && !defined(WWHD_HAS_DEKO3D)
    return false;
#else
    return true;
#endif
}

// ---------------------------------------------------------------------------
// gx2/gx2_core.cpp
// ---------------------------------------------------------------------------
namespace draw_batch {
std::atomic<bool> t_runsRequested{false};
}

// ---------------------------------------------------------------------------
// gx2/draw_runs.h
// ---------------------------------------------------------------------------
inline bool batch_on() {
    static const bool enabled = [] {
        const bool v = draw_batch::switch_on("WWHD_VK_BATCH_RUNS");
        LOG("[gx2] same-state draw runs switch %s (WWHD_VK_BATCH_RUNS)", v ? "on" : "off");
        return v;
    }();
    static const bool vulkan = render::vulkan();
    return enabled && (vulkan || draw_batch::runs_requested().load(std::memory_order_relaxed));
}
inline bool any_on() { return batch_on() || index_on(); }

// ---------------------------------------------------------------------------
// gfx/deko/batch_dk.cpp
// ---------------------------------------------------------------------------
namespace deko_batch {
namespace {
std::atomic<bool> g_runs{env_on("WWHD_DK_RUNS", false)};
std::atomic<bool> g_replay{env_on("WWHD_DK_REPLAY", true)};
bool g_installed = false;
}
bool runs_on()  { return g_runs.load(std::memory_order_relaxed); }
bool replay_on(){ return g_replay.load(std::memory_order_relaxed); }
void set_runs(bool on) {
    g_runs.store(on, std::memory_order_relaxed);
    draw_batch::runs_requested().store(on, std::memory_order_relaxed);
}
void set_replay(bool on) { g_replay.store(on, std::memory_order_relaxed); }
bool can_hold(const uint32_t* regs) {
    return runs_on() && regs[Latte::REGADDR::VGT_GS_MODE] == 0;
}
void install() {
    if (!g_installed) {
        g_installed = true;
        draw_batch::can_hold() = &can_hold;
    }
    draw_batch::runs_requested().store(runs_on(), std::memory_order_relaxed);
}
}

// ---------------------------------------------------------------------------
// gfx/deko/draw.cpp: note_draw_recorded
// ---------------------------------------------------------------------------
void note_draw_recorded() {
    ++R.drawCount;
    static uint64_t lastSubmit = 0;
    const uint32_t submitDraws = g_submitDraws.load(std::memory_order_relaxed);
    if (submitDraws && R.drawCount - lastSubmit >= submitDraws) {
        lastSubmit = R.drawCount;
        submit_commands("draws");
    }
}

// ---------------------------------------------------------------------------
// gfx/deko/draw.cpp: pseudo helpers around the register file (temporary, restored)
// ---------------------------------------------------------------------------
inline void save_vs_addrs(const uint32_t* r, uint32_t out[16]) {
    for (uint32_t i = 0; i < 16; ++i) out[i] = r[mmSQ_VTX_UNIFORM_BLOCK_START + i*7];
}
inline void set_vs_addrs(const uint32_t* r, const uint32_t in[16]) {
    auto* w = const_cast<uint32_t*>(r);   // draw_impl already writes r at line 1428
    for (uint32_t i = 0; i < 16; ++i) w[mmSQ_VTX_UNIFORM_BLOCK_START + i*7] = in[i];
}
inline void restore_vs_addrs(const uint32_t* r, const uint32_t saved[16]) { set_vs_addrs(r, saved); }

// ---------------------------------------------------------------------------
// gfx/deko/draw.cpp: plan_replay (pseudo-code, exact predicates in section 4/5)
// ---------------------------------------------------------------------------
struct ReplayBlock { uint8_t index, slot; uint32_t size, bound, copy, offset; };
// has_remapped_group(vs, i): vs.bindings.ufBlockSlot >= 0 && vs.uniforms.offset_remapped >= 0 &&
//   any group in vs.dec->list_remappedUniformEntries_bufferGroups with
//   group.kcacheBankIdOffset / 4 / 7 == i.

struct ReplayPlan {
    const draw_batch::Batch* run = nullptr;
    uint32_t count = 0, boundMask = 0, supportMask = 0;
    ReplayBlock blocks[16]; uint32_t blockCount = 0;
    uint32_t scratchBytes = 0;
    gfxdk::StreamAlloc scratch;
    bool drawOnly = false;
};

bool plan_replay(const uint32_t* r, const draw_batch::Batch& run, Shader& vs, ReplayPlan& p) {
    if (!deko_batch::runs_on() || !deko_batch::replay_on()) return replay_no(kRunsOff);
    if (g_traceFrame || g_captureDraws || g_capture) return replay_no(kTrace);
    if (r[Latte::REGADDR::VGT_GS_MODE]) return replay_no(kGeometry);
    if (is_occlusion(r, true) || is_occlusion(r, false)) return replay_no(kAo);
    if (!vs.dec) return replay_no(kNoShader);

    p.run = &run; p.count = run.count;
    for (uint32_t i = 0; i < 16; ++i) {
        if (!(run.blocks >> i & 1)) continue;
        if (vs.uboSlot[i] >= 0) { p.boundMask |= 1u << i; }
        if (has_remapped_group(vs, i)) { p.supportMask |= 1u << i; }
    }
    const uint32_t readMask = p.boundMask | p.supportMask;
    if (!readMask) { p.drawOnly = true; return true; }

    for (uint32_t i = 0; i < 16; ++i) {
        if (!(readMask >> i & 1)) continue;
        for (uint32_t k = 0; k < run.count; ++k)
            if (!run.addrs[k][i]) return replay_no(kZeroBlock);
    }
    if (p.supportMask && g_ufMode != 2) return replay_no(kSupportMode);

    uint32_t total = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        if (!(p.boundMask >> i & 1)) continue;
        ReplayBlock& b = p.blocks[p.blockCount++];
        b.index = i; b.slot = vs.uboSlot[i];
        b.size = std::min<uint32_t>(r[mmSQ_VTX_UNIFORM_BLOCK_START + i*7 + 1] + 1, 0x10000);
        const uint32_t want = vs.uboBytes[i] ? std::min<uint32_t>(vs.uboBytes[i], b.size) : b.size;
        b.bound = std::min<uint32_t>((want + 255) & ~255u, 0x10000);
        b.copy = std::min(b.size, b.bound);
        b.offset = total;
        total += run.count * b.bound;
    }
    if (total > kReplayScratchMax) return replay_no(kScratchCap);
    if (total) {
        p.scratch = stream_alloc(total, DK_UNIFORM_BUF_ALIGNMENT);
        if (!p.scratch) return replay_no(kScratchFull);
        p.scratchBytes = total;
    }
    return true;
}

// ---------------------------------------------------------------------------
// gfx/deko/draw.cpp: replay_pieces
// ---------------------------------------------------------------------------
void replay_pieces(const uint32_t* r, const draw_batch::Batch& run, const ReplayPlan& p, Shader& vs,
                   DkPrimitive mode, uint32_t count, bool indexed, const IndexList& indices,
                   uint32_t baseVertex, uint32_t trim) {
    uint32_t saved[16];
    save_vs_addrs(r, saved);
    for (uint32_t k = 1; k < run.count; ++k) {
        for (uint32_t j = 0; j < p.blockCount; ++j) {
            const ReplayBlock& b = p.blocks[j];
            const uint32_t addr = run.addrs[k][b.index];
            uint8_t* const base = static_cast<uint8_t*>(p.scratch.cpu);
            uint8_t* dst = base + b.offset + k*b.bound;
            const uint8_t* src = gx2::submitted_uniform_block(addr, b.size);
            if (!src) src = static_cast<const uint8_t*>(mem::ptr(addr));
            std::memcpy(dst, src, b.copy);
            std::memset(dst + b.copy, 0, b.bound - b.copy);
            DkBufExtents ext = {p.scratch.gpu + b.offset + k*b.bound, b.bound};
            dkCmdBufBindUniformBuffers(R.cmd, DkStage_Vertex, b.slot, &ext, 1);
            gs.ubo[kVertexStage][b.slot] = ext;
            gs.uboKnown[kVertexStage] |= 1u << b.slot;
        }
        if (p.supportMask) {
            set_vs_addrs(r, run.addrs[k]);
            const StreamSlice u = pack_uniforms_cached(g_ufMode, true, vs, r, g_drawScale, g_drawScale,
                                                       g_unitScale[kVertexStage], false);
            restore_vs_addrs(r, saved);
            assert(u);  // piece 0's prepare_stage made this shader's frame copy
        }
        if (indexed)
            dkCmdBufDrawIndexed(R.cmd, mode, indices.count, 1, 0,
                                int32_t(baseVertex) - int32_t(trim), 0);
        else
            dkCmdBufDraw(R.cmd, mode, count, 1, baseVertex - trim, 0);
        note_draw_recorded();
    }
    restore_vs_addrs(r, saved);
}

// ---------------------------------------------------------------------------
// gfx/deko/draw.cpp: draw_impl integration
// ---------------------------------------------------------------------------
void draw_impl(...) {
    // ... existing prologue ...
    const draw_batch::Batch* const run = draw_batch::current();
    ReplayPlan plan;
    // ... existing shader lookup, gate checks, prefetch ...
    if (run) {
        if (!plan_replay(r, *run, *vs, plan)) return;   // decline: nothing drawn
        instances = 1;                                  // pieces are one-instance draws
    }
    // ... existing indices, targets, prepare_stage, state, vertices ...
    if (indexed) dkCmdBufDrawIndexed(...); else dkCmdBufDraw(...);
    if (run) {
        note_draw_recorded();                           // piece 0
        replay_pieces(r, *run, plan, *vs, mode, count, indexed, indices, baseVertex, trim);
        draw_batch::consumed() = true;
    }
    // ... existing mark/tally/trace ...
    if (!run) note_draw_recorded();
}
```

## 18. What "done" means

- A held run is drawn with one `draw_impl` entry and `run.count` GPU draws.
- Every piece's block bytes and support entries are its own; nothing is read from piece 0 by
  accident.
- A decline draws nothing and leaves the existing fallback intact.
- The picture matches runs-off within the off-vs-off noise floor (ideally bit-identical).
- The console's dense view shows a lower total draw time / render-thread load; if it does not, the
  measurement says so and the feature stays off.
- The Dev tab and debug server can A/B it, and the log explains each decline.
- No new shader, no new DKSH, no shader-template entry, no decomp change.

## 19. Landed: the fast-path defect that broke every held run

The first implementation held the right draws and replayed the right blocks, yet the picture lost whole
model parts with the runs on (hold-only *and* replay). The cause was not the plan: `gx2_core.cpp`'s
`execute()` applies `OP_SET_REGS` / `OP_SET_REG_PAIRS` directly through `apply_regs` when the profiler
is off (round 43), bypassing `execute_one` and therefore `draw_runs::before_op`. On the Switch recomp
build `WWHD_DECOMP_FAST` is not defined and the profiler is normally off, so **no register write ever
broke a held run**. A run could hold draws from one shader/pass and flush with the next draw's shader,
targets, textures and ALU constants; the pieces then drew with that state.

Fix: the fast path asks `draw_runs::intercept_regs()` (a held run, a candidate, or an index run) and
calls `draw_runs::before_op()` for the write before applying it. The fast path keeps its purpose (no
`execute_one`/`execute_op` dispatch); `before_op` only flushes or drops the candidate.

Two related guards were dead in this build:

- `submitted_uniform_covers` (the display-list snapshot test in `can_hold`) was compiled only with
  `WWHD_DECOMP_FAST`. It is now available with `WWHD_HAS_DEKO3D` too, so a held run's blocks must be
  pinned by the submitted snapshot.
- `switch_on()`'s decomp-fast default also keys off `WWHD_DECOMP_FAST`; the deko build already handles
  that separately, and `runs_requested()` asks for the runs explicitly.

`can_hold` is deliberately narrow for now: the three tall-grass vertex programs (832, 1120, 1648
bytes). The run contract is sound after the fix, but a deferred draw still reads its vertex/index data
when the run is flushed; the grass mesh is static, while other repeated draws (the sea's scroll, J3D
parts) can be rewritten while held. Widening this needs per-draw data pinning first.

Validated on the Switch test path (Eden, `bench/outset_grass.wwstate` and `outset_tallgrass.wwstate`,
Outset's tall grass): runs-off, hold-only and replay-on all show the full grass field from the same
camera, and replay-on's `[dk] draw runs` line reports the held pieces and their support pushes, with no
declines.

### Measured (Eden, dense tall-grass state)

| window | GX2 draw entries | `[dk]` draws | us/draw (total) | resources | state |
|---|---|---|---|---|---|
| runs off | ~3 790 | ~3 790 | 4.8-5.1 | 2.2-2.3 | 1.2 |
| replay on | ~3 300 | ~3 850 | 4.2-4.3 | 1.9 | 1.1 |

Replay covers ~506 of ~3 800 draws in that view; the ~0.6 us/draw drop is the full per-entry cost of
those pieces, about 2 ms/frame of render-thread work. The honest ceiling is one display-list/same-program
block (~500 pieces): gx2 must flush at the call boundary because the submitted uniform snapshot changes
there. Crossing calls (keeping the pieces' block bytes, e.g. by capturing them at hold time) is the next
lever; it is not needed to validate the current checkpoint.

The console A/B is the next gate (`perf_test.py toggle`, `outset_grass`, 900 frames):

```
# [dev] WWHD_DK_RUNS=1 in sdmc:/switch/wwhd/settings.ini, debug server on
tools/switch/perf_test.py toggle --nro build/switch-dk/wwhd.nro \
  --cmd-a "drawruns 0" --cmd-b "drawruns 1" --scenes outset_grass --frames 900 --repeat 3
tools/switch/perf_test.py toggle --nro build/switch-dk/wwhd.nro \
  --cmd-a "drawreplay 0" --cmd-b "drawreplay 1" --scenes outset_grass --frames 900 --repeat 3
```

Read the verdict, render-thread busy, `us per draw`, and `[gx2] draw runs` / `[dk] draw runs`. A gain
only in the second A/B is replay; the first A/B is the net the feature delivers (the second now measures
the replay against its own detection-only window, not a hold).

### Console A/B (outset_grass, ~6 900 draws, 22:32-22:48)

| window | render thread | main thread | fps |
|---|---|---|---|
| runs off | 25.14 ms | 15.19 ms | 30.00 |
| O1 | 24.92 ms | 15.27 ms | 30.00 |
| hold-only (runs on, replay off) | 28.31 ms | 15.30 ms | 30.00 |
| replay (runs on, replay on) | 24.95 ms | 15.27 ms | 30.00 |

The replay itself is a solid **-3.36 ms/frame** against hold-only, but the first A/B showed only
-0.21 ms net: holding the run cost +3.17 ms. The per-join `can_hold` re-check scanned all 16 blocks with
a snapshot binary search at every piece; a run never crosses a display-list call, so that scan only
needs to happen at run start. It is replaced by one `submitted_uniforms_id()` compare per join, and
`set_vs_block_addrs` now writes only the changed block words. Eden after the change: hold-only is level
with runs off (4.8-4.9 us/draw) and replay is 4.1-4.2 us/draw. The console A/B above is the pre-change
build; rerun it with the rebuilt NRO to confirm the net.

## 20. Current: O1 at draw time (no hold)

The hold was the remaining cost: the replay itself was -3.5 ms/frame against the fallback, but deferring
the pieces cost +2.9 ms, so the net was only ~-0.6 ms. The current deko3d implementation keeps the replay
and removes the deferral:

- gx2's `before_op` no longer holds a run for deko3d. On every single-instance draw it asks the renderer's
  `can_hold` (the grass programs, the submitted-block coverage) whether the draw **may continue** the
  previous one. If the arguments are the same and the only register changes were vertex-shader block
  addresses, it sets `draw_batch::continues()` and executes the draw at its position.
- `draw_batch::continues()` is not a batch: the renderer keeps `SameStateDraw` (the last full draw's
  shader, arguments, bound index list, trim, program registers, block addresses, state epoch and frame).
  A continuation builds a 2-piece `Batch` (piece 0 = the previous draw, already drawn; piece 1 = this one)
  and calls the existing `plan_replay`/`replay_pieces`, so only the changed blocks/support entries are
  rebound before the draw. Everything else stays bound from the previous draw.
- `note_same_draw` after a full draw records the state for the next one; `skip` and the frame start clear
  it. No guest memory is written and no shader variant is added.
- `can_hold` is asked only when a sequence starts; a continuation compares the arguments (and the renderer
  checks the changed blocks' snapshot coverage), so the detection costs one compare per draw instead of a
  16-block scan. This is what removed the last ~2 ms of detection overhead.
- The feature is **on by default** (a measured performance feature; `WWHD_DK_RUNS=0` and the Dev tab switch
  turn it off, not saved).
- The `drawreplay` switch now selects replay vs the full path; `0` still runs the detection (the
  detection-only A/B window), `1` replays. `drawruns 0` is the true baseline (no detection).

Validation: Eden's tall-grass state shows `[dk] draw runs per frame: ~500 replayed (... support pushes)`
with no declines and the full grass picture; the per-draw work of the replayed draws is the changed block
and support patch only. The console A/B below is the decision:
`drawruns 0` vs `1` is the net, `drawreplay 0` vs `1` is the replay against the detection-only window.




