# Flat/steep-angle shadow shimmer: untested ideas, new directions, results and performance review

Status: **research/planning record (updated 2026-12-28)**. Current reference:
[shadow-system.md](shadow-system.md) (`kTransVersion` 42). This page collects the remaining
flat/steep-angle ideas, checks each against **measured results and industry-standard
practice**, and rejects ideas whose cost would threaten the 30 fps / 1280x720 / stock-clock
target.

**P0 implementation status (2026-12-28):** NEW-1 analytic receiver-plane footprint, NEW-2/3
fixed map-axis bounded kernel (line 8/12 taps, compact 3x3/4x4 grid), and NEW-4 per-tap
receiver bias are implemented under Dev **Shadow stability improvements** and gated as one
group by a single Dev A/B toggle, **Shadow P0: flat-angle stability** (`switchShadowP0`, on by
default, saved, inert while stability is off); live `raw shadowp0 [0|1]`. One toggle per
priority group (P1, P2, ... added the same way when implemented). Console deploy `crc32 ok`;
P0 toggle tested live (0 failed shaders, mask variant compiled once); mask with P0 on `40540
bytes`; stability-off old path still works. Offline DKSH/UAM compile of the P0 on/off
variants 0 failures; `area_sample: ok`, `shadow_crop: ok`; reference perf lava 28.25 /
windfall 30.00 / dragonroost 29.80 fps at stock clocks, Outset village 28.74 fps. P0.1
branch/footprint evaluation used device logs/config plus `shadowtrace` matrix capture instead
of a throwaway GPU readback probe. Player visual approval of the flat/90° result is pending.

**Current status and next ideas (2026-12-29):**
- **On by default now:** P1 final-resolution mask chain (scales the 160x90/320x180 downsample
  levels to 2x; materials sample 640x360; Outset village 27.92 -> 27.80 fps, -0.4%, GPU
  ~25.6 -> ~26.8 ms); far-cascade side hold (rotation-invariant diameter ladder + host-grid
  anchor); D16 depth-translation snap (`shadow_crop_snap_depth_translation`, `2/65535` clip z)
  on all cascades; wide shadow lookup kernel footprint-eigen-axis (player confirmed this
  improved the moving teeth); **middle/far normal-blur boost** (`kShadowCoarseStrength = 1.5`,
  same tap count: coarse strength 1.0 -> 1.5 at 1024 and 1.25 -> 1.875 at 2048, width capped
  at taps+1; near cascade unchanged; deployed, visual check pending).
- **Tried and reverted (2026-12-29):** extended bounded footprint tier (`16x4`/`20x4` + true
  Jacobian clamp): no visual improvement; reverted for its extra compares. P2 median mask
  filter (separable 5-tap median blended 50% into the 448 mask Gaussian G): no visual
  improvement; reverted.
- **Ruled out by trace/AB:** x/y crop side/scale/origin drift, far live side, depth
  quantization phase, 960x540 post buffer / mask-chain downsample, receiver normal offset,
  fixed-box-only changes. Standing vs walking trace: projections x/y and held sides matched
  once far hold + depth snap landed; remaining artifact is shadow-map sampling.
- **Working root cause:** anisotropic minification aliasing of the binary D16 compare map.
  deko3d compare samplers get no hardware anisotropic filtering (`maxAnisotropy` is excluded
  for compare in `descriptors.cpp`) and the shadow map has one mip. The software kernel is
  capped at ~9/13 texels major support (12 taps near 2048, 8 taps middle/far 1024, spacing
  <= 1 texel, 2 minor rows); grazing footprints can exceed that, so moving edges crawl.
- **Next levers, in order:** (1) player check + stock-clock perf toggle of the eigen-axis
  kernel; (2) if residual at extreme grazing, raise bounded tap support for large smax
  (e.g. near 16/20 taps or 4 minor rows, spacing <= 1) only for pixels over the current cap,
  measure perf; (3) prefiltered shadow visibility/coverage mip or VSM/ESM fallback (compare
  sampler one mip/no aniso; extra target/pass/bandwidth, perf-gated); (4) if movement is
  still tied to moving caster silhouettes (Link), caster-side coverage/alpha or sub-texel
  edge-fit PCF. Temporal accumulation remains rejected for ghosting/cost.

**P1 result: FAILED and reverted (2026-12-28).** The whole P1 group (NEW-6 near fixed axes,
PREP-2 rectangular crop, PREP-1 middle/far 2x, NEW-7 weighted plane-fit normal, PREP-9 alpha
bias, PREP-13 split/cull alignment, PREP-14 split hold) was built, deployed and reverted
after the player judged that it made the flat/right-angle shadow waves visibly **worse**.
The working tree was restored to the P0 baseline (`2c8d5747`, `kTransVersion` 42) and that
build redeployed (Outset village 28.58 fps, stock clocks). P1 performance was not the problem
(Outset 28.33 fps on vs 28.52 off, within noise); the visual effect was. No single P1 item was
isolated, so this is a group failure. Most likely contributors: PREP-1 middle/far 2x and
PREP-2 tighter rectangular crop both **increase shadow-map texels per 960x540 mask pixel**,
while the fixed 5-texel box/2048 filter config does not keep world-space filter support
constant, so mask undersampling/moire beats grow; PREP-13 also removed the existing blended
split/fade interpolation, which can reopen seam band motion. Lesson: stop tuning resolution,
crop and kernel branches before proving the sampling path itself.

**P1 replacement (2026-12-29): final-resolution shadow mask chain, on by default.** The
`fullmask` idea is isolated as Dev **Shadow P1: final-resolution mask chain**
(`switchShadowP1Mask`, **on by default**, saved, inert while **Shadow stability
improvements** is off; debug server `shadowp1 [0|1]`). At the port's fixed 720p guest target
set the actual sun-shadow mask chain is RGBA8 (format 0x1A) **640x360** primary/temp,
**320x180** half (sampled by lit materials) and **160x90** quarter; the earlier `fullmask`
diagnostic matched 960x540/480x270/240x135 RGB10A2 **post-processing** surfaces, not the
shadow mask. Rendering the whole chain at 2x (primary 1280x720) failed the stock-clock perf
gate hard (Dragon Roost 29.91 -> 20.49 fps, Outset village 28.38 -> 20.44 fps, GPU ~24 ->
~48 ms), so instead P1 keeps the primary 640x360 pass and scales only the two small
downsample levels (160x90/320x180) by 2x: the mask level lit materials sample becomes
640x360 instead of 320x180, removing the coarsest 4x screen-grid stair steps at a small
fill cost. Stock-clock in-boot toggle at Outset village (`outset_village`, 600 frames,
ABBA x2): 27.92 -> 27.80 fps (-0.12 +-0.05, -0.4%), GPU ~25.6 -> ~26.8 ms; the three
surfaces scaled are 160x90 -> 320x180 (two) and 320x180 -> 640x360 (final). Player visual
check pending. The old `switchShadowP1` key from the reverted group remains inert and is not
read. Only the diagnostic switches `normaloff` and `noblur` remain (renumbered bits 0 and 1).

**Revised root-cause hypothesis (2026-12-28): the two-stage screen-space mask is the
specific implementation problem.** Most games sample/filter shadow maps at full output
resolution in lighting. WWHD instead:

1. renders a separate **960x540 sun-shadow mask** (3/4 of 1280x720; fixed screen grid) from
   depth-reconstructed receiver positions and normals, hard-selecting one of three cascades
   per mask pixel;
2. evaluates shadow visibility with a **binary hardware depth compare** (linear 2x2 PCF only,
   one map mip, no minification/mip/aniso), then
3. **blurs that mask in screen space** (3-tap Gaussian + half/quarter-resolution chain) and
   bilinearly samples it in every lit material.

