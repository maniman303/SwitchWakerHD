# Wind Waker 3D (3DS) HD shadows — deep dive and reimplementation plan for SwitchWakerHD

> Research only, nothing here is implemented. Written before the 2027-01-02 flicker fix: its root-cause
> statements and its port plan are superseded by [shadow-history.md](shadow-history.md) (which also has the
> owner rule that rules out parts of that plan). The current system is [shadow-system.md](shadow-system.md).

Status: analysis only (2027-01-02). Source studied read-only:
`D:\Programowanie\Switch\wind-waker-3d` (EstebanPdN/wind-waker-3d, "Beta-02").
No code copied; this repo's `THIRD_PARTY.md` equivalent there lists no licence for
`Source/render` / `Source/port` (only the decomp CC0, SwitchWaker MIT, Dusklight CC0) —
reimplement the *design and constants*, do not lift code verbatim.

## 0. TL;DR verdict

- The 3DS port's **HD mode** (New 3DS only, off by default) is not a resolution bump of the
  GameCube shadow. It throws the GameCube system away and substitutes a small, fixed-extent,
  texel-snapped, mostly-cached shadow-map system modelled on the Wii U game's light — plus a
  softened version of the GameCube per-actor outline shadows for crisp contact shadows.
- Three properties map directly onto the causes proven in `shadow-history.md`:
  1. **Receivers compare per scene pixel** (PICA200 hardware shadow sampler in every lit
     material). There is no intermediate half-resolution screen mask, no blur chain, and no
     cascade crossfade in mask space — the exact chain measured to move a static shadow's
     50% contour when only the camera turned.
  2. **Static scenery is rendered once and held.** The near map is a cached image, redrawn
     only when the sun turns ≳0.3°, the requested centre leaves a ±0.2·reach hysteresis band,
     or a room appears/disappears. Moving casters are drawn fresh into a copy each step.
     Static world shadows therefore cannot swim frame-to-frame by construction.
  3. **Fixed extent + texel-grid snapping + elevation clamp.** No fitted extents, no
     per-frame crop drift, no grazing-angle Jacobian blow-up (`way.y` clamped to ≤ −0.45).
- It is *not* magic: texels are huge by Switch standards (4.69 world units near, 31.25 far),
  cascade switches are hard per-mesh pops with no blend, the close map redraws every picture,
  and the author's own timing sheet shows HD mode missing his 40%-reserve target in several
  scenes. "Performant on a calculator" is true for *cost*, because the screen is 400×240 and
  the maps are tiny/cached — the design, ported at our resolutions, needs its perf re-proven.
- Wind-animated foliage is **not** solved by this design: moving casters (and the whole close
  map) redraw every step, so canopy texels still change. What it removes is the
  camera/mask-resampling crawl of *static* edges, which is the part we proved is ours to fix.

## 1. What "HD mode" is in wind-waker-3d

`Source/port/include/port/hd.hpp:1`: "the light of the Wii U version, with what a colour
cannot say". HD mode = Wii U palettes/gain/bloom/corners/lamps **and** Wii U-style sun
shadows, on top of GameCube models/textures. Out of scope here except where they touch
shadows: gain in picture alpha (`render.hpp:299-301`), painted vertex AO tints, corner
darkening, bloom, lamps. This doc covers only the two shadow layers.

Enable chain (`hd.cpp:79,157-179,202`): player setting `settings.hd` (default false) +
New 3DS VRAM (`hdReady()`) + packed Wii U palette file (`HDL1`, `Tools/3ds/pack_hd_light.py`)
matching the scene + valid sun vector. Indoor rooms get shadows too (`open` gates only tint
and sky glow, `hd.cpp:189,219`); rooms invalidate the static cache via the `scenery` counter.

## 2. What it replaces: the GameCube system in the 3DS port

The 3DS port has no GX; its `d_drawlist.cpp` is rewritten ("written anew for the port")
preserving the original algorithm/constants, using the PICA stencil ("Marks") instead of
the GC alpha trick. Two shadow types:

- **Real** projected-outline shadows (`dDlst_shadowReal_c`): per-actor, ≤8 slots, casters
  rendered white into a 128×128 cell of a 256×512 silhouette atlas from a light ortho fitted
  to the caster (`casterRadius = casterSize·0.4`, alpha > 64); receiver triangles are
  gathered from BG collision **and the sea**, projected into silhouette UV, stencil-marked,
  then painted black with height fade (0.0007 / 0.00025 per unit). Bilateral quirks: light
  position from nearest light with a "platform cheat" (light forced vertical ≥50 units above
  ground), vector scaled to `casterSize·0.5`.
