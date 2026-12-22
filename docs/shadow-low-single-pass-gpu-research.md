# Making the single-pass **Continuous** (formerly Low) cheaper without losing its sharpness (research)

> **Historical document (2026-12-22).** All Shadow details modes (Continuous / Continuous+ /
> Detailed), Shadow filtering, Shadow fit and Shadow passes described here were removed; the
> current system is Default-only plus the Picture tab's Shadow maps option. See
> [shadow-system.md](shadow-system.md) for the current reference. Headers/tests such as
> `shadow_distance.h` and `shadow_fit.h` referenced below no longer exist.


Status: **A implemented** (2026-12-03, `gfx/deko/surfaces.cpp`); B-E are research, no implementation.
(The Picture tab now calls this mode **Continuous**, under **Shadow details**; the older text below keeps
the name **Low** it was written with.)
Question: the current **Shadow details > Continuous**
keeps one uniform world pass at 4x maps (section 1); can its **GPU cost** come down while the near
shadows stay as sharp and the picture stays uniform (no near/middle seam, no pop-in)? This page builds
the cost model, evaluates the techniques with their maths, and ranks them. It is not a plan for a
specific build yet. The neighbouring pages: [shadow-distance-plan.md](shadow-distance-plan.md) (the
setting and the layouts), [shadow-middle-pass-plan.md](shadow-middle-pass-plan.md) (the mode-2 crop and
its stability hold), [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) (the mask and the
shimmer).

## 0. What "Continuous" (Low) is, and what must not change

The current Continuous (formerly Low; commit "Add low shadow distance + higher filtering"):

- `shadow_distance_apply_splits` writes `s[1] = s[0]` (`middle = near`): **cascade 0's band is empty**.
  Cascade 1 covers `[near, far]` (the game's near + middle lengths together), cascade 2 keeps
  `[far, depth]` (models only).
- `hook_02737D54` (`drawShadowCascade`) **skips cascade 0's draws**: one world pass instead of two, a
  third fewer shadow draws. The near pass's map layer is left cleared and is not used for any pixel
  beyond the near split; a pixel closer than the near split (30 units) can select it, but the near fade
  already zeroes the shadow there (section A).
- `apply_fade` moves the near fade to the near plane (`f[0] = near`): shadows within ~30-230 units are
  dimmed; the far fade moves with the merged far edge.
- `deko/surfaces.cpp`: Low renders the shadow map array at **4x** the player's **Shadow maps** scale,
  clamped to 4096 (`3 x 1024^2 D16` at 1x maps, ~100 MB at 4096; the array is one texture, all three
  layers the same size).
- The near field is clean for three reasons at once (2026-12-03 finding, see
  [shadow-distance-plan.md](shadow-distance-plan.md) 3): the 4x map (density), the near fade, and
  **cascade 1's world-space caster depth bias** (the game's 3/80 polygon offset is in normalized depth,
  so its world reach scales with the cascade's texel and is several times the near pass's).

The constraints this page works under:

| Constraint | Meaning |
|---|---|
| **One world pass** | cascade 0 stays empty; no second world cascade, no near/middle seam to hide a pop-in |
| **Same near sharpness** | the near field's **world units per shadow texel** and the cast-shadow edge detail must not get worse than today's Low at the same player **Shadow maps** |
| **No pop-in** | the map's crop size/origin must keep the port's windowed-peak/ladder hold (or a fixed world-anchored crop), never a per-frame resize |
| **Same look** | the near fade and the self-shadow (caster bias) behaviour stay; the far/actor shadows keep their current role |

## 1. The cost model

For the merged world cascade (cascade 1), with:

- `N` = map width (4096 at Low's 4x cap; the player's **Shadow maps** multiplies the mode factor),
- `S` = the crop's side in world units. Mode 2 uses the camera frustum slice's **far-plane diagonal**
  `S = 2 b K`, where `b` is the band's far edge (`far`) and `K = tan(fov/2) * sqrt(1 + aspect^2)`
  (1.18 at 60 deg / 16:9, so `S = 2.36 b`),
