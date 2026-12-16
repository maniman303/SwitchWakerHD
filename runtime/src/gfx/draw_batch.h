// SPDX-License-Identifier: MPL-2.0
// Based on VR-WakerHD's draw batching (@mkooner), contributed under MPL-2.0.
// From VR-WakerHD (https://github.com/VR-WakerHD/VR-WakerHD) runtime/src/gfx/draw_batch.h at commit e06fb7b99cbb
// (ZeldaWWHDRecomp discussion #535). Copyright (C) 2026 VR-WakerHD (https://github.com/VR-WakerHD/).
// Changes for ZeldaWWHDRecomp: current(), consumed() and can_hold() return variables defined once (gx2_core.cpp)
// instead of function-local statics (the renderer and gx2 saw different copies of those in this binary);
// switch_on() (the default of the run switches); state_broken() (deko3d's continuation condition, kept by gx2 where
// the register file is written: docs/grass-batching-o1-draw-time.md 6.3).
// Batched same-state runs (issue #1, docs/VR_PERFORMANCE.md "Batched same-state runs"): what gx2 hands the renderer
// for a run of draws that differ only in the addresses of some vertex-shader uniform blocks (the grass draws one tuft
// a draw, each with its own matrix block). gx2 holds such a run (gx2_core.cpp, held_*) and gives it to the renderer as
// one draw with `instances` = its pieces and draw_batch::current() set; the renderer draws it as one instanced draw
// (gfx/vulkan/draw.cpp, batch_*) and sets consumed(), or leaves consumed() false without drawing anything, and gx2
// then draws the pieces one by one as before. Render thread only.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace draw_batch {

#if defined(WWHD_HAS_DEKO3D)
#define WWHD_DRAW_BATCH_TLS
#else
#define WWHD_DRAW_BATCH_TLS thread_local
#endif

constexpr uint32_t kMaxPieces = 1024;  // a held run is given to the renderer at this many (it draws chunks)
struct Batch {
    uint32_t count = 0;         // pieces (the run's draws)
    uint32_t blocks = 0;        // bit i: vertex-shader uniform block i's address differs between the pieces
    uint32_t addrs[kMaxPieces][16];  // each piece's vertex-shader uniform block addresses (register word 0 of each)
};
// the run the renderer's draw is for; null for an ordinary draw
extern WWHD_DRAW_BATCH_TLS const Batch* t_current;
inline const Batch*& current() { return t_current; }
// the renderer drew current() (set by the renderer; cleared by gx2 before each run)
extern WWHD_DRAW_BATCH_TLS bool t_consumed;
inline bool& consumed() { return t_consumed; }
// (deko3d) a register write since the last draw changed something a continuation cannot absorb: anything but the
// address of a vertex-shader uniform block (the grass gives each tuft its own matrix block; that address is the only
// thing that changes between two of its draws). gx2 sets it where the register file is written (gx2_core.cpp
// apply_regs, which already walks the changed words) and a command that is neither a register write nor a draw; the
// renderer clears it in note_same_draw, i.e. after every draw that took the full path: the state that draw bound is the
// new reference. So "the next draw may continue the last one" costs the renderer one read and gx2 no hook at all.
extern WWHD_DRAW_BATCH_TLS bool t_stateBroken;
inline bool& state_broken() { return t_stateBroken; }
// (deko3d, 2026-12-08) state_broken() also breaks on a write of the uniform registers, because a *held* run is
// replayed later, when those registers hold other values. A continuation that is drawn now has no such problem: a
// uniform-register write (the per-model matrix of the shadow casters, one per draw) changes only what the renderer
// gathers into the shader's packed block, not one binding of the draw before it. immediate_broken() is set by every
// write state_broken() is, except the uniform registers and a vertex-shader block address (alu_changed() records
// those), so "the next draw has the same bindings" costs the renderer one read. A full draw clears both.
extern WWHD_DRAW_BATCH_TLS bool t_immediateBroken;
inline bool& immediate_broken() { return t_immediateBroken; }
// the uniform inputs that changed since the last full draw: bit 0 the pixel stage's bank (mmSQ_ALU_CONSTANT0_0),
// bit 1 the vertex stage's (+ 0x400), bit 2 the alpha-test reference (SX_ALPHA_REF, a loose value of the pixel
// stage's packed block). Only these need a packed block repacked.
extern WWHD_DRAW_BATCH_TLS uint32_t t_aluChanged;
inline uint32_t& alu_changed() { return t_aluChanged; }
// (2026-12-08) the vertex-shader uniform block addresses changed since they were last handled: bit i, block i.
// Set where the register file is written (gx2_core.cpp), consumed by draw.cpp's continuation (which then rebinds
// that stage), cleared there and at every full draw. It replaces a scan of 16 blocks x 7 words per continuation.
extern WWHD_DRAW_BATCH_TLS uint32_t t_vsBlocksChanged;
inline uint32_t& vs_blocks_changed() { return t_vsBlocksChanged; }
// (2026-12-08) the vertex buffer groups whose registers changed since they were last handled: bit i, group i of
// the fetch shader's attribute buffers. Set where the register file is written, consumed by draw.cpp's
// continuation (which rebinds only those streams), cleared there and at every full draw.
extern WWHD_DRAW_BATCH_TLS uint32_t t_vsBuffersChanged;
inline uint32_t& vs_buffers_changed() { return t_vsBuffersChanged; }
// (2026-12-08) the register (or op) that last set immediate_broken(), for the [dk] line's decline report
extern WWHD_DRAW_BATCH_TLS uint32_t t_brokeReg;
inline uint32_t& broke_reg() { return t_brokeReg; }
// (2026-12-08) the fetch shader's program registers changed since the last full draw: the continuation resolves
// it again (get_fetch_shader is memoized) and rebuilds the vertex layout from it, instead of ending the sequence
extern WWHD_DRAW_BATCH_TLS bool t_fsChanged;
inline bool& fs_changed() { return t_fsChanged; }
// (2026-12-08) the pixel stage's uniform block addresses changed: the continuation rebinds that stage's blocks
// (and repacks its block), the same way it does for the vertex stage
extern WWHD_DRAW_BATCH_TLS uint32_t t_psBlocksChanged;
inline uint32_t& ps_blocks_changed() { return t_psBlocksChanged; }
// the renderer: may a draw with these registers start a held run (its pieces are drawn on this thread, in order,
// from these registers)? Null: no renderer batches
using CanHold = bool (*)(const uint32_t* regs);
extern CanHold g_canHold;
inline CanHold& can_hold() { return g_canHold; }
// the run switches (WWHD_VK_BATCH_RUNS, WWHD_VK_INDEX_RUNS): "0" turns one off, any other value on; unset: on, except
// in the decomp fast build's native-packet renderer (no translated draws to join there). The Switch/deko3d build is
// also a decomp-fast build but keeps the translated GX2 path (WWHD_NATIVE_DRAW is off there), so it must not take the
// native-packet default: WWHD_HAS_DEKO3D marks that build.
inline bool switch_on(const char* name) {
    const char* e = std::getenv(name);
    if (e && *e) return std::strcmp(e, "0") != 0;
#if defined(WWHD_DECOMP_FAST) && !defined(WWHD_HAS_DEKO3D)
    return false;
#else
    return true;
#endif
}
// A renderer that is not Vulkan does not take part in held runs: deko3d replays a continuing draw at its own position
// instead (state_broken() above), which needs no run logic in the command loop at all.

}  // namespace draw_batch
