# Xboss0 R1 + R2 result (2026-12-19)

Implemented and deployed in `build/wl/xboss_r1r2.nro` (non-PGO EU, stock clocks 1020/384/1331).
Not committed. Console is left on this build at Xboss0 (`xboss0_a`, control 1); its SD
`settings.ini` was not changed and matches `build/settings_before_jpa.ini` byte for byte.

## Code

- **R1 - batched single-register application (`runtime/src/gx2/gx2_core.cpp`)**:
  `OP_SET_REG_PAIRS` (the coalesced one-word writes from shader/state binds, ~16k words/frame)
  now runs through `apply_reg_pairs` instead of calling `apply_regs(reg, &value, 1)` per pair.
  It hoists table/class loads, applies the ALU constant fast path per word, updates
  `draw_batch` flags, category generations, shader-state generations and the shadow range once
  per command, and preserves exact `apply_regs_now` semantics (debug/profiler/forward-check
  paths fall back to the original per-pair calls). Also adds `gx2::g_alu_bank_seq[2]`.
- **R2 - incremental uniform-block input tracking (`runtime/src/gfx/deko/shaders_dk.cpp`,
  `dk_shaders.h`, `draw.cpp`)**:
  - `apply_regs_now` and `apply_reg_pairs` bump `g_alu_bank_seq[bank]` only when an ALU
    constant register actually changes value (pixel bank `< 0xC400`, vertex bank `>= 0xC400`);
    context restore and save-state load bump both.
  - `UniformCache` records the last stage bank sequence, last block address/size, a per-slot
    snapshot-stable mask, and the loose-register/scale/texScale inputs.
  - `pack_uniforms_cached` skips the whole op scan when all inputs are proven unchanged
    (`incrementalHits` log counter), and otherwise skips register-derived ops/range when the
    stage bank did not change, skips block slots proven stable in the same snapshot, and skips
    the loose block when its inputs did not change. Existing input memo and mode-2 push
    semantics are unchanged; `resource caches` line now prints incremental skips/frame.

## Measurements

Saved raw files:
- `build/wl/r1r2_fixed_xboss0-scene.txt` + `r1r2_fixed_xboss0_session.log` (first clean run,
  1800 frames on `xboss0_a`)
- `build/wl/r1r2_fixed_xboss0_scene2.txt` + `r1r2_fixed_xboss0_session2.log` (second run,
  same state, 1800 frames)
- Baseline: `build/wl/opt6b_xboss0-scene.txt` (previous build `build/wl/xboss_opt6_safe.nro`,
  same state, 1800 frames)

1800-frame Xboss0 recording (`xboss0_a`, time 150):

| run | fps | main mean / p95 ms | render mean / p95 ms | late >34.5 ms |
|---|---:|---:|---:|---:|
| baseline opt6b (51 frames >=5000 draws) | 29.956 | 26838 / 29434 | 25765 / 28383 | 210 |
| R1+R2 run 1 (51 frames >=5000) | 29.958 | 26539 / 29282 | 24464 / 27292 | 169 |
| R1+R2 run 2 (clean) | 30.000 | 26409 / 28106 | 25196 / 26990 | 156 |

- Render mean improved ~0.6-2.2 ms across runs; main ~0.3-0.4 ms; render p95 ~1.1-1.4 ms.
- R2 `[dk] resources`: `ufBlock` ~0.79-0.89 us/draw baseline -> ~0.70-0.76 us/draw; ops/pack
  ~7.2 -> ~4.8-4.9; incremental full skips ~40/frame (most remaining packs have a moved guest
  uniform-block address or new snapshot, so partial slot/register skips do the work).
- Run 1 had one isolated 48.7 ms frame (render 42.9 ms, draw count 4426); run 2 had none
  (max dt 36.8 ms), so it was not reproducible as a regression.
- Lockstep `outset_grass` (120 frames, skip 30) old `xboss_opt6_safe.nro` vs new
  `xboss_r1r2.nro`: **IDENTICAL** (`build/lockstep/base_outset_grass_20261219_231028.txt` vs
  `fixed_outset_grass_0_20261219_231416.txt`). An earlier draft had a bug (followable general
  registers skipped their `g_regs` store); fixed before this run.
- No `corrupt display list` / watchdog / crash lines; clocks stock in the logs.

## R1 and R2 tested separately (2026-12-19, same `xboss0_a` load)