A world-space shadow edge is therefore resampled through a fixed lower-resolution screen
lattice before lighting. On face-on/right-angle surfaces the edge is sharp and isotropic;
as the camera moves, the edge sweeps across shadow-map texels under that coarser grid. When
the shadow-map texel footprint per mask pixel exceeds the PCF support (or crosses any fixed
box/threshold), the binary compare produces a low-frequency moire beat: multi-pixel bumps and
waves that move with distance/angle. **Raising map resolution/tightening crop (P1) makes the
footprint in map texels larger and worsens the beat; lowering resolution (Fast) worsens the
staircase; both are symptoms of the same mask-grid/filter resampling mismatch.** P0 changed
kernel shape and bias but kept the 960x540 mask lattice and blur chain, so it could not remove
the waves. Secondary mechanisms inside the same path: the large receiver normal offset
`20*(1-|N.L|)^9` from a depth-reconstructed normal (up to 20 world units, several shadow
texels on face-on/right-angle ground where depth gradients are small and quantization noise
dominates); and the extra blur/shrink/enlarge screen-space chain.

**New diagnostic order (test these one at a time before writing another fix group):**

1. **Full-resolution mask:** render the sun mask at 1280x720 (match scene depth) with the
   current filter unchanged. If the waves vanish, the 3/4-resolution mask lattice is the
   root cause; profile the mask cost first (NEW-5 was parked as P2 perf-gated).
2. **Mask-chain bypass:** disable the primary 3-tap/half/quarter blur+upscale and sample the
   mask at its own grid; if the artifact changes strongly, the screen-space mask chain is
   participating, not just the shadow-map lookup.
3. **Normal-offset ablation:** zero the `20*(1-|N.L|)^9` receiver shift (or replace the
   depth-reconstructed normal with an analytic receiver-plane normal) only in the mask. If
   face-on/right-angle waves disappear, the receiver normal-offset is the root cause.
4. **World-scale filter invariance:** use one continuous tap pattern whose support is fixed
   in world/mask-pixel footprint units, independent of map resolution, with no smax branch
   thresholds. Compare 1024 vs 2048 maps: if 2048 then helps instead of hurting, the branch/
   texel-support mismatch was driving P1's regression.
5. **Direct shadow sampling fallback:** if 1-3 confirm the mask stage, consider having
   materials sample the cascades directly at full screen resolution (what standard engines
   do), or a prefiltered visibility map (VSM/EVSM/coverage pyramid) to remove binary-compare
   aliasing; both are larger changes and perf-gated.

**Diagnostic build (2026-12-28, player is the visual comparator):** two isolation switches
remain live in the Dev tab behind **Show developer options** under **Shadow wave diagnostics
(not saved)**, and over the debug server as `raw shadowdiag [normal|noblur] [0|1]`:
- **normaloff:** mask rewrite replaces `PV0ix = float20 * R2i.w` with `PV0ix = 0` (source
  `PV0ix = 0;`, keeps the B softness term);
- **noblur:** the mask's 3-tap Gaussian (PS 448, 44B3AB00/44B39A00) returns its center tap
  (`passPixelColor0 = R1f;`). The shrink/enlarge copy remains.
The **fullmask** diagnostic became the off-by-default P1 A/B option above (2026-12-29). The earlier
**nobox** (no fixed filter boxes), **nearfixed** (near cascade world-fixed light axes) and
**map2x** (middle/far shadow maps 2x) diagnostics were removed (2026-12-28): the player
reported no visible effect from any of them. Both remaining switches default off, are not
saved, and recompile only their mask/Gaussian variant on first use. Toggle one at a time at
the failing view and report which one changes the artifact.

**Player observation (2026-12-28): camera pitch is the dominant variable.** The same shadow,
distance and Link path shows little or no jagged/staircased edge when the camera is as
top-down as the game allows, but much more visible staircasing at the same distance when the
camera is lowered (grazing view of the ground). The question is why other games do not show
this, and whether the port's rendering has a general steep-angle problem beyond shadows.

**Why camera pitch dominates (code review, 2026-12-28):**

1. **Screen footprint of the shadow map grows and becomes anisotropic at grazing view.**
   The receiver pixel's shadow-UV Jacobian `J = mapPixels * d(shadowUV)/d(screen pixel)` has
   singular values `smax/smin`. Top-down ground gives roughly 1:1 (`smax ~ 1`), where the
   game's hardware 2x2 bilinear compare and mask blur cover the texel grid. Lowering the
   camera to look along the ground stretches one screen pixel over many shadow-map texels
   along the view direction while changing little across it. The game's compare sampler is
   D16, one mip, no anisotropic filtering (`descriptors.cpp` disables anisotropy for compare
   samplers). The port's bounded PCF boxes (3x3/5-texel) and 8/12-tap fixed kernels are
   capped (`simax` support ~9/13 texels), and the P0 fixed map-axis kernel filters along U/V
   rather than the rotated footprint axis, so large/diagonal grazing footprints alias. At
   the same time, close low-camera ground can be in the **magnified** regime (one shadow
   texel covers several screen pixels, especially near cascade at ~0.46x0.23 world/texel),
   so the rasterised silhouette is a multi-pixel staircase that box5 only softens.
2. **WWHD's unique screen-space mask chain quantises the result on a coarse screen grid.**
   The sun shadow is not evaluated in the lit materials. A 640x360 prepass builds the mask
   over a 1280x720 depth buffer, then the game blurs it in place, shrinks to 160x90,
   blurs again and enlarges to 320x180; lit materials sample that half/quarter chain (the
   960x540 figures in older notes are the 1080p initial target set the port rebuilds to
   720p before the first frame). At a low camera the ground shadow edge is foreshortened
   into a shallow near-horizontal line on screen; the coarse mask lattice and its blur turn
   the aliased edge into long stair steps. The full-resolution mask (P1, mask chain at
   1280x720/640x360/320x180) and `noblur` exposing the raw staircase show this stage
   participates; `normaloff` being neutral says the receiver normal offset is not the driver.
3. **Other games differ in exactly these stages.** Standard shadow paths evaluate the
   shadow-map lookup per final output pixel (or a full-resolution shadow buffer), use
   full-res/deferred lighting, and filter shadow maps with a screen-footprint-aware
   anisotropic kernel or a prefiltered representation (VSM/ESM/PCSS/mip chain); they also
   spend far more texels near the camera (tight cascades, 4 cascades, high-res near map,
   screen-space contact shadows) and use temporal accumulation. WWHD instead keeps a single
   1024-class D16 map per cascade (port: near 2048 original, middle/far 1024), a fixed
   5-texel PCF, and a 3/4-res screen mask downsampled to 3/8-res for materials. The port's
   renderer is not otherwise showing a general steep-angle bug: ordinary scene materials
   use perspective-correct textures with mipmaps (optional anisotropic filtering, default
   1x as the game drew it); the shadow path is the one with a resolution/filtering deficit
   whose screen footprint is view-angle dependent. If ground textures also alias at low
   camera, test Picture > Anisotropic filtering (2x/4x/8x) separately; that is the scene
   texture filter, not this shadow artifact.
   The removed diagnostics match this: `map2x` (middle/far maps 2x) did nothing at the
   tested view (near cascade already 2048 or the screen mask chain dominates), `nearfixed`
   did nothing (map orientation does not change texel world size), and `nobox` did nothing
   (the fixed box was not the limiter there).

**Anisotropic filter cause (2026-12-29): the P0 wide kernel was the remaining anti-aliasing
bug.** At grazing angles the shadow-map footprint is anisotropic and usually diagonal in
map UV. The P0 fixed map-axis wide kernel used U/V extents (`eu`,`ev`) and, when both
exceeded 2 texels (any diagonal footprint), selected a 3x3/4x4 grid whose per-axis spacing
was clamped to 1 texel: only ~5 texels of support regardless of footprint size, and along
map axes instead of the footprint's major eigenvector. Every moving shadow edge therefore
undersampled its own footprint and its steps crawled like a chainsaw chain; the deko3d
compare sampler also has no hardware anisotropic filtering (maxAnisotropy is excluded for
compare samplers) and the shadow map has one mip. Fix (2026-12-29): the wide kernel now
always uses the footprint's major/minor eigen-axis with spacing `<=1` and support tied to
`smax/smin` (analytic receiver-plane derivatives stay on under P0); the fixed 5-texel box
still covers small footprints. This is a real anti-aliasing fix, not a map-state hold.