- **Simple** blob shadows (`dDlst_shadowSimple_c`): ≤128 textured round patches on the floor,
  alpha capped at 64, stencil-counted so overlaps darken equally.

## 3. HD layer A — GPU sun shadow maps (the new system)

All constants are hardcoded in `hd.cpp` / `painter.cpp` (nothing comes from the packed file):

| Map | Centre | Half-extent | Size | Texel (world units) | Redraw policy |
|---|---|---|---|---|---|
| Near (static scenery + combined) | camera (§4) | 1200 (`kReach`) | 512×512 | 4.6875 | still casters cached; redrawn only on settle fail; moving casters drawn per step into a copy |
| Far | same centre/way | 4000 (`kFarReach`) | 256×256 | 31.25 | same caching, deferred one step when near redraws |
| Close | person | 130 (`kClose`) | 128×128 | 2.03125 | redrawn **every** picture, no reuse |

Depth range `kDeep = 6000` both axes for all maps (`painter.cpp:1052`). Sparsity rules:
casters must be opaque and write depth+colour (`painter.cpp:981,1259`); still meshes are
deduped by a 512-entry hash (`painter.cpp:983-993`). In HD mode BG shapes are never
frustum-clipped for shadow purposes (`d_a_bg.cpp:324-329`: "what the picture does not show
can still throw its shadow into it").

Selection is a **hard per-mesh/per-cluster switch, no crossfade** (`painter.cpp:1893`):
close map if the whole mesh lies inside it; else far map iff the mesh is ≥1000 units from
the eye *and* straddles the near map's edge in sun space; else near map. Map borders sample
as lit (bright 1-px rim), so no shadow is invented outside.

Two receiver classes sample *different* targets (`painter.cpp:1530-1535,1386-1394`):
actors sample the **static scenery image directly** (buildings/trees only — cheap, no
dynamic composite needed) or the close map; everything else (ground, rooms) samples the
**dynamic combined target** (static copy + moving casters). Actors that own a Real outline
silhouette are *excluded* from the dynamic cast entirely (`painter.cpp:965-982`, "What has
an outline of its own throws that one, which is much finer") — layer B (§5) is their shadow,
and the `sunlit` flag stops double-darkening where the GPU map already shadows.

Anti-acne: receiver depth biased 2 texels toward the sun (`painter.cpp:1092-1095`), plus a
vertex-shader normal offset of 1.6 texels (`kOutside`, `scene.v.pica:185-187`); the ground
(`sunlit`) path instead offsets depth by 0.0012 (`painter.cpp:1540-1542`).

## 4. Placement stability — `settle()` (the part we care most about)

There is no smoothing, lerp, or temporal accumulation anywhere. Stability is structural:

- Requested centre: `eye − viewForward·960` (0.8·reach ahead of the eye, `hd.cpp:161`),
  recomputed per step. Person for the close map: Link pos +45y if within 500 of the look
  centre, else the look centre (`m_Do_graphic.cpp:791-796`).
- **Hysteresis hold** (`painter.cpp:1020-1047`): keep the cached image while (a) room counter
  unchanged, (b) sun direction turned < 0.3° near / ~0.57° far (`dot > 0.999986 / 0.99995`),
  and (c) requested centre within ±0.2·reach of the kept centre (±240 near, ±800 far).
  Only then recompute. Far redraw is additionally deferred a step behind near redraws
  (`painter.cpp:1080`).
- **Texel snapping**: on recompute, centre x/y (in sun-light right/up axes) are floored to
  whole texels relative to an anchor; the anchor itself re-bases only when the centre moves
  >4·reach (`painter.cpp:1033-1042`, comment: "Whole pixels, so that edges do not swim").
  Depth-axis position is not snapped.
- **Sun elevation clamp**: if `way.y > −0.45`, the horizontal components are rescaled so
  `way.y = −0.45` (`hd.cpp:169-172`). Low sun cannot produce grazing self-shadowing.
- Cached still image freed only after >120 idle pictures with shadows off
  (`painter.cpp:1058-1061`).

Consequence: while walking/turning within the hysteresis band, the static map image is
bit-identical; only the moving-caster layer and the (texel-snapped) projection change.
When the band is exited, the map is redrawn once, snapped — a single step pop, not drift.

## 5. HD layer B — softened Real outline decals (`drawSun`)

HD does **not** delete the GameCube Real shadows; it keeps them for actors and fixes their
draw (`d_drawlist.cpp:1021-1047,1109`):

- `drawSimple()` (all 128 blobs) is never called in HD. Real slots drop from 8 to **6**
  (`kSunnySilhouettes`); cells 6–7 are reused by the GPU close map. (Registration still
  scans 8 slots, so a 7th/8th registrant silently gets no Real shadow — registration-order
  dependent.)
- Light direction: the near-light/tevstr position and 50-unit cheat are computed then
  **overwritten** with the HD sun way (`d_drawlist.cpp:796`); receiver box x/z extent is
  slant-corrected `/max(−lightDir.y, 0.4)` (`:717`). Height fade unchanged. These casters
  are also excluded from the GPU dynamic/close passes (see §3), so there is exactly one
  shadow per actor, from exactly one system.
- Each shadow is painted **4 times** with sub-pixel jitter offsets
  (±0.125…0.375 px scaled by `max(screenPixel, silhouetteTexel)`, `aside():622-630`),
  stencil bit = tap index. Paint is **Multiplied** (destination scaled by source alpha),
  fog forced to white, and strength is per-channel: only the sun's share
  `255·horizon/light` is removed, compounded over the 4 taps (`pow(...,1/4)`), so where the
  GPU map already shadows a pixel (`sunlit` flag) it is not marked/darkened twice.
- `above` tolerance raised 0→1.0 so visible floors slightly above collision still receive.

Why it exists: at 4.69-unit texels the GPU map alone makes Link's contact shadow blobby.
The decal layer restores a crisp actor-shaped shadow on real geometry (stairs, sea).
On Switch our near map can be 4× finer in texel size, so this layer is likely unnecessary —
measure first, add only if contact shadows look floaty.

## 6. Sampling in the scene shader

The painter rewrites every eligible material's `Look` to own the shadow compare — possible
there because it owns the material compiler; we do not (see §9 adaptation). Per fragment
there is **one** unit-0 shadow access: texture kind 2 (PICA shadow compare), hardware
registers `FragmentShadow = 0x3C00`, `Unit0Shadow = 1` written once per picture
(`painter.cpp:175-185`). No mip chain (levels = 1), no multi-tap PCF offsets in painter
code; edge softness is only bilinear filtering of the depth image plus texel size. The
code does not decode `0x3C00`'s fields, so any fixed hardware filter width is unevidenced.

Two rewrite shapes (`painter.cpp:1400-1430,1529-1543,762-839`):

- **`sunlit` surfaces** (single-unit looks, typically ground): unit 0 (the material image)
  moves to unit 1, unit 0 becomes the shadow compare against the dynamic combined target
  (`fixed_.sun`), an appended multiply stage scales colour by the compare result, and the
  sample depth gets an extra −0.0012 bias. Where the map shadows, the outline layer (§5)
  is additionally suppressed for that pixel.
- **Noted surfaces** (materials mixing shadow colour C0 → light colour K0 by a ramp — most
  of the game): sun/air stages are inserted *before* the mix, i.e.
  `result = air·(1−sun) + K0·sun`, where "air" is the horizon/shade colour (per channel,
  actors use their dark colour). The same stage writes the gain share into picture alpha
  for the end-of-scene `brighten()` multiply (the >1.0 Wii U sun strength trick).
  If all three texture units are busy, the fog-ramp unit may be freed to make room
  (fog folds into vertex alpha). Alpha-tested "holed" materials take a halved-colours
  variant with the gain inside the material instead of the alpha note.

Which image unit 0 binds (`painter.cpp:1530-1535`): close map for close meshes; far shade
image when `isAfar`; static scenery shade for actors with a static allocation; otherwise
the dynamic combined target. The scenery *image* view is nearest-filtered (used for the
composite copy), its *shade* view of the same memory is linear — the sampled one is linear.
Vertex shader offsets the sun-space sample point along the surface normal by
1.6 texels-worth (`scene.v.pica:183-187`; `lightPlace1.w`, `painter.cpp:1644-1648`) so
surfaces do not self-shadow; supplied authored normals are used only for static room
meshes lacking them (the experimental, `gHdTry==49`-gated `shadowNormals` path — not
shipping HD behaviour, do not model on it).

Cost details worth copying (§7): the dynamic composite copies the static image and casts
moving casters only inside a camera-visible rectangle (±3 px, `painter.cpp:1143-1196`),
grass `Copies` casters are culled to blades whose translation lies in the visible rect
("Hundreds of blades: only those throw a shadow whose shadow can be seen",
`painter.cpp:1946-1958`), and static shapes are hash-deduped (≤384 entries). Holed
(foliage) casters encode alpha as `4×inverse(alpha)` overwrite (`painter.cpp:936`) — a
coverage-scaled depth, cheap and hole-aware, but per-step animated with the foliage.

## 7. Measured cost (author's own numbers — read before believing "free")

`Documentation/measurements/hd-effect-timings.csv` (New 3DS, 400×240, 60 pictures/s target):

- Case 8210 (sea): HD off GPU mean 5.21 ms → HD on 10.07 ms (peak 11.78), still 59.83 fps.
- Case 8610 (sea rooms, views): GPU mean 8.8–13.3 ms, peaks to 16.9 ms; several samples at
  or past the reserve limit (margin −0.9%…+24%).
- Case 8615 paired on/off (sea): HD roughly doubles GPU mean (9.3→18.5 ms at one point) and
  drops below 60 fps in spots (49–58 fps).
- README is explicit: the 40%-reserve target "still show[s] misses" in HD.

So HD shadows cost ≈ +5–9 ms GPU at 400×240 on a 268 MHz PICA200 — not free, but affordable
because (a) maps are render-once/copy-mostly, (b) one compare tap per pixel in hardware,
(c) no full-screen mask/blur passes. Our budget question is different (720p, 384 MHz
Maxwell-class GPU, already at 30.0 fps with zero headroom at Outset clean): see §9.

## 8. Why the moving staircase should not appear (mapped to our proven causes)

From `shadow-history.md`, two proven mechanisms:

1. **Static-edge crawl from the 640×360 screen mask** (fixed world point, unchanged map
   neighbourhood and depth margin, mask 47.2→99.8 across a camera turn). The 3DS design
   removes the screen-space mask entirely: each scene pixel's shadow comes from one
   hardware depth-compare against a world-locked, texel-snapped map. Camera motion changes
   *which* scene pixel samples a given world texel, but the compare input is world-space;
   there is no sub-resolution grid phase to resample. (Residual: at 400×240 the display
   itself is the grid; on Switch at 720p the same holds if sampling is full-res.)
2. **Per-frame map churn from re-fitting/re-rendering**. The 3DS static layer is an image
   that persists across steps; its texel grid is anchored and its centre hysteresis-held.
   Even the dynamic combined copy starts from that identical image each step. There is no
   equivalent of our cascade crop/side/depth drift because extent is fixed (no fit), centre
   moves in whole texels after a 240-unit dead band, and sun direction is held to 0.3°.

What it does **not** fix:

- **Wind-animated foliage**: moving casters redraw each step (and the close map every
  picture). Canopy shadow edges will still boil as the geometry sways — consistent with our
  idle-vs-walk measurement (57–60 far flips either way). The 3DS port presumably has the
  same behaviour; scope the Switch goal to "static edges stop crawling", not "trees freeze".
- **Cascade border pops**: hard per-mesh near/far switch with bright-rim borders can pop a
  shadow at the boundary; at their texel sizes this is less visible than our crossfade
  drift, but it is a real trade to evaluate at 720p.
- **Actor outline decals** (layer B) are projected on collision triangles and jittered;
  they can still swim with the receiver geometry, mitigated by the 4-tap compounding.

## 9. Reimplementation plan for SwitchWakerHD (prototype before default)

Principle: smallest change that captures the proven mechanisms, behind a new shadow mode —
do not rip out the vanilla chain until the prototype beats it on matched probes + fps.
Proposed mode: add `ShadowMode::k3ds` (`runtime/src/gfx/renderer.h:219`) rather than
replacing New, so Current/New/Off behaviour is untouched while prototyping.

Phase 0 — snapped fixed-extent maps on the existing guest caster path (days, no new passes):
- Keep the game's cascade caster draws (model lists already correct), but in `interp_fx.cpp`
  hooks force, for near+far: fixed half-extents (near ±1200, far ±4000 world units around a
  centre 960 ahead of eye — then tune), sun-axis (mode-2) light view for both layers,
  elevation clamp `way.y ≤ −0.45`, and texel-snapped centre with ±0.2·reach hysteresis and
  0.3° sun hold (reuse the existing grid-anchor/snap machinery from the near fix; New mode
  already snaps cascade 0). Middle cascade: drop it in this mode (near+far only, as 3DS).
- In the mask shader (`shaders_dk.cpp:1502-1524` via `area_sample.h:964`): hard cascade
  switch by view depth (≥1000 and outside near edge → far), single depth-compare tap per
  layer (hardware PCF via the existing deko compare sampler,
  `dk_surfaces.h:58-60,85`), 2-texel depth bias toward sun, normal offset 1.6 texels.
  Disable: footprint kernel, crossfade, receiver-plane Jacobian bias. Keep 640×360 mask
  for this phase to isolate the stability variable cheaply.
- Gate: matched-pose probes (`shadowprobe` camonly/walkpose style) — static-point flips
  must collapse vs New; fps at Outset clean must stay ≥29.5.

Phase 1 — full-res direct mask (the actual staircase fix):
- Replace game mask pass + Gaussian blur + P1 chain in this mode with one full-res
  (1280×720) pass: reconstruct receiver world pos (existing gather), one hardware compare
  per pixel against the selected map, write mask G; materials sample it exactly as today
  (no per-material rewrite — the 3DS per-material compare is unaffordable to replicate
  across every recompiled shader, and unnecessary if the mask is full-res + single-tap).
  This removes the 640 grid and the blur chain in one move; cost is one 720p pass with a
  cheap shader, unlike the measured +11 ms for scaling the *existing* multi-tap chain.
- If a single tap still shimmers at grazing angles, widen only the compare filter
  (hardware PCF 4-tap) before reaching for blur.

Phase 2 — static-cache (only if Phase 0/1 map redraw cost bites):
- Cache near-map image; skip guest caster draws for still content on held frames by
  copying the cached depth image and letting only moving casters paint. In this codebase
  "still" is not directly known at draw level (the 3DS painter owns poses); the practical
  proxy is the existing cascade caster hooks — split casters by whether their model matrix
  changed since the cached frame. This is the most invasive phase; do it only with profile
  evidence. Note the stability win of caching is mostly already obtained by snapping +
  hysteresis in Phase 0 (identical texels ⇒ identical static depth even when redrawn).

Phase 3 — optional layer B (actor contact decals): only if Phase 1 contact shadows look
floaty at our texel sizes. Likely skip.

Explicitly not adopted: 512/256/128 map sizes (texels 4–8× coarser than our near map —
chunky at 720p; cost driver is redraw, not fetch, so 1024/2048 near is affordable),
person close map (our fitted near cascade already covers Link; re-add only if head-shadows-
shoulders detail is missed), Wii U palette/gain machinery (we already run the real Wii U
lighting via recompilation).

Risks / open questions:
- Fixed ±1200 extent vs our fitted near (30…~1000 view depth): at some cameras the fixed
  texel (2400/2048 ≈ 1.17u at 2048²) is finer than fitted; at others coarser. Perf of the
  guest caster draws into a fixed square (more casters in frustum) needs measuring;
  off-screen caster inclusion (`d_a_bg` equivalent) may be needed for correct edges.
- The guest's own mask/cascade state (splits uniform, light buffer) must be fully
  overridden in this mode; any material path that reads the light buffer's other channels
  (AO in R, softness in B) still needs the game chain *or* a stub replacement. Audit
  `rewrite_shadow_area` consumers before disabling the chain.
- Hard cascade switch pops at 720p are unproven either way — probe specifically at the
  near/far boundary (≥1000 units, straddling edge) with static geometry.
- Legal: design reimplementation only (see header).

## 10. Evidence pointers

3DS port: `Documentation/technical/renderer.md:53-62` (summary), `Documentation/explained/07-shadows-with-marks.md`
(GC stencil original), `Source/render/include/render/render.hpp:261-274,297-334` (silhouette
atlas + `Hd` struct), `Source/port/src/hd.cpp` (params), `Source/render/src/painter.cpp`
(settle/cast/sample), `Source/game/src/d/d_drawlist.cpp` (Real/Simple/drawSun),
`Tools/checks/hd_shadows.py` (boundary-seam measurement cases 8605/8610 — they measure
exactly the seam/staircase question on hardware), `Documentation/measurements/hd-effect-timings.csv`.
This repo: `docs/shadow-history.md` (proven causes + probe assets),
`docs/shadow-system.md` (current pipeline), `runtime/src/gfx/area_sample.h:51-64,851-973`,
`runtime/src/gfx/deko/shaders_dk.cpp:1502-1534`, `runtime/src/gfx/deko/dk_surfaces.h:58-85`.