Separate NROs were built from the same tree:
`xboss_r1_only.nro` (current `gx2_core.cpp` with HEAD `shaders_dk.cpp`),
`xboss_r2_only.nro` (current `shaders_dk.cpp`, `OP_SET_REG_PAIRS` left on the original per-pair
loop), `xboss_opt6_safe.nro` (base), and `xboss_r1r2.nro` (both). Each was deployed, booted,
loaded `xboss0_a`, settled 10 s and recorded 1200 frames:
`build/wl/ab4_{base,r1,r2,r1r2}-scene.txt` (plus `ab4_r2_2`, `ab4_r1r2_2` for repeats).
R2 logs show `incremental ~40 skips/frame`; R1-only logs show `incremental 0.0`.

| build | run | render mean / p95 ms | calm (<4600) render | burst (>=5000) n / render | main mean / p95 ms |
|---|---|---:|---:|---:|---:|
| base | 1 | 26267 / 29450 | 25790 | 51 / 30326 | 27194 / 30636 |
| R1-only | 1 | 26214 / 29353 | 25815 | 51 / 30105 | 27116 / 30689 |
| R2-only | 1 | 24716 / 27847 | 24246 | 51 / 28784 | 26965 / 30947 |
| R2-only | 2 | 24871 / 28202 | 24394 | 51 / 29096 | 26935 / 30522 |
| R1+R2 | 1 | 25646 / 29361 | 24916 | 102 / 29505 | 26842 / 31461 |
| R1+R2 | 2 | 23893 / 25874 | 23731 | 0 / - | 26521 / 28268 |

Conclusion: **R2 is the source of the clear render-thread improvement** (~1.4-1.6 ms mean,
~1.3-1.6 ms p95). **R1-only is within noise** (calm render 25815 vs 25790, burst 30105 vs
30326, all-run mean -53 us; p95 -97 us), so the earlier combined gain was not evidence for R1.

## Final state after dropping R1

R1 was reverted (no `apply_reg_pairs`, `OP_SET_REG_PAIRS` back on the original per-pair loop);
only R2 remains. Final build: `build/wl/xboss_r2_final.nro`, deployed to the console at Xboss0;
settings.ini unchanged. Lockstep `outset_grass` final R2-only vs base: **IDENTICAL** (120
frames, `build/lockstep/r2final_outset_grass_0_20261219_233920.txt`).
Final 1200-frame Xboss0 `xboss0_a` rec (`build/wl/r2_final_xboss0-scene.txt`): fps 29.919,
main mean/p95 26925/31546, render mean/p95 25124/28832, 67 burst frames, 142 frames late
>34.5 ms. So boss bursts are **still not stable 30 fps**: R2 fixed the render-side cost but
main is now clearly the burst wall (~32.1 ms in >=5000-draw frames, p95 ~33.3-33.4), with GPU
as the next co-limit (~25-32 ms sampled).

## Recommended next step

Do **R4 / JPA burst path for main** next, not more render-only work:
1. Short fresh profile of the final R2 build on Xboss0 bursts to split main's remaining ~32 ms
   into JPA per-particle (`shader->apply`, visitors, bind/emit), display-list snapshot/emit,
   worker-drain tail, and GPU.
2. Prototype a deko3d-native JPA particle draw path/batching: cache the repeated per-emitter
   shader/texture/fetch/attribute state on main (avoid guest `shader->apply` and repeated
   setters per particle), carry a compact per-particle draw/packet to the render thread, and
   bind pipeline/targets/texture state once per run with only per-particle uniforms/vertex
   slices (or instanced draws) on the render side. This is the only item that attacks the
   +700-800 particle draws costing ~5.7 ms main (and ~3.5-4 ms render after R2) in bursts.
3. As low-risk interim main savings, do direct-to-buffer display-list/staging emission and
   copy-only-shader-read uniform blocks in `call_display_list` (~1-1.5 ms main potential), and
   native fast paths for the remaining JPA main visitors/state apply if needed.
4. Re-profile GPU after main drops; if bursts still late, optimize the burst GPU passes
   (radial blur, main scene draw pass, 640x360 chain) without changing player settings.
R3 (more continuation coverage) is now render-only and render has ~3-4 ms burst headroom
(main ~32.1 vs render ~28.8-29.1), so it is secondary.