**Movement clue (2026-12-29): the staircase moves only while the player moves, and is
stable when standing.** That points at a continuously changing crop/map state rather than
the mask chain: the far/actor cascade (view 2) was the one cascade whose crop side stayed
the live game `mDiameter` (near and middle already hold theirs), so walking changed the
camera boom/height/far split and re-rasterised the far map at a new texel scale every frame,
making its staircase crawl like a chainsaw chain even for static casters. Fixed under the
stability switch (2026-12-29): far now uses the same rotation-invariant diameter ladder hold
(`shadow_crop_apply`) and host-grid anchor/snap as middle, with coverage margin;
`shadow_crop.h`/`interp_fx.cpp` `hook_027C8270` far branch. The old `fullmask`/P1 mask-chain
work did not affect this because the mask chain was not the moving state.
Follow-up trace during an automated 2 s walk (2026-12-29): all three cascades' x/y side,
scale and whole-texel origin matched; the far side hold worked, but the depth projection
translation `cp[11]` changed continuously every step (~3-6 D16 LSB per step). The x/y grid
is world-locked, but the D16 depth grid was not: every caster texel's stored D16 depth
re-rounded at a moving phase as the player walked, moving the compare contour (shadow edge
teeth) while the camera translated. Fix: `shadow_crop_snap_depth_translation` snaps the
depth projection translation to whole normalized-depth steps (`2/65535` clip z) for all three
cascades (near manual z patch and mode-2 `shadow_crop_patch_projection`), keeping the D16
depth grid world-fixed like the x/y host-texel grid. Zero GPU cost.

Scope: **when the shadow-receiving surface is seen at a shallow/grazing camera angle (low
camera), the shadow edges stair-step and shimmer, especially while the player moves; the same
shadow seen top-down has minimal staircasing.** See §2 for the face-on vs grazing geometry
definitions.

Related pages: [shadow-stabilization-plan.md](shadow-stabilization-plan.md) (active gate plan),
[shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) (crop/hold/grid/
bias history), [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md)
(receiver center-depth/normal fix), [shadow-far-edge-waves.md](shadow-far-edge-waves.md)
(grazing footprint trace/filter experiments/fallback), [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md)
(original pipeline/source review/open questions), [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md)
(close-ground magnification/N1-N10/dynamic near), [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md)
(near gradient blur design/dynamic resolution interaction), [shadow-near-middle-detail.md](shadow-near-middle-detail.md)
(near/middle detail mismatch A-G), [shadow-near-middle-implementation.md](shadow-near-middle-implementation.md)
(crossfade implementation/split bug/bias), [shadow-middle-far-handoff.md](shadow-middle-far-handoff.md)
(middle/far handoff/crossfade failure/far alignment), [shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md)
(removed modes/Low history/distance warp), [shadow-multipass-rewrite.md](shadow-multipass-rewrite.md)
(removed four-cascade plan).

> **Test-scene/tooling rules:** Outset village/beach save (trees, bushes, rocks, sloped/flat
> ground, town silhouettes), both TV and GamePad contexts where possible, no sea/title saves.
> Agents must not take/inspect screenshots; use logs, `shadowtrace` rows, counters and numeric
> checks; ask the player to confirm appearance. Every stability change goes behind Dev **Shadow
> stability improvements** (or a new Dev A/B only if it must be tested separately); continuity
> changes behind **Consistent shadow detail**. No new player-facing option; fresh-install
> defaults unchanged. Stock clocks (CPU 1020 MHz, GPU 384 MHz, memory 1331 MHz); any GPU/fill/
> tap change needs `perf_test.py` at stock clocks (verdict lines as printed; never call a
> difference inside the interval a gain/loss) and the `[dk] clocks` line checked.

---

## 1. Current state after the latest commits

Recent work (`79ad3cd` → `df12cfd` → `c47dda0e` → `1f38d9d7` → `2ce4df02` → `4422caf7` →
`78092bbf` → `00d52dde` → `250798f4`) fixed **map-state drift**, the main **screen-fixed
receiver error**, and stabilised the lookup for thin moving casters:

| Area | Current shipped behaviour (stability + consistent detail on) |
|---|---|
| Addresses | 3-cascade Default layout; near mode 1 (rect fit), middle/far mode 2 (square crop). |
| Resolution | Static near-only 2x at Original: allocation 2048 image, near 2048, middle/far 1024 sub-rect. High all 2048, Fast near 1024/mid-far 512. |
| Crop geometry | Mode-2 side = full-slice 3D diameter × 1.06, held 8-step ladder (1.25 headroom, 45-step window); near mode-1 x/y extents held (1.0 headroom); depth spans held on diameter need (1.5 headroom, 90-step window); centres world-fixed host-grid anchored/snapped. Far keeps game side, full-slice centre + held depth span. |
| Caster bias | Fixed world-space constant reference (`kShadowBiasReferenceSpan = 790`) under stability; slope geometry-derived (`nearPixels/1024`, middle side ratio × `basePixels/1024`); far uses middle's normalized scale; receiver-plane bias 2-LSB D16 floor. |
| Mask receiver | `rewrite_shadow_receiver` (stability): 3x3 `texelFetch` center-bilinear receiver depth from scene depth + rebuilt center normal (fixes 960x540 mask vs 1280x720 depth 4/3-grid corner/center mismatch). |
| Mask filter | Fixed 3x3-tap / 5-texel tent `wwhdShadowBox5` for **near/middle**, `smax <= 4`, blended to footprint kernel over 4..5. Far fixed 3x3-host-texel box (`wwhdShadowBox`, 4 bilinear compares) for `smax <= 2.5`, blended over 2.5..3.5. Above (near/middle `smax > 4..5`, far `> 2.5..3.5`) the **footprint eigen-axis kernel** runs (analytic receiver-plane footprint, taps along major eigenvector, width `2 + strength*(smax-2)`, optional minor rows; fixed map-axis grid removed 2026-12-29). |
| Duplicate compare | Equal dithered UVs (`mNoiseWidth` measured **0** console) reuse first filtered result. |
| Cascades | 60 fps blended passes interpolate splits/fades; `shadow_uniform()` enables near/middle crossfade (±10% split 1), far world/extra caster lists, far bias alignment, receiver bias; middle/far mask crossfade **disabled** (`farCrossfade = 0`). |
| Mask chain | Guest 960x540 mask → 3-tap screen Gaussian → half-res shrink/blur/enlarge (240x135/480x270). Depth-aware `shadow_edges`/`shadow_rims` twins in `area_sample.h` are Vulkan-only, not deko/Switch. |

Latest commit's remaining follow-up: thin animated palm/grass shadows still changing with
animation is the caster-rasterisation/alpha-coverage component, separate from lookup kernel
([shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md) §5).

---

## 2. Problem geometry and remaining mechanisms

"Surface ~90° to camera lens" is read as **face-on/flat-to-camera** (surface plane roughly
perpendicular to view ray, view incidence ≈ 90°, normal nearly parallel to optical axis), e.g.
looking down at horizontal ground with the shadow spread flat across screen. The opposite
**grazing/edge-on** case (surface nearly parallel to view ray, incidence ≈ 0°, footprint
strongly anisotropic) is included because most kernel/footprint ideas apply to both ends and
shimmer moves between them as camera pitches.

Why flat-face shimmer remains with a stable map:

1. **Kernel branch/regime crossings.** Fixed `box5` covers near/middle only `smax <= 4`; far
   only `smax <= 2.5`. Flat ground at distance/grazing gains footprint `smax` and crosses into
   the eigen-axis footprint kernel and blend bands (`4..5` near/middle, `2.5..3.5` far); moving
   camera changes kernel width/orientation every frame.
2. **Footprint is a 2x2-quad derivative.** `dFdx/dFdy(baseUv)` is piecewise constant per 2x2
   quad, jumps at quad boundaries/silhouettes (column clamp); moving edge sweeps across blocky
   derivative field.