- `t = S / N` = **world units per texel** (the sharpness number),
- `L` = number of map layers (3: near, middle, far/actor).

Per frame:

| Cost | Formula | Notes |
|---|---|---|
| **Clear** | `L * N^2 * 2 bytes` | D16; the unused layer is cleared today too |
| **World raster** | `N^2 * (sum of caster screen areas / S^2) * overdraw` ≈ `(N/S)^2 * world area` | the merged pass submits the world casters once; the 3-pass design submits them in two passes (each object once per pass it intersects) |
| **Actor raster** | `(N/S_actor)^2 * actor area` | `S_actor = 2 * depth * K` (huge); the actor layer gains almost nothing from 4x |
| **Culling / submission** | `casters within b` | the merged pass culls the whole `[near, far]` radius |
| **Mask sampling** | screen pixels * taps * cache lines | a 4x map's working set is 16x; `Shadow filtering` multiplies the taps |

Two camera examples (the same formulas; `N = 4096`, `L = 3`):

| Camera | band | `S = 2.36 b` | `t = S/N` | clear/frame | comment |
|---|---:|---:|---:|---:|---|
| normal (`30 / 1000 / 3425`) | `[30, 3425]` | 8070 | **1.97** u/texel | 100 MB | the normal layout |
| the 2026-12-03 test camera (`middle 420`, `far 1395`) | `[30, 1395]` | 3292 | **0.80** u/texel | 100 MB | the "clean near field" reference |

So Low's near sharpness is bought by rendering a **huge** crop at 4x; the *near* part uses only a small
fraction of the map's area and the *far* part gets the same density whether it needs it or not. That is
the "sharp everywhere to be sharp near the player" the owner described. The 4x map is also why the clear
and the mask's working set are 16x Default's: at 30 fps the 100 MB clear alone is ~3 GB/s of write
bandwidth before any raster.

