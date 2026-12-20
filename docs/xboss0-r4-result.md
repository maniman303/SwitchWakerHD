# Xboss0 R4 result (2026-12-20)

R4 v1 native JPA particle draw stream/batching is implemented on the R2-only tree,
built non-PGO EU (`build/wl/xboss_r4_reviewed2.nro`), deployed and tested at
`xboss0_a` with stock clocks. Not committed.

## What was implemented

- New `OP_JPA_BATCH` record command (`gx2_cmd.h`, `gx2_core.cpp`): one command carries
  a shared draw-argument header plus up to 8 particle records (16 words each: uniform
  block binds per stage, vertex attribute buffer, fetch-shader program words).
- Main side (`hook_02825284` in `hooks_jpa.cpp`, `bind_previous_uniform_block` in
  `hooks_j3d.cpp`): compatible particle draws (`kind == 0`, or `kind == 1` with a
  primitive, non-zero count) skip per-particle GX2 command emission. The apply hook
  records uniform-block binds; each particle records its fetch shader through
  `fast_set_fetch_shader_batch` (now always carrying both words; the old
  register-write cache was removed on 2026-12-20 because it caused random hangs,
  pop-ins and broken textures) and its attribute buffer, then commits to the batch. The batch fast path runs before the fallback prefetch
  prologue. The vtable apply target is verified through `dispatch::lookup` against
  the generated `f_027FF9C0` wrapper (`RenderUniformBindEntries::bindMaterial`).
- Render side (`draw.cpp` `jpa_batch`, `apply_jpa_particle_record`): applies each
  record's register writes with the deko3d bookkeeping (`apply_regs_now` for uniform
  blocks; exact state_broken / vs_buffers_changed / shadow bookkeeping for the
  attribute buffer; fetch pair skips `fs_changed` when the program bytes match even
  at another pool address) and issues the draw through the normal draw/`alu_continue`
  path.
- Flush ordering: committed batches flush before any other emitted command, host
  commands, direct fence (`render_sync`), framegen camera enqueue, staging publish
  (including core hand-over / thread exit) and display-list begin/end.
- `[dk] resource caches` now reports `JPA batches` and `particle records` per frame.

## Review fixes before measurement

A one-by-one review caught and fixed these before the final build:
- Restored the apply-target check via `dispatch::lookup(applyFn) == &f_027FF9C0`
  instead of a hardcoded guest address (the EU vtable slot is `0x02800280`).
- Kept the optimized attribute/fetch apply paths with exact deko3d bookkeeping after
  confirming the generic `apply_regs_now` branch does no additional bookkeeping for
  these registers on this build.
- Added missing flushes for direct `render_sync` fences and `framegen_camera`.
- Restored `c->r[5] = 0` in the inlined `JPAParticleSetColor(..., slot 0)` path.

## Measurements

1800-frame (60 s) recordings at `xboss0_a`, non-PGO EU, stock clocks
(`CPU 1020 MHz, GPU 384 MHz, memory 1331 MHz`).

| build / run | fps | all main mean / p95 us | all render mean / p95 us | burst (>=5000 draws) main / render us | late >34.5 ms |
|---|---:|---:|---:|---:|---:|
| R2 baseline `r4_base_xboss0_60s.txt` | 29.921 | 26956 / 31516 | 25309 / 28534 | 32249 / 29053 | 198 |
| R4 A `r4_reviewed2_xboss0_60s_a.txt` | 29.895 | 27525 / 32017 | 23413 / 26530 | 32110 / 26477 | 202 |
| R4 B `r4_reviewed2_xboss0_60s_b.txt` | 29.957 | 26868 / 29422 | 22997 / 25596 | 32151 / 26955 | 142 |

- Render mean improved ~1.9–2.5 ms/frame (about 8–10%) and render p95 ~2.0–2.9 ms;
  render burst mean ~2.1–2.6 ms lower.
- Main burst stayed essentially flat (~32.1 ms): main remains the burst wall.
  R4 removes the per-particle GX2 command stream cost but the remaining main-thread
  JPA guest work (visitors, particle math, texture/sampler binds, uniform flushes)
  dominates; better render headroom does not by itself make bursts 30 fps.
- JPA batching is active: `[dk] resource caches` shows ~444–544 batches/frame for
  ~960 records/frame in steady play (and higher in burstier sampling windows).
- No `corrupt display list`, watchdog, crash or render error in the session logs.
- Console `settings.ini` pulled after testing (`build/wl/settings_after_r4.ini` and
  `settings_after_r4_final.ini`) is byte-identical to `build/settings_before_jpa.ini`
  (780 bytes). Console is left on `build/wl/xboss_r4_reviewed2.nro` at Xboss0
  (`xboss0_a`, control 1).

Scene bench (`scene_bench2.py`, log `build/wl/r4_scene2.log`, 50 s per spot,
`settled median of the last 10 reports`):
- save / Outside grandma house: 30.00 fps, 7242 draws, 4.603 us/draw, GPU active 69.0%
  (22.9 ms)
- warp 111 / WarpD: 30.00 fps, 1902 draws, 17.530 us/draw, GPU active 56.0% (18.7 ms)
- warp 112 / Xboss0: 30.00 fps, 4482 draws, 7.438 us/draw, GPU active 76.0% (25.3 ms);
  settled reports 30.0 except two 29.6 dips (previously 29.8 and 28.5 on the older
  `opt6` baseline)
- warp 3 / Dragon Roost Island: 30.00 fps, 2436 draws, 13.681 us/draw, GPU active 57.0%
  (19.1 ms)

Lockstep:
- `outset_grass` 120 frames (skip 30) against
  `build/lockstep/base_outset_grass_20261219_231028.txt`:
  **IDENTICAL** twice (`r4rev_*` and `r4rev2_*`).

## Remaining next step (R4b candidates)

- Batch across the dominant splitter: per-particle/texture-sampler register writes
  (`0xE015`/`0xF009`/`0xE00E` etc.) currently flush batches between emitters. Carry
  changed texture/sampler words in records or cache them per emitter/material.
- Raise `kJpaMaxRecords` beyond 8 if full-batch flushes remain significant.
- Main burst work outside the command stream remains the wall; the next measurable
  step should target the remaining JPA main-thread penalty once this R4 gain is kept.