3. **Screen-fixed mask sampling.** Mask 960x540 over 1280x720 depth; receiver center/bilinear
   fixed depth corner mismatch, but shadow result still evaluated 3/4 grid then blurred/shrunk/
   enlarged screen space; moving world edge beats with mask pixels/blur chain.
4. **Near-cascade map orientation still turns with camera.** Near mode 1
   `aglShadowGetProjectionWithView` → `applyWithReference` (up = camera view forward); held
   extents/translation/depth stop size drift, but camera turns re-rasterise near map on rotated
   orientation. Documented known limit.
5. **Bias radius jumps/clamp at kernel transitions.** `wwhdShadowReceiverBias` subtracts
   `min((|gu|+|gv|)*radius + floor, 0.005)`; radius changes stepwise with branch (`1.0/1.5`,
   `2.0` box5, `0.5*W` footprint); compare depth shifts at boundary; `0.005` clamp can saturate
   at grazing/large slope.
6. **Thin/sub-texel caster rasterisation.** Grass/palm/twig alpha-tested silhouettes binary in
   map; texels flicker in/out with map grid phase/animation; box5 removes rotating-kernel part
   only for covered regimes.
7. **Resolution/footprint limit.** Middle/far 1024 effective; ablation noted `middle-2x` helped
   **top-down** view only → flat-face detail limited by coarse layer resolution, not only
   receiver grid.

**Performance context to keep in mind:** the mask is a 960x540 full-screen pass with up to
9 bilinear depth compares per lookup (box5) and sometimes 2 compares (duplicate reuse only when
`mNoiseWidth=0`); the shadow pass is a large fixed GPU cost (~0.8-1.5 ms at Default in older
profiles, clear ~0.8-0.9 ms at 2048); shadow casts are ~66% of all draws in busy views and over
half typical frame, and CPU draw submission is a known bottleneck (see
[shadow-system.md](shadow-system.md) §3.1). Ideas that add mask taps/rays, extra passes/targets,
extra shadow draws, memory bandwidth or full-resolution masks are therefore
**performance-gated first**, even if
visually standard. Cheapest lever is ALU/CPU-first, bounded taps, no unbounded loops, no extra
draws/passes.

---

## 3. Industry-standard comparison (what is proven vs what this port can afford)

| Industry standard technique | Evidence / typical result | Port status | Verdict for this port |
|---|---|---|---|
| Stable CSM fit + texel-grid snapping + held cascade extents | Standard CSM stabilisation; removes crawling/resampling; proven by traces | Crop side/depth/near extents held, host-texel origin snap, near grid snap; receiver center-depth/normal fix; box5 | **Keep; already done.** Further gains from ALU/CPU ideas below, not more hold tweaks |
| Fixed small PCF kernel (view-independent) | Standard hardware PCF; fixed box/tent removes rotating-kernel shimmer; near sharpness preserved by small support | `wwhdShadowBox5` near/middle <=4, fixed 3x3 far <=2.5, duplicate-compare reuse | **Keep + complete bounded coverage.** Tap cost already paid; any increase must be measured |
| Footprint/analytic filter | Bespoke analytic footprint is cheaper/cleaner than screen-derivative SVD; standard engines often use fixed taps+LOD instead | Current footprint kernel uses SVD/dFdx/dFdy; ALU-only analytic replacement proposed NEW-1 | **Good cheap direction**; no extra texture reads |
| Cascade crossfade/blend | Standard CSM blend at split; near/middle done; far blend failed here because maps had different casters/crop/bias | Near/middle crossfade 10%; far crossfade disabled; far content/bias alignment partially landed | **Near/middle done.** Far blend only after full alignment; re-test later, risk of wall sliding |
| Prefiltered shadow maps / min-max/coverage mips / VSM/ESM/MSM | Industry standard for soft/LOD shadows but needs mip/pass/target, bleeding tuning and bandwidth; compare sampler here has 1 mip and no anisotropy | Not implemented; fallback in plan Gate 7 (PREP-7/PREP-8) | **Not first-line; likely too expensive** (extra pass/target/bandwidth/bleeding); only if fixed taps fail and perf budget measured |
| PCSS (blocker search + variable Poisson taps) | High-quality soft shadows in PC games; expensive variable taps/bandwidth; hardware compare sampler cannot do variable PCSS cheaply | Not proposed; one fixed sample/low-map architecture | **Reject for Switch 30 fps**; would tank mask/pass cost |
| Temporal shadow/TAA accumulation | Modern engines use temporal denoise/reprojection; needs motion vectors/history; ghosting on moving foliage/cuts/30-60fps interpolation; history cost | Not available in mask path; already rejected N10 | **Reject**; ghosting + cost/interp conflicts |
| Screen-space contact shadows/ray-marched near shadow | Standard complement for crisp near visible casters; cost scales ray steps/resolution; misses off-screen/alpha cutouts; bleeding/halos | Not implemented (PREP-17) | **Complement only; perf-gated**, restrict to near band/low steps; not primary fix |
| Adaptive cascade resolution / selective detail (middle 2x, near 4x, detail map) | Standard cascade resolution trade; memory already allocated for 2048 array at Original; extra fill cost real | Static near-only 2x shipped; ablation `middle-2x` helped top-down; selective middle 2x not shipped (PREP-1) | **Good result but perf-gated** (middle fill + filter config); near 4x/detail map heavy (+16x fill, 32 MiB) not first |
| Rectangular crop / tighter projection | Standard density gain without GPU cost | Mode-1 near is rectangle; mode-2 middle/far still square diameter; N2 unshipped | **Zero-GPU win; worth doing** (PREP-2) |
| Alpha-test coverage / conservative rasterisation / alpha-to-coverage | Standard foliage shadow stability; moderate raster cost; changes shadow thickness/shape | Not implemented (PREP-9) | **Targeted P1/P2**; measure cost on alpha-tested foliage, not global |
| Fixed cascade layout / fourth cascade | CSM 3-4 cascades standard in games; here extra world pass adds CPU draw submission (~shadow draws already over half) and far-seam/renderer risk | 3 cascades fixed by game; G1/G2 removed previously (PREP-11) | **High perf risk; fallback only** after measuring CPU/draw budget |
| Perspective/trapezoidal shadow maps (PSM/TSM/LiSPSM) | Legacy techniques largely superseded by CSM/VSM; caster clipping/projection aliasing/seams; large projection/cull/bias rewrite | Not implemented; research note only (PREP-21) | **Reject** for this port |
| Coverage/MSAA shadow map | ~2x resolution effect at 4x storage/fetches; dominated by real resolution; hardware compare limits | Not implemented (PREP-8) | **Reject**; worse than resolution; cost high |
| Sub-texel edge reconstruction/edge-fit PCF | Research-grade, not common shipping engine technique; 9-16 compares on magnified pixels | Not implemented (PREP-3) | **Low priority / perf-gated prototype**; only if resolution capped and cheaper fixes fail |
| Full-resolution mask | Industry usually renders shadow masks at lower res + bilateral/temporal upsample; full res multiplies tap-heavy mask cost | Mask 960x540 over 1280x720; full-res not implemented (NEW-5) | **Perf-risky (1.78x mask pixels × existing taps); P2 only after measuring mask cost** |
| Analytic receiver bias / smooth normal fit | Robust receiver math, cheap ALU; not a performance problem | Receiver center-depth/normal fix shipped; per-tap bias and weighted normal fit proposed NEW-4/NEW-7 | **Safe cheap polish**; keep behind existing option |

---

## 4. Prepared-but-untested / unshipped ideas (with results + performance verdict)

All were documented/proposed before; status below is the review verdict for the flat/90° case.
`Perf` states expected cost and whether it can tank the 30 fps target.