What to measure before choosing (the page's acceptance data):

- the `[dk] shadow map` line (the actual size), the `[hitch]` draws and the profiler's draw count for
  Low vs Default;
- the frame time in a fixed view (Outset's grass / a village) with `perf_test.py`, Low vs Default, and
  Low with each experiment;
- the mask's cache behaviour and the clear's cost: the port can add a debug counter of the shadow-map
  clear bytes and draws (a dev-only counter, no shipping cost) - or infer it from the frame time with
  the clear skipped (the first experiment below).

## 2. Techniques

The order below is the order of the **risk/return** this page recommends, not the order of ambition.

- **A. Do not clear the layer nobody samples** — **implemented** (2026-12-03).

Today cascade 0's layer is still bound and cleared (`configureCascadeMapLayer`/the depth target's
clear), then its draws are skipped; at 4096 that is one third of the clear bandwidth (~33 MB a frame)
for a layer only pixels closer than the 30-unit near split could select - and the near fade is already
zero there.

- **Implemented**: `gfx/deko/surfaces.cpp` `clear_depth_stencil` drops slice 0 from the clear when the
  surface is a shadow map (`is_shadow_map`), the clear starts at slice 0 and the frame's shadow distance
  is **Low** (`g_shadowDistanceFrame`). Other distances are untouched. The layer is **cleared once**
  after a mode or scale change (so it is not garbage: the clear value 1.0 reads as lit, which is also
  what the near fade gives there), and then skipped every frame. The state is per shadow map
  (`s->addr`), so the TV/GamePad surfaces are independent. One log line:
  `[shadow-layer] Low: cascade 0's map layer is not cleared (NxN, unread)`, plus the first three
  `[shadow-layer] shadow map clear: first X, Y slices, distance Z` lines of a run to show what the
  game's clear commands cover (one layer per cascade, or the whole array).
- **Measured in Eden** (2026-12-03 20:37 log): the game clears one layer per cascade (`first 0/1/2, 1
  slice each`, distance 3), the skip logs on the frame after the fresh clear, and the shadow map is
  4096x4096 at Low. No errors, 30 fps. The per-frame clear CPU time in the log is ~0.9 ms/s (the clear
  is a fast clear), so A's win is the bandwidth of one 4096^2 D16 slice (~33 MB/frame), not a large
  frame-time change by itself. That measurement is the context for B's expected gain below.
- **Saving**: one third of the clear bytes; a little state. No raster (already skipped).
- **Sharpness / pop-in**: none. The layer is not *never* read: a pixel closer than the near split
  selects it, and the near fade zeroes the shadow there; the one-time clear leaves it at 1.0 (lit) so
  even a stale sample is invisible.
- **Test in Eden**: Shadow details **Continuous** -> the `[shadow-layer]` line appears once; the picture and
  the shadow edges must be identical to the previous Low (this is a clear-only change); a close-up of
  the ground at the camera's feet (the <30-unit pixels) must show no new dark patch. Switch to
  Default/Detailed and back: the line appears again once (the fresh clear) and the picture is
  unaffected. Frame time: the win is the 4096^2 slice's clear; measure Low vs the previous build in
  the same view.

### B. Give the actor layer its own, smaller map — **tried and reverted** (2026-12-03)

The array is one texture: **every layer pays the same `N`**. In Low the texture is 3 × `N^2`, but:

- layer 0 is unused (A);
- layer 1 (the merged world) needs the 3.5x density for the near field;
- layer 2 is the **actor/far** cascade: its crop is `2.36 * 14000 = 33,000` units, so at 3584/4096 it
  resolves **~8 units/texel** - the step from 1024 (32 units/texel) to 3584/4096 costs **12-16x** the
  clear and the actor raster for a marginal visual gain.

**What was tried (the quarter form, no second sampler):** the actor layer rendered and sampled in the
top-left quarter (the draw's viewport/scissor, the mask's cascade-2 matrix x/y rows 0.25, the layer's
clear scissored to the quarter + a margin). Two Eden tests failed:
1. scaling the draw's `mShadowMatrix` (that is the mask's lookup, not the draw's clip) reduced the
   **world** shadows;
2. the corrected viewport form still put the draw's viewport quarter and the mask's uv quarter on
   **opposite corners** on this renderer (the deko viewport's y versus the texture v), so the far band
   sampled the layer's stale rest: one big moving shadow over the horizon.

Its saving is also the **smallest of A/B/C** (a quarter of the actor layer's clear/raster; the memory is
unchanged) and it drops the far actor shadows to the game's 1024 actor resolution. **Reverted**: the
renderer flag, the Dev checkbox, `raw shadowactorquarter`, the draw viewport override, the clear scissor
and the environment matrix scaling are removed; the actor cascade keeps the full layer.

The original **B1** (researched, not implemented): a separate actor depth texture at 1024/2048 and a
world texture/array at 4096; the mask samples two textures with a cascade-2 branch. It saves the memory
too, but it is a second texture binding and a mask rewrite (the first change that can break the picture).
Not worth it for a models-only far layer; D is the next real win.

### C. Crop the merged pass to its footprint, and hold it — **implemented** (2026-12-03)

Mode 2 crops to the slice's **far-plane diagonal** (`2.36 b`), not to the slice's footprint on the
light's two axes. The port already computes `shadow_fit_tight_side` (the square that contains the
slice's 8 corners in light space) and uses it for the middle/actor hold: the middle page's measurement is
about **a third more texels** for the tight side (≈0.87 of the diagonal linearly), i.e. **~1.3x the
texels per world unit** at the same `N` (or the same density at a smaller `N`). For the merged Low
cascade:

- **Implemented**: `hook_027C8270` (`configureProjection`, mode 2) crops **cascade 1** (the merged world
  pass, identified by its ShadowContext, recorded per pass in `hook_027987BC` from the surface's
  `mpViews + 0x5B4`) to `shadow_fit_tight_side`, unconditionally (the player chose Low; it is not gated
  on Shadow filtering), held by the existing windowed-peak/ladder `shadow_fit_apply` and its
  `g_fit_state`. The actor cascade (2) and the other distances keep the old rule (the hold only with
  Shadow filtering). The game's diameter is restored after the call. Low's crop is unconditional; the
  old Dev checkbox / `raw shadowlowtight` A/B was removed with the other test levers (the crop is the
  shipped Low behaviour).
- **Map factor**: Low's mode factor is now **3.5x** (was 4x, the cap). At **Shadow maps 1x** that is
  **3584** instead of 4096: the ~23 % smaller map covers the tight footprint, so the near density is the
  old 4x's when the tight ratio is ≤ 0.875 (the measured middle figure) and finer otherwise. At **Shadow
  maps 2x** the 4x cap still gives 4096 (the old map, now over the tighter crop: sharper, no saving). The
  A/B is therefore `1x` (new, 3584) against `2x` (old, 4096) at the same **Shadow maps** picture.
  **Continuous+** (the menu option added 2026-12-04) uses the same tight crop over a band one game near
  length longer and its own **4.5x** factor (4608 at maps 1x), which keeps this density: 3.5 x 4365/3395.
- **Saving**: the map area is `(3584/4096)^2 = 0.77x` at maps 1x; the clear/raster scale with it.
- **Sharpness**: no loss; with the same N the near texels get *smaller*. The crop is the slice's
  footprint, so no caster/receiver is lost (the `tight_side` margin 1.06 is the middle's answer).
- **Pop-in**: the hold is the port's tested shimmer fix; the size moves rarely (windowed peak + ladder),
  and the origin is mode 2's whole-texel snapping. **Risk**: low-medium; the merged crop is large, so
  the hold's peak must be exercised.
- **Log**: one `[shadow-continuous] merged cascade (cascade 1) crop: tight side X of the game's square Y
  (r x), held; the map now covers the slice's footprint` line; a change prints the existing
  `[shadow-fit]` line.
- **Verified in Eden** (2026-12-03 21:00): the test camera's tight side was **1463.9** against the
  game's **1925.9** (**0.76x**), held at 1512.3 (one ladder step, +3.3 %); the map was 3584 at Shadow
  maps 1x (0.42 u/texel against the old 4x's 0.47, i.e. ~10 % finer, not a loss), 4096 at 2x, 1792 at
  0.5x; the `[shadow-layer]` skip followed each rescale; 30 fps, no errors. (The old `shadowlowtight`
  A/B showed the game's square in the `[shadow-fit]` lines when off; it is removed with the other test
  levers.)
- **Verify in Eden** (repeat on the console): `1x` vs `2x` maps at the same view; the `[shadow-continuous]`
  ratio; pan slowly to check the ladder (no per-frame resize); the near/middle/far shadows' edges and
  the screen's edges (no clipped casters); Default/Detailed unchanged.

A refinement, researched but not first: the footprint is not square and not axis-aligned to the light;
a **rectangular** crop (a rectangular map, `Nx x Ny` with square texels) or a **rotated** square could
capture it with fewer wasted texels. The map's `mResolution` is square in the game and the mask's size is
baked; this is a later step (section 3).

### D. Spend the texels by view distance (a distance-warped light projection)

The only way to keep *near* density with a much smaller `N` while staying in **one** cascade is to make
the shadow map's texel size **vary with view distance**: fine near the player, coarse far away. The
game's light projection is affine (orthographic); a projective 4x4 in its place gives exactly that, and
because both the caster depth draw and the mask read `mSecondProjection`/`mShadowMatrix`, the two stay
consistent if the port writes the same matrix in both places.

- **Idea**: a perspective shadow map (PSM) / light-space perspective: put the light projection's centre
  behind the camera along the view, so a world point at view distance `d` projects with `w ∝ d`; the
  texel's lateral world size then scales ~`d`, and the map's texels are concentrated near the camera.
  A trapezoidal (LiSPSM-style) fit is the better-behaved variant; the maths is in section 3.
- **Saving**: at the same near density, `N` can drop by the near/far density ratio's square root, e.g.
  2-3x; the clear/raster fall with `N^2` (4-9x).
- **Sharpness**: near is preserved by construction; the far part is softer than today's uniform map
  (but today's far part is already 2 units/texel at the normal camera, and the far shadows are the
  actor cascade's neighbours).
- **Pop-in**: the crop still needs the hold; a warp that follows the camera's view *changes the grid
  every frame* unless its parameters are quantized/held. The view-dependent warp must be quantized on
  the same ladder as the crop (a stable `d` scale) or the shimmer returns.
- **Blockers to research first**:
  1. **The mask's homogeneous divide.** The game's matrix is affine, so the captured mask may not divide
     the light-space position by `w`; the PSM depth is `z/w` and the lookup needs the divide. Read the
     mask (`build/mask_orig.frag`) and the port's rewrite: if it does not divide, the shader must be
     changed (one divide; also the layer selection stays). This is the main gate.
  2. **Depth precision and bias.** D16 over a perspective `z` compresses the far range; the caster
     polygon offset is applied in the cascade's normalized depth, so a non-uniform `z` makes the bias's
     world reach vary across the warp - exactly the per-cascade problem the port has been chasing. The
     bias may need to become a function of the warp (or the warp kept gentle).
  3. **The projected footprint's shape** (the light's near plane, casters behind the camera) and the
     culling: the light frustum must contain the whole merged band; a perspective centre too close to
     the camera clips casters behind it.
  4. **The game's `configureProjection`** builds the correction on top of the affine light projection;
     replacing it means writing `mCroppedProjection`/`mSecondProjection` and the environment's
     `mMatrices` ourselves (the port already writes matrices elsewhere: the spilled-water fix and the
     split/fade hooks). The stability hold must act on the *warp's* parameters, not only the crop side.
- **Verdict**: the highest potential (4-9x the map cost) and the highest risk. Prototype only after A-C,
  and only with the hold and a mask-divide test.

### E. Cache the static casters (the largest raster saving, the largest change)

Most of the merged pass's raster is static world geometry (terrain, houses, trees); the animated
casters (grass, foliage sway, actors) are a small fraction. Today the whole map is redrawn every frame.

- **Idea**: a world-anchored **static depth map** rendered once (or when its footprint changes), and a
  per-frame map for the animated casters; the mask compares against the nearer of the two. The static
  map's crop is fixed in world space over a large area (the camera's play area), so it does not follow
  the camera; the animated map uses the game's crop. The cost becomes the static map's clear/update
  (rare) plus the animated map's clear/raster (small).
- **Saving**: potentially the bulk of the world raster - the largest single item.
- **Sharpness**: the static map's density is fixed by the world-anchored crop; to keep the near
  sharpness it must be at least as dense as today's near (a huge map: the play area at 0.8 units/texel
  is far beyond 4096). A **two-level** static cache (a near tile and a far tile) is the realistic form -
  which is, again, two maps; the "single pass" becomes "single *visible* cascade" with a cached one.
- **Pop-in**: the static map is world-anchored (no per-frame movement); the animated map still needs
  the hold; the seam between the cached and the dynamic map must be handled (a depth `min` in the mask,
  not a cascade cross-fade).
- **Blockers**: the mask reads one depth array; a second static depth sampler and a min/compare is a
  real mask rewrite; the static map's update policy (when the camera leaves the cached area) and the
  memory (a world-anchored dense map is large). **Verdict**: research after D, not a first step.

### F. Culling, submission and the depth-only path

- The merged pass culls the whole `[near, far]` radius; that is inherent to one pass. The 3-pass design
  culls less per pass but draws twice. Low already wins on draw count; there is no large culling saving
  without losing casters.
- **Depth-only**: the port's "Shadow draws without the pixel shader" draw option (the shadow pass needs
  depth only) - verify it applies to Low's draws and is on; if not, it is free.
- **The actor pass** (cascade 2) draws models only; it is small.

### G. The mask's sampling cost

The mask is a full-screen 960x540 pass with 2 compares (the game's) plus, if the player turns it on,
`Shadow filtering`'s box. Its cost scales with the screen, not Low's map; the map size only changes the
**cache working set** (a 4x map is 16x the bytes; a smaller N from C/D helps here too). No separate
Low-specific saving.

## 3. The maths for D (the distance warp)

Let the view-space distance along the camera's forward axis be `d`. In the game's orthographic shadow
projection a world point maps to light-space `u = (P_light * p).xy` and the map's texel is `t = S/N`
everywhere. A perspective light projection with its centre at the camera (PSM) gives, to first order,

```
u = u0 + (p - c) * f / (n_z . p)        (f the light-space focal scale)
w = (n_z . p) / d0
texel_world(d) ≈ t0 * d / d0
```

so the density is fine at `d0` (the near reference) and grows with distance. The map's useful extent is
the merged band `[near, far]`; the texel budget is spent as `∫ dA / t(d)^2`, and the near band's texels
are the ones that matter. Choosing `d0` at the near band's far edge and the warp's `f` so the map's edge
lands on the far plane's footprint gives a `t(d)` that is `t0` at the near edge and `t0 * far/near` at
the far edge. The needed `N` for a target near `t0` is then set by the *near* part of the map, not the
far. In practice the warp cannot spend *all* the map near the camera (the far band still needs coverage,
and the mask's PCF and depth precision degrade), so the realistic target is a **2-4x** larger near share
at the same `N`, or `N/2`-`N/3` at the same near density - still the largest available map saving, if the
blockers below are cleared. The decisive test is the mask's divide (read `build/mask_orig.frag`
and the port's `rewrite_shadow_*`): if the mask already divides the light-space clip by `w`, the warp is
a matrix-only experiment; if it does not, the mask needs a divide and the experiment is bigger.

## 4. Summary and recommendation

| Technique | Clear | World raster | Near sharpness | Pop-in | Risk | Effort |
|---|---|---|---|---|---|---|
| A unused layer | -33% | - | same | none | low | small - **implemented** |
| B actor map | ~1/4 of layer 2's clear if the scissor applies | actor 1/4 (the quarter viewport) | same near; the actor is the game's Default | none | high (quarter corner) | medium - **tried and reverted** |
| C tight crop | -23% at maps 1x (3.5x vs 4x) | same near density, less far if N drops | same or better | none (hold) | low-medium | small - **implemented** |
| D distance warp | 4-9x potential | 4-9x potential | same near, softer far | needs a held warp | high | large |
| E static cache | large | the largest | fixed by the cache's density | needs a world anchor | high | large |

A, B and C are independent and compose. The order the page recommends:

1. **A and C are the shipped Low** (A: the unused layer's clear; C: the merged cascade's tight crop +
   hold + the 3.5x map factor). **B is reverted**: the quarter form's far-band corner gives a big
   moving horizon shadow and its saving is the smallest of the three; the separate-texture B1 needs the
   mask's second sampler and is not worth it for a models-only far layer. The remaining large step is D.
2. **D (the distance warp)** is the only path to a *large* N reduction while keeping near sharpness.
   Prototype it behind a dev flag after the mask-divide question is answered; if it works, it also makes
   A/B/C's savings smaller in absolute terms (a smaller N), but they compose.
3. **E (static cache)** is the longest-term, largest raster idea; research after D, because it needs a
   second depth input in the mask and a world-anchored crop.
4. Do **not**:
   - lower `N` uniformly (that is exactly the near sharpness this setting sells);
   - add a second visible cascade to the merged pass (the near/middle seam and its pop-in are what this
     Low exists to avoid);
   - re-enable cascade 0's draws (that is the 3-pass design's cost).

## 5. Acceptance / measurements

For every experiment, keep the **near sharpness** fixed and compare the frame time:

- **Sharpness**: the merged crop's `t = S/N` in the near band, computed from the `[dk] shadow map` line
  and the splits (`S = 2.36 far`) or read from the `[shadow-fit]`/crop line when C is in; the target is
  the current Low's `t` at the same **Shadow maps**. Also a screenshot at a fixed view (the perf test's
  Outset grass) for the cast shadow edge.
- **Pop-in**: stand still and pan slowly: the map's size must step only on the ladder, never resize per
  frame (the existing `[shadow-fit]`/hold log is the check).
- **GPU**: `tools/switch/perf_test.py compare-to` with the same scene/conditions (`docs/perf-test.md`);
  the `[hitch]` draws and the profiler's draw count; the frame time at the 384 MHz GPU profile (the
  default) and the `[dk] clocks` line checked.
