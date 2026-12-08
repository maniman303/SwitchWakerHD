# Shadow list replay: design and review (2026-12-08)

Goal: cut the shadow pass's render-thread cost. Evidence first, then a design, then an honest review
of that design before any code.

## Evidence

From the decompiled game (`decomp/wwhd_src/hd/hd_layer_shadow.cpp`):

- `drawShadowPass` (02736C10) computes the cascades, then calls `drawShadowCascade` (02737D54)
  once per cascade.
- Each cascade re-executes the *same* draw lists: `mpModelList` always, `mpMainList`,
  `mpExtraList`, `mpOpaqueList`, `mpTranslucentList`, `mpEffectList`, `mpLastList` when
  `index < 2` or `sLayerShadowDrawExtraCascades` (lines 770-799).
- Between cascades the game changes only: the cascade's view/projection (written through
  `configureShadowBuffer` + `bindShadowBuffer`, i.e. register writes *outside* the lists), and the
  shadow map target/slice.

From the console (sea scene, 22 fps, `[fprof]` per tag):

- 4,038 shadow draws/frame out of 7,070; the same lists re-executed 2-3 times.
- shadow tag CPU 33.4 ms/frame: resources 18.4, state 7.2, indices 2.7, lookup 2.2, submit 2.9.
- GPU shadow pass ~16 ms, so the shadow pass is CPU-limited (2:1).

The port re-runs the full software path for every execution: display-list command decode,
shader resolution, uniform packing, texture/target lookup, state diffing, command recording. On the
Wii U the command processor did this in hardware, so re-execution was cheap there.

## Design (first version)

"Shadow list replay": resolve a shadow list's draw sequence once, remember it, and on the 2nd and
3rd execution of the same list replay the recorded draws with the cascade's state patched in.

Concretely:

1. Detect a shadow pass on the render thread (the `fprof` tag is already `kTagShadow` inside
   `hook_02736C10`).
2. For each top-level list call (`OP_CALL`) inside a shadow pass, key the execution by
   (list address, call ordinal within the pass).
3. On the first execution, record for every draw: its resolved shader pair, index list, texture
   views/samplers, target surfaces, and the register words the draw read.
4. On the next execution of the same list, for each recorded draw: recompute only the values that
   depend on registers that changed since the recording (VS uniform block addresses and their
   contents, the target slice), and re-emit the draw through the existing fast path.

## Review: why this design does not hold up

I checked each step against the draw path before implementing.

*What replay would actually save.* Re-emitting a draw still needs:

- **target lookup**: the cascade's shadow slice is a different `DB_DEPTH_BASE`/slice, so
  `depth_target` and the target view are looked up per cascade anyway (0.88 us/draw measured);
- **uniform pack**: the cascade matrices are written into the VS block region between cascades,
  so `pack_uniforms_cached` must run for every draw (`ufBlock` 1.20 us/draw measured);
- **state diff**: `DkCmdBufBindRenderTargets` and the pipeline state change with the slice.

So replay cannot skip the three largest resource items. It can skip only the parts that depend on
the list bytes being identical: texture/sampler resolution and index lists.

*What those are worth.* Texture lookups already hit the per-unit cache 98% of the time (0.72 us/draw
total, of which the misses are 0.11), and index lists hit 97% (0.4 us/draw). Even assuming a perfect
reuse of the remaining work for 2 of 3 cascades, the ceiling is roughly

```
(0.72 - 0.11) + (0.4 x 0.03)  ~= 0.6 us/draw  x  ~2,700 replayed draws  ~= 1.6 ms/frame
```

about 1.5 % of a 49 ms frame. That is inside the run-to-run spread we have measured, and this session
already showed two changes of that size reading as "no effect" (O2, O5) and one of them regressing.

*The bigger prize is not replayable.* The 33 ms is per-draw work that the cascades genuinely repeat:
decode, shader resolution, pack, lookup, diff, record. Removing it needs the number of executions to
fall, which means fewer cascades or fewer lists per cascade - a picture change, which is out of scope
by the quality rule.

*Consistency with the port's existing machinery.* `draw_batch` / `replay_pieces` already replays
consecutive same-state draws that differ only in a VS matrix block (the grass). Extending that to
whole lists does not add anything: the shadow cascades are not consecutive draws of one state; each
cascade re-enters the list from its start, with other meshes interleaved.

## Verdict

The design is sound in principle - the lists *are* executed repeatedly and the bytes *are* identical -
but the review shows the replayable part is the small part. I am **not** implementing it: on this
evidence it would be another "no measurable change", and it adds a whole shadow-pass state machine
and cache for ~1.6 ms of theoretical upside.

## What the evidence does support

1. **The shadow draws are the volume, and the volume is the cost.** 4,038 draws at 3.4 us of resources
   each. Any per-draw saving that is *robust* (not cached-hit dependent) pays here: target lookup
  (0.88 us/draw, the largest resource item) and `prepare_stage`'s per-draw work.
2. **`apply_regs` (10.4 % of the render thread)** is command decode, not shadow-specific, and is
   reducible with per-category dirty masks (Cemu-nx's `contextNew` dirty categories).
3. **The main-scene pass is GPU-side while the shadow pass is CPU-side**, so a CPU-only win of a few
   milliseconds moves the frame only until the GPU becomes the limit; the two sides need roughly
   equal cuts to reach 30 fps.

If we want a shadow-specific change next, the honest candidates are per-cascade *empty-cascade*
detection (skip a cascade that has no visible casters - the game already does this for Continuous
cascade 0, so the machinery exists) or a cheaper target lookup. Both need their own measurement
before any code.