| ID | Prepared idea | Source (current doc) | Result / industry comparison | Performance + verdict |
|---|---|---|---|---|
| PREP-1 | **Selective middle/far 2x resolution** (per-layer in existing 2048 allocation) | [shadow-near-middle-detail.md](shadow-near-middle-detail.md) §4.3 F2; [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4a.6 | Ablation: middle-2x helped top-down/flat view only; directly addresses flat coarse-layer detail. Standard adaptive cascade resolution. | Middle/far fill rises to 4x pixels; memory already allocated at Original (24 MiB); filter config/variant key + bias width plumbing; **P1 perf-gated** with `perf_test.py`; do not ship unconditionally without measurement |
| PREP-2 | **Rectangular mode-2 crop with per-axis held extents** (N2) | [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4 N2; [shadow-near-middle-detail.md](shadow-near-middle-detail.md) §4.1 A1/A2 | Zero-GPU density ~1.1-1.3x linear middle/far; directly reduces flat texel size; near already per-axis. Standard tighter projection. | CPU few floats; must use rotation-invariant per-axis bound/headroom to avoid yaw churn; **cheap P1, good result** |
| PREP-3 | **Sub-texel silhouette reconstruction / edge-fit PCF** (N3) | [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4 N3 | Direct attack on binary map staircase on magnified/flat ground without map memory; nonstandard research; foliage/corner ambiguity; fail-closed needed. | 9-16 compares on magnified near pixels, likely large screen share; **P2 perf-gated**; do not ship globally |
| PREP-4 | **Near gradient blur** (per-pixel `smin` ramp, compact 2D kernel, layer 0) | [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md) §3.1/5.1/7.2 | **Already prototyped and removed**: not visibly effective even strengthened 4x4/1024-reference/edge fade; static near-only 2x worked better. Design remains but result negative on old build; do not repeat without new evidence. | 4-9 compares per blurred near pixel, twice compares; **closed/P3**; would add cost without proven result |
| PREP-5 | **Near 4x map or separate near detail map** (N1b) | [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4 N1/§4a.3/§5 | More near texels for close flat ground; 4x near = 16x fill and 32 MiB; detail map needs 4th pass/sampler; heavy. | **Perf risk high**; P2 only if selective 2x insufficient and perf budget exists; don't make unconditional |
| PREP-6 | **Dynamic near resolution trigger + hysteresis/dwell** (camera height/pitch) | [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4a.4; [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md) §6.4 | Mostly perf saver for static near-only 2x already shipped; not a direct flat shimmer fix; thresholds unmeasured; transition pop. | CPU negligible; variant/padding complexity; **P3/perf-only**, not stability priority |
| PREP-7 | **Shadow-map LOD / prefiltered visibility fallback** (min/max or coverage pyramid; no hardware compare mip/aniso) | [shadow-stabilization-plan.md](shadow-stabilization-plan.md) Gate 7; [shadow-far-edge-waves.md](shadow-far-edge-waves.md) §3 B; [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) §8.5 | Industry standard fallback for extreme footprints; needs prefilter data, thin-caster bleed; compare sampler one mip/no anisotropy. | Extra target/pyramid/pass + bandwidth every frame (animated casters); **P2 long-term perf-gated**, not first-line |
| PREP-8 | **VSM / EVSM / MSM prefiltered visibility** (N6; N5 coverage/MSAA) | [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4 N6/N5 | Continuous filtered visibility removes staircase; light bleeding/thin foliage/extra float target/pass; N5 4x storage/fetches dominated by resolution. | **Heavy GPU/memory/bandwidth; P3 fallback only / effectively reject for 30 fps** |
| PREP-9 | **Alpha-test / coverage preservation for foliage casters** (F3) | [shadow-near-middle-detail.md](shadow-near-middle-detail.md) §4.3 F3; [shadow-pivot-implementation-plan.md](shadow-pivot-implementation-plan.md) §5 | Targets remaining palm/grass/twig binary cutout change; standard conservative coverage but changes thickness/shape; needs foliage A/B. | Threshold bias/conservative raster small-moderate raster cost; **P1/P2 targeted**, not global; measure foliage view |
| PREP-10 | **World-fixed near-cascade light axes** (documented limit) | [shadow-system.md](shadow-system.md) §4 known limits | Near mode-1 axes rotate with camera view; held extents don't stop rotation re-rasterisation during turns; likely movement-locked flat/foliage shimmer. New detailed as NEW-6. | CPU-only, same draws; coverage/cull validation; **P1 (expanded NEW-6)** |
| PREP-11 | **3rd world cascade / 4 cascades** (G1/G2) | [shadow-near-middle-detail.md](shadow-near-middle-detail.md) §4.4 G1/G2; [shadow-multipass-rewrite.md](shadow-multipass-rewrite.md) | Geometric splits ~1.8x ratio reduce middle/far density mismatch; but extra world draws; CPU draw submission is bottleneck and shadow casts ~66% draws. | **High perf risk (extra shadow pass/draws); P3 fallback only**, only if CPU-bound budget proven |
| PREP-12 | **Depth-dependent angular detail floor/blur at near→middle seam** (E2) | [shadow-near-middle-detail.md](shadow-near-middle-detail.md) §4.2 E2 | Hides sharpness mismatch at seam; deliberately reduces near detail; not a flat-face shimmer fix alone. | Extra taps, loses sharpness; **P3/reject as primary** |
| PREP-13 | **60 fps split/cull alignment** (S7) | [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) M7/S7; [shadow-near-middle-detail.md](shadow-near-middle-detail.md) §2.8 | Fixes caster pop/missing at moving cascade band edge at 60/40 fps (draw interpolated vs cull 30 Hz); A/B `WWHD_INTERP_SHADOW_SPLIT=0`. | CPU copy/union per pass; no GPU cost; **cheap P1/P2** if shimmer is seam-related |
| PREP-14 | **Small deadband split hold** | [shadow-far-edge-waves.md](shadow-far-edge-waves.md) §3 C item 4 | Keeps near/middle seam from sweeping across flat ground when camera height/boom changes; wide hold failed, small deadband around game values never tested alone. | CPU only; could shift seam/layout; **cheap P2 A/B** |
| PREP-15 | **Deko padding-uniform path** (`uf_fragCoordScaleCompatPadding`) for runtime mask tunables | [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md) §6.3 | Enables live tuning/AB (blur/kernel/LOD/ratios) without retranslation/variant churn; infra useful for experiments. | Uniform pack/incremental memo only; no GPU cost; **P2 infra**, not a visual fix itself |
| PREP-16 | **Runtime D16 vs D24S8 / `mUse16Unorm` measurement** | [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) §8.6; [shadow-system.md](shadow-system.md) §4 | Open question whether D16 quantization floor/clamp causes grazing/flat shimmer; D24/D32 raises memory/bandwidth; measure before changing format. | Measurement first; format change increases bandwidth/memory; **P2 measurement, P3 change only if shown** |
| PREP-17 | **Screen-space contact / near-field ray-marched sun shadow** (N4) | [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4 N4 | Crisp visible near casters on flat ground; standard complement, but misses off-screen/alpha cutouts, halos/double-darken. | Ray-march 8-16 steps in mask can **tank GPU** if broad; **P2 only near-band/low-step perf-gated**, not primary |
| PREP-18 | **Depth-aware mask chain for deko** (`shadow_edges`/`shadow_rims` twins exist Vulkan-only) | [shadow-middle-pass-stability-ideas.md](shadow-middle-pass-stability-ideas.md) M6/S6; [shadow-near-gradient-blur.md](shadow-near-gradient-blur.md) §3.2 | Screen-space blur bleeds across object outlines; depth-aware twins improve silhouettes but main flat shimmer is map/filter/grid; not implemented deko. | Extra targets/draws renderer plumbing; likely heavy at 30 fps; **P2/P3**, not primary |
| PREP-19 | **Far side/depth hold and re-test middle/far crossfade after far alignment** | [shadow-middle-far-handoff.md](shadow-middle-far-handoff.md) §6.4 | Far world casters+bias partially landed, far depth hold landed; far side hold/coverage and crossfade re-test not done; crossfade previously slid cliff shadows/missing far actors. | Extra band samples only in far band; risk correctness/perf; **P2/P3 only after full alignment** |
| PREP-20 | **Per-layer region clear** (Gate 6) | [shadow-stabilization-plan.md](shadow-stabilization-plan.md) Gate 6 | No visual effect; reclaims clear cost if resolution work kept (whole 2048 clear ~0.8-0.9 ms). | Renderer clear path; possible perf win; **P2/perf cleanup** |
| PREP-21 | **Perspective/trapezoidal/distance-warped shadow map** | [shadow-low-single-pass-gpu-research.md](shadow-low-single-pass-gpu-research.md) §2 D; [shadow-close-ground-blocky.md](shadow-close-ground-blocky.md) §4 N9 | Spends texels where flat close ground needs; PSM/TSM largely superseded, projection/cull/bias rewrite, artifacts. | Large rewrite/high risk; **P3 reject** |
| PREP-22 | **E1 split horizon / E3 shrink far range** | [shadow-near-middle-detail.md](shadow-near-middle-detail.md) §4.2 E1/E3 | Cheap diagnostics only; lowering near/middle ratio trades near detail; not recommended final. | Split hook; untested; **P3 diagnostic only** |
| PREP-23 | **Temporal accumulation (N10), global wider fixed boxes, adaptive 1-texel tap loops, dither normalization** | [shadow-stabilization-plan.md](shadow-stabilization-plan.md); [shadow-far-edge-waves.md](shadow-far-edge-waves.md) §1.2/§3 D; [shadow-sampling-breakdown.md](shadow-sampling-breakdown.md) §8.4 | **Closed/negative already**: global boxes blur near/still lose grazing; adaptive 1-texel loops killed frame rate; `mNoiseWidth=0` makes dither work inert; temporal accumulation ghosting rejects. | **Do not revisit**; these are the historical performance-tanking examples |

---

## 5. New ideas (current-build-aware) with result/industry/performance assessment

### NEW-1. Analytic receiver-plane footprint instead of `dFdx/dFdy(baseUv)`

**Problem:** kernel footprint `J = mapPixels * [dUV/dx, dUV/dy]` is a GPU derivative per 2x2
quad, constant inside block, jumps at quad boundaries/clamped silhouettes. On flat surface moving
under camera, active kernel branch/orientation changes in screen-fixed 2x2 pattern independent of
shadow-map state.

**Idea:** compute footprint analytically from reconstructed receiver plane: mask already has
`P0 = R0 * z` and normal `N` (`rewrite_shadow_receiver`); per-screen-pixel world ray change
`dR0/dx`, `dR0/dy` is smooth (ray varyings linear in screen space unlike projected shadow UV).
Intersect pixel ray with local receiver plane through `P0` to get `dP/dx`, `dP/dy`; shadow-UV
Jacobian = x/y rows of cascade shadow matrix times `[dP/dx; dP/dy]` (orthographic light;
rows already `uf[6..17]`). Also derive receiver depth gradient `dw/dx/dy` from z row, replacing
`dFdx(p.w)`/`dFdy(p.w)`.

**Result / industry:** removes last screen-quad derivative discontinuity from filter (receiver
depth/normal already exact 3x3 `texelFetch` bilinear); smooth `smax/smin/axis` and branch weights
as camera moves; feeds NEW-2/NEW-4. Not a mainstream named technique but mathematically cleaner
than screen derivatives; expected medium-high result on shimmer. Fallback to existing derivatives
when plane edge-on/ambiguous (normal near perpendicular view ray or depth discontinuity).

**Performance/risk:** ALU only, **no extra texture reads** (receiver pass already ~20 ALU);
slight matrix/reciprocal math per pixel. Non-trivial shader source change; host test/offline
compile/`kTransVersion` bump; A/B on Outset; no GPU fill risk. **Verdict: P0 safe/high-value.**

### NEW-2. Fixed-orientation map-axis kernel (stop eigenvector rotating/flickering)

**Problem:** above box5/coarse limits near/middle `smax > 4..5`, far `> 2.5..3.5`, kernel uses
SVD major eigenvector `axis` of `J`; camera move/pitch rotates `axis` continuously, flips near
isotropic, ill-conditioned at `smax≈smin`, changes per 2x2 derivative block. Direct view-dependent
tap-pattern change drives shimmer at angled/grazing views.

**Idea:** footprint kernel on **fixed shadow-map axes** instead of rotating eigenbasis. Per-axis
extents from `J` (`eu=length(vec2(dx.x,dy.x))`, `ev=length(vec2(dx.y,dy.y))` or row/col norms);
sample fixed-axis line/grid widths `W_u=max(2,2+strength*(eu-2))`, `W_v` likewise, bounded by
existing tap cap. Axis stays world-fixed map space; only width varies smoothly. For strongly
anisotropic footprints compact fixed 2D grid costs more taps than rotated line, so keep fixed
map-axis line when one extent ≤2 and compact fixed 3x3/4x4 grid otherwise with continuous
`W_u/W_v` blend; or quantize eigen-axis to small fixed orientations with hysteresis (cheaper,
can step/pop; fixed axes smoother).

**Result / industry:** fixed map-space PCF/tap patterns are standard and predictable; removes
rotating/flickering anisotropic pattern. Expected medium-high result; slight blur difference vs
exact ellipse; may need extra row for diagonal grazing.

**Performance/risk:** similar or slightly more taps than existing kernel; **bound taps and
measure mask cost** (`perf_test.py` stock clocks); no extra pass/memory. **Verdict: P0 after
diagnostic, bounded taps; break if tap cost exceeds budget.**

### NEW-3. Full fixed-kernel coverage (close `smax > 4` and far `> 2.5` revisit holes)

**Problem:** latest fixed `box5` (9 bilinear compares) covers near/middle only `smax <= 4`;
far only 4-compare 3x3 box `smax <= 2.5`. Flat ground at distance/grazing quickly leaves boxes
and re-enters rotating footprint kernel, undoing fixed-kernel stability exactly where surface
foreshortened.

**Idea:** small family of **view-independent map-space kernels** selected/blended by footprint
size only, never orientation: extend `wwhdShadowBox5` (or cheap far tent) to far; add fixed wider
near/middle kernel past `smax=4` (e.g. fixed 3x3 tap grid spacing2 or 9-tap ring/tent support
~9-13 texels, or fixed map-axis line fixed direction); keep old footprint kernel only above
documented cap (or remove in shipped settings), smooth blend over one `smax` texel no branch pop.

**Result / industry:** same fixed-PCF reasoning as box5; likely high result if rotating kernel
is dominant residual. **Performance critical:** bigger fixed kernels can multiply tap count on
many pixels; unbounded fixed support is not acceptable on Switch Maxwell. Prototype first as
diagnostic fixed-kernel for all layers/smax; then keep only bounded tap budget (e.g. box5/box-
style ≤9-12 bilinear compares, reuse duplicate compare) and `perf_test.py` gate.

**Verdict:** P0 diagnostic; ship only a **bounded** variant (if it needs > existing tap budget,
reject or relegate to LOD/prefilter later). Do not add sparse/unbounded loops.

### NEW-4. Per-tap receiver-plane depth bias (remove bias jump/clamp artifact)

**Problem:** `wwhdShadowReceiverBias` subtracts one `biasRadius`-scaled gradient from `p.w`;
`biasRadius` changes discontinuously at branches (`1.0/1.5` → `2.0` box5 → `0.5*W` footprint,
box5 blend 4..5) so compare reference shifts at boundaries and edge moves; at grazing/large
slope `min(...,0.005)` saturates and stops compensating.

**Idea:** compute receiver-plane correction **per tap**: for tap offset `o` (effective texels),
compare its stored caster depth against `p.w + dot((gu,gv),o)` (sign per current formula), D16
floor once. Bias exactly matches sampled support, continuous through kernel/branch changes, no
radius/cap artifact (allow exact gradient, clamp only excessive world max). With NEW-1 gradients
analytic/smooth. Cost few ALU inside existing loops.

**Result / industry:** receiver-plane bias/robust receiver math is standard correctness; removes
branch-boundary breathing and grazing clamp artifacts. Modest visual change contact/acne balance;
must preserve D16 floor/crossfade alt derivatives.

**Performance:** ALU only; no extra texture reads; safe. **Verdict: P0/P1 cheap, safe.**

### NEW-5. Render sun mask at full scene resolution (or 1.5x)

**Problem:** mask computes visibility 960x540 vs depth 1280x720 (4/3). Receiver fix corrects
depth lookup, but shadow result quantised onto 3/4 screen grid then screen-space blurred/
downsampled; moving world edge sweeps over fixed grid → beat patterns/blur remain.

**Idea:** raise mask/prepass output to internal scene resolution 1280x720 (or 1.5x) so mask grid
matches depth and each mask pixel smaller footprint. Investigate 960x540 origin
(`ShadowPrePass mResolution/ensureOutput`/light-buffer target scaling in decomp; deko target sizing
in `surfaces.cpp`/light-buffer path), hook/override target size + configuration vector sampled by
materials. Keep receiver math (ratio 4/3 works 1:1 too).

**Result / industry:** increases screen sampling quality; but standard engines usually render
shadow masks at **lower** resolution and denoise/upscale; full-res is against typical practice.
Potential good result on screen-grid beat, not sure on map-side kernel/caster issues.

**Performance:** **~1.78x mask fragment work** with already tap-heavy mask (box5 9 bilinear
compares / footprint taps) plus extra light-buffer memory and plumbing; **risky** on Switch 30fps.
**Verdict: P2 only after measuring mask pass cost; perf gate mandatory; reject if mask cost
material.** Prefer cheaper ALU/CPU/tap-bounded fixes first.

### NEW-6. World-fixed near-cascade light-view axes

**Problem:** near mode 1 `aglShadowGetProjectionWithView` → `applyWithReference` with camera
view reference (up = camera forward) rotates near light-view axes with camera; held extents/
translation/depth stop size drift but every camera yaw/pitch re-rasterises near map on rotated
grid. Player moves camera continuously; near map binary texel staircase re-rasterised rotating
under flat surface → movement-locked shimmer (also thin foliage).

**Idea:** give near cascade **world-fixed light basis** (same principle as mode 2
`GetProjectionWithAxis(..., sShadowProjectionAxis)`): hook projection/plane update path to force
fixed axis (patch context/view before/after original existing hook or new weak hook in
`tools/recomp/hooks.txt`), or make `applyWithReference` use fixed/held reference axis cascade0.
Keep fitted rectangle coverage (re-derive bounds from fixed-axis projection; held extents cover
rotated sliver). Verify cull job `027C93A8` same transform/projection both TV/Gamepad contexts,
no edge clipping.

**Result / industry:** standard shadow maps use fixed light view; stabilizing near light basis
removes one whole movement-linked re-rasterisation source. Strong if near cascade involved.

**Performance/risk:** CPU-only, **zero GPU cost**, same draws (possibly rasterisation efficiency
change); changes near map orientation permanently like mode2; check near anisotropic sharpness/
coverage on rotated camera and demo/event cameras (hard-coded ranges). A/B behind stability flag.
**Verdict: P1 (possibly P0 if trace shows near layer dominates movement shimmer).**

### NEW-7. Stabilised receiver normal via 3x3 weighted plane fit

**Problem:** `rewrite_shadow_receiver` rebuilds normal from central +u/+v differences of 3x3
depth neighborhood; rough/noisy/angled flat surfaces with near-coplanar depths/silhouette edges
make finite difference sensitive to depth quantization/edges; normal jitters per mask pixel,
moves normal-offset lookup (`20*(1-|N.L|)^9` up to 20 world units) and B softness channel.

**Idea:** receiver rewrite already fetches full 3x3 neighborhood; fit local tangent plane from all
9 samples with depth-similarity weights (exclude center-jump samples) or distance-weighted
least-squares gradient; reuse normal for offset and B. Optionally clamp normal-offset only when
fit degenerate (normal-offset removal ablation already negative at steep angles; don't remove
globally).

**Result / industry:** robust normal/derivative fits common in screen-space shadow/AO; modest
polish after receiver fix; may slightly soften real creases.

**Performance:** ALU only on existing 9 fetches; no extra texture reads; safe. **Verdict:
P1/P2 cheap polish.**

---

## 6. Industry-standard techniques deliberately not pursued here (performance/result reasons)

- **PCSS (blocker search + variable Poisson taps):** proven soft-shadow quality in PC engines,
  but variable tap counts per pixel + blocker search + bandwidth destroy Switch 30fps budget;
  hardware compare sampler here gives fixed 2x2 bilinear only. Reject.
- **VSM/ESM/MSM:** proven filtered visibility but needs extra float target/pass, light bleeding
  on overlapping/thin foliage, memory/bandwidth; fallback only at best.
- **Hardware anisotropic filtering / mipmaps on compare sampler:** `descriptors.cpp` excludes
  anisotropy for compare and shadow map one mip; averaging depth before compare ≠ coverage
  (thin casters bleed); separate prefiltered path needed (PREP-7) with extra cost.
- **Temporal shadow accumulation/TAA:** standard in modern engines but no motion vectors/history
  in this mask path, ghosting moving casters/cuts/30-60fps interpolation, plus history cost;
  reject.
- **Global wider fixed PCF boxes / adaptive 1-3 texel loops / per-pixel sparse taps:** already
  measured: blur near, under-cover grazing, or destroy frame rate; do not revive.
- **Perspective/trapezoidal shadow maps:** superseded by CSM/VSM, projection/cull/bias rewrite,
  artifacts; reject.
- **Coverage/MSAA shadow map:** 4x storage/fetches, hardware compare limits, dominated by the
  real resolution options already available; reject.
- **Fourth full world cascade / reclaim cascade 2:** CSM standard but here extra world draw
  submission on top of shadow draws already >half frame and CPU bottleneck; only after measured
  budget, fallback.
- **Full-resolution mask:** counter to usual lower-res mask + upsample/denoise practice; 1.78x
  tap-heavy fragment cost; perf-gated experiment only.

---

## 7. Recommendation priority (result + performance ordered)

Policy: **never trade away 30 fps for an unmeasured GPU cost.** Prefer ALU/CPU-only and bounded
tap-count changes; any tap-count or fill/mask-resolution change is rejected unless
`perf_test.py` at stock clocks shows it fits. Stop at first gate the player accepts.

### P0 — cheap, safe, direct (ALU/CPU only; bounded or no extra taps) — IMPLEMENTED below

1. **Diagnostic branch/footprint probe + fixed-kernel A/B:** temporary Dev-gated experiment
   logging/recording active filter branch (`box5`/box/footprint/blend) and `smax/smin` at screen
   probe (or derive from `M` matrices), plus diagnostic forced fixed `box5`/fixed-axis kernel all
   layers/regimes. Decides whether rotating eigen-kernel/regime crossing (NEW-2/NEW-3) or
   mask grid/resolution (PREP-1/NEW-5) dominates before paying cost.
2. **NEW-1 analytic receiver footprint** (no extra texture reads; feeds NEW-2/NEW-4); host tests/
   offline compile/`kTransVersion`; Outset A/B.
3. **NEW-2 + NEW-3 bounded fixed kernels** for remaining `smax` regions/layers; keep within
   existing tap budget (box5/compact fixed grid; duplicate compare reuse); `perf_test.py` if tap
   count changes. If fixed wider support needs too many taps, reject and go to PREP-1/NEW-5.
4. **NEW-4 per-tap receiver bias** (ALU-only, removes branch jump/clamp); preserve D16 floor/
   crossfade derivatives; host tests.

*(All P0 changes stay behind Dev **Shadow stability improvements**. Implementation 2026-12-28:
NEW-1/2/3/4 are in `runtime/src/gfx/area_sample.h` and `shaders_dk.cpp` with `kTransVersion`
42; P0.1 branch/footprint evaluation used the console log line fields plus a short
`shadowtrace` capture rather than adding a temporary GPU readback probe. The fixed map-axis
kernel stays within the existing bounded tap budget: line 8/12 compares, grid 9/16 compares.
Per-tap bias only applies with stability+consistent detail on; stability-off keeps the legacy
centre bias. Visual approval pending.)*

### P1 — FAILED, reverted 2026-12-28 (see failed-result and revised hypothesis above)

5. **NEW-6 world-fixed near light-view axes:** CPU-only zero GPU; high value if near layer
   involved; validate coverage/cull/demo cameras.
6. **PREP-2 rectangular mode-2 crop with rotation-invariant held per-axis extents:** zero GPU,
   ~1.1-1.3x linear density middle/far; low risk with coverage/hold tests.
7. **PREP-1 selective middle/far 2x resolution:** matches flat/top-down ablation result; memory
   already allocated; **must measure middle/far fill + mask config with `perf_test.py`**; keep
   only within budget.
8. **PREP-13 60 fps split/cull alignment** and **PREP-14 small deadband split hold:** cheap CPU
   checks if shimmer is seam-related; A/B `WWHD_INTERP_SHADOW_SPLIT=0`.
9. **PREP-9 alpha-test/coverage preservation for foliage casters:** targeted at animated palm/
   grass and thin-caster shimmer; independent of map state; verify foliage look/perf.
10. **NEW-7 3x3 weighted plane-fit normal:** ALU-only polish if normal-offset/B artifacts remain.

### P2 — only with measured perf budget / larger scope

11. **NEW-5 full-scene-res mask (or shortened mask-chain blur):** only after measuring mask pass
    cost; 1.78x tap-heavy cost may be unacceptable; perf gate mandatory.
12. **PREP-3 sub-texel edge-fit reconstruction:** only if fixed kernels/resolution insufficient;
    9-16 compares on magnified pixels, research risk, perf gate.
13. **PREP-7 shadow-map LOD/prefiltered visibility (Gate 7 / B):** principled fallback for
    extreme grazing/far beyond tap caps; extra target/pass/bandwidth, thin-caster bleed; perf
    gate; prototype only if P0/P1 leave unacceptable extreme footprints.
14. **PREP-15 deko padding-uniform path:** infrastructure for live tuning/ratios without variant
    churn; no visual effect itself.
15. **PREP-5 near 4x/detail map / PREP-6 dynamic near trigger:** near detail/perf trade; static
    near-only 2x already covers much of visual; 4x heavy (+16x fill, 32 MiB).
16. **PREP-16 D16 vs D24 measurement:** measure quantization/bias clamp contribution first;
    format change raises bandwidth/memory; don't change without evidence.
17. **PREP-20 per-layer region clear:** perf cleanup if resolution work kept.
18. **PREP-17 screen-space contact shadows (near-band/low-step only)** and **PREP-18 depth-aware
    deko mask chain:** complements for near silhouettes/outlines; ray march/extra targets/draws
    are perf-heavy, so only if residual is outline-locked and budget measured.
19. **PREP-19 far full alignment + crossfade re-test:** only after far side hold/coverage;
    crossfade previously slid cliff shadows; keep off unless re-tested trace+player.

### P3 — rejected / closed / do not pursue without new evidence

20. **PREP-4 near gradient blur** — tested negative earlier, adds cost; do not repeat blindly.
21. **PREP-8 VSM/EVSM/MSM & coverage/MSAA map** — heavy extra targets/passes/bandwidth; coverage
    dominated by resolution; fallback/reject for 30 fps.
22. **PREP-11 3rd/4th cascade (G1/G2)** — extra shadow draws CPU bottleneck; only if perf budget
    proven; otherwise reject.
23. **PREP-12 angular detail floor** — loses near detail, extra taps; not flat fix.
24. **PREP-21 perspective/trapezoidal map; PREP-6 dynamic trigger alone; PREP-22 split horizon
    diagnostics; PREP-23 closed ideas (global wider boxes, adaptive loops, dither, temporal
    accumulation, PCSS, temporal TAA).**

---

## 8. Measurement and verification plan

Follow project rules (no screenshots; logs/traces/counters; Outset village/beach; both TV/GamePad
contexts; stock clocks).

1. **Log/trace baseline before code:**
   - `shadowtrace` `B`/`C`/`M` rows during scripted Outset walk/turn on flat ground and grazing
     slope: confirm crop sides/depths/translations/matrices already stable (verified through
     2026-12-25; re-check current HEAD).
   - `[shadow-filter]` line records active mask config (`near 2048 px 12x2`, `middle/far 1024
     px 8x2`, `coarse box on`, `receiver bias on`), `kTransVersion` 41; `[shadow-bias]`
     reference mode.
   - Add diagnostic-only (off by default) screen-probe/mask debug counter for active kernel
     branch and `smax/smin` histogram if feasible; otherwise derive per-view-pixel `smax` from
     `M` matrices + camera/depth as in [shadow-far-edge-waves.md](shadow-far-edge-waves.md)
     §2.3. Determine which layer/branch dominates flat-face pixels before committing.
2. **A/B levers:** `shadowstability 0/1`, `shadowuniform 0/1`, `shadowscale 0.5/1/2`,
   `WWHD_INTERP_SHADOW_SPLIT=0`, plus one temporary test-only env/diagnostic for freeze-fixed-
   kernel/footprint probes (remove before shipping or documented test-only; never player option).
3. **Host/offline checks per change:** pinned zig C++20 `area_sample_test` (`area_sample: ok`),
   `shadow_crop_test` (`shadow_crop: ok`), update generated-source assertions for every shader
   rewrite, bump `kTransVersion` when generated source changes, offline DKSH/UAM compile of
   rewritten mask 1024/2048, native pinned NRO build (`built build\switch-dk\wwhd.nro`), console
   deploy/verify logs (`0 failed`, stock clocks).
4. **Performance gates (mandatory for GPU-visible ideas):**
   - Any tap-count change, new fixed kernel, full-res mask, ray march, extra target/pass:
     `tools/switch/perf_test.py compare-to main` on reference scene at stock clocks, check
     `[dk] clocks` (CPU 1020 / GPU 384 / memory 1331 MHz), report verdict lines as printed; do
     not call differences inside interval gains/losses. Also log mask/shadow pass/clear timings
     if available; reject or bound if mask/shadow cost rises materially.
   - CPU-only changes (analytic footprint ALU aside, NEW-6, PREP-2/13/14/15): log verification;
     no GPU fill increase expected, still confirm no frame-time regression.
   - Explicit no-go: unbounded tap loops, variable tap count without cap, extra shadow passes/
     draws without measured CPU budget, VSM/float targets without bandwidth budget, full-res
     mask without mask pass timing.
5. **Player acceptance after each gate:** specifically flat/90° view walking/running (near,
   middle, far; face-on flat ground; angled/grazing walls; static casters vs animated palm/
   grass); confirm no regression near sharpness/contact/acne/far seam/cliffs. Stop when accepted.

---

## 9. Open measurements / questions

- Which cascade layer and kernel branch dominate flat/90° shimmer in player view (near box5 vs
  far boundary vs footprint branch vs middle/far resolution)? Diagnostic probe P0 settles before
  paying for fixes.
- Is shimmer mainly from static-caster/receiver surfaces moving under camera (footprint/mask/
  grid) or animated palm/grass caster rasterisation (alpha coverage)? If latter, PREP-9/PREP-3
  move before mask-resolution work.
- Does near-map orientation re-rasterisation (NEW-6) correlate with camera turns in trace? Compare
  near `M`/projection rows during turn: axes rotate with view matrix even while `cp0/cp5/cp10`
  held.
- Exact maximum `smax` on player's flat failure view at Original (near/middle/far) — decides how
  far bounded fixed-kernel family (NEW-3) must reach and whether far needs box5; also informs
  whether NEW-2/NEW-3 alone suffice.
- Actual mask pass cost and full-res mask cost on Switch (NEW-5) and extra fixed-kernel taps;
  measure only after branch diagnostic; reject anything that pushes below 30 fps at stock clocks.
- D16 quantization/bias clamp contribution at grazing angles (PREP-16): check `gu/gv` and receiver
  bias values vs 0.005 clamp and D16 step before format change.
- Does any ALU-only P0 change (NEW-1/NEW-4) regress near sharpness/contact/acne or demo/event
  cameras (hard-coded ranges)? Player + trace check.