- **Memory**: the `[dk] shadow map` line and the image pool (`rescale_pool_bytes` if exposed); the target
  is no more than today's 100 MB, and B lowers it.

## 6. Open questions

1. ~~Is cascade 0's layer really cleared?~~ **Answered**: yes, the game's clear command covers it (one
   layer per cascade or the whole array; the `[shadow-layer] shadow map clear: first X, Y slices` lines
   of a run show which). A is implemented in `clear_depth_stencil`; this question is kept for the
   record.
2. **Can the actor layer be a separate texture on the deko mask without a guest-visible change?** The
   mask is port-rewritten; the guest binds one array to the shadow layer's texture unit. The port would
   bind both textures in the mask's draw (the full-screen pass is the port's own draw path).
3. **Does the captured mask divide by `w`?** The gate for D (section 3).
4. **Is the actor layer's 4x actually visible?** A/B 1024 vs 4096 actor maps at a far actor (a horse on
   a hill); if not, B is pure win.
5. **The hold's peak for the merged crop**: the merged slice is huge and its diameter follows the camera;
   how often does the ladder step at a walking camera? (The middle hold's measurement answers this for
   its own band; repeat for the merged one.)
6. **The player's Shadow maps 0.5x**: at 0.5x Low's 4x becomes 2048; the near sharpness halves. Is that
   the intended trade, or should Low's floor be 1x? (Today it is the player's factor times 4x, clamped
   at 4x; 0.5x gives 2048.)

## 7. Files and addresses (for the experiments)

| Item | Where |
|---|---|
| Low's split/fade transforms | `runtime/src/gfx/shadow_distance.h` (`shadow_distance_apply_splits/apply_fade`) |
| Low's cascade-0 skip | `runtime/src/interp_fx.cpp` `hook_02737D54` |
| The map scale (4x, the cap) | `runtime/src/gfx/deko/surfaces.cpp` `wanted_scale` / `is_shadow_map` |
| The mode-2 crop and the hold | `runtime/src/gfx/shadow_fit.h`, `runtime/src/interp_fx.cpp` `hook_027C8270` |
| The mask / its lookups | `runtime/src/gfx/area_sample.h`, `runtime/src/gfx/deko/shaders_dk.cpp`, `build/mask_orig.frag` |
| The shadow surface / layer clear | `decomp/wwhd_src/agl/ShadowMap.cpp` (`configureCascadeMapLayer` 0x02796B3C, `finishCascadeMapLayer` 0x02796EEC), the port's depth-target binding |
| The caster polygon offset | `decomp/wwhd_src/hd/hd_layer_shadow.cpp` ~line 720 (`setShadowDepthBias/…Slope`), `runtime/src/gfx/deko/draw.cpp` (`dkCmdBufSetDepthBias`) |
| The mask's matrices / the warp | `ShadowContext` `mCroppedProjection` +0x284, `mSecondProjection` +0x2C4; the environment `mMatrices` +0x74 |
