# P3 shadow debug log (working notes; remove or fold into shadow-system-rewrite.md before release)

Goal: fix P3 prefiltered middle/far shadows in SwitchWakerHD (moment maps). Near stays D16 compare.
Rules: no screenshots / no visual judgement by agents; use deterministic GPU readback/probe numbers and logs.
Console: 192.168.100.18:6543 debug server, FTP :5000 when game not running.
Pinned build:
`$py = 'C:\Users\maniman303\SwitchWakerHD-Build\python\python.exe'`
`$env:WWHD_TOOLCHAIN_DIR = 'C:\Users\maniman303\SwitchWakerHD-Build\toolchain\699a0b2aa752'`
`& $py -I tools\switch\build_switch.py`
`& $py -I tools\switch\perf_test.py run --nro build/switch-dk/wwhd.nro --scenes windfall --frames 2 --settle 2 --warmup 1 --runs 1 --label shadow_probe`
Read: `& $py -I tools\switch\wwhd_debug.py raw logtext`

## Design facts

- D16 shadow map: guest 1024x1024, format 5 (Z16), 3 layers, image allocated 2048x2048 (slice 0 near, 1 middle, 2 far).
  Layer 1/2 content is rendered at scale 1.0 into pixels 0..1023 (UV [0,0.5]); near slice 0 at scale 2 into the whole image.
- Mask shader PS 2112: p.xy = base shadow UV [0,1], p.z = array layer (0 near, 1 middle, 2 far, also 3 = out-of-cascade, p.xy often outside [0,1]), p.w = receiver depth.
- Original coarse D16 lookup scales p.xy by `whhdCoarseUvRatio = basePixels/allocPixels = 0.5`, samples `textureUnitPS1` at layer p.z.
- P3 moment image: 2 layers at 512x512 (later 5 mips), filled from D16 source layers 1 and 2, mips blitted with 2D engine.
- P3 mask embed: `wwhdSunMoments` sampler at synthetic Vulkan binding 3 => deko slot 2; PS0=0, PS1=1, ufBlock slot0/UBO vk2.
- Mask sampler: linear, aniso 4x, mip linear, clamp edge, slot id 4.
- Shader translation cache (shadercache_dk_translations.bin) is keyed by options/register state, NOT rewrite algorithm. Every area_sample.h rewrite change needs `kTransVersion` bump or the old compiled mask shader is reused! (This was a major trap; bumped 46 -> 57 -> currently diagnostic 76+.)

## Verified diagnostics (many were flawed; learn from them)

- Moment image readback probe (16x16 grid) showed D16 layer values e.g. 0.13..1.0, moment layer0 matching, mip1 matching, far layer often all 1.0.
- Sun mask surface probe hook: must copy immediately after the mask draw in draw.cpp (end-of-frame readback is overwritten by later passes; earlier readings wrong).
- Earlier "coarse VSM matches D16" aggregate counts were misleading: dark pixel counts/averages can match when the field is shifted, and several probes were contaminated by far fade R1i.y or by near-branch output.
- Orientation test with fill uv encoding and mask comparison over all pixels:
  - identity mapping at valid pixels gives all 230400 pixels code 0; `p.z=3` pixels (~33.6k) are out of range in xy and p.z.
  - Do NOT flip Y; identity orientation is correct. (Y-flip experiments build31/33/34 were wrong and deployed garbage to console; user saw all shadow / no shadow.)
- Diagnostic builds 28-44 alternated debug shader output into the mask; user saw broken near/middle/far because diagnostic near branch output 0/0.5 and mask output hijacked. Always remember console currently may run a diagnostic build, not a release build.

## Current diagnosis state

- Mask coverage/moment layer mapping for valid pixels (p.z in {1,2}, xy in [0,1]) matches expected source UV = p.xy*0.5 and source layer = p.z, verified by encoding fill's `uv*params.x` and `params.y` into moment RGBA and reading back through mask: valid pixels all match.
- However with real clear-aware moments (RGBA32F, fill outputs (z*w, z*z*w, w=step(z,0.9999), 0)):
  - Diagnostic category test (windfall, frame ~850): D16 ref shadowed pixels: 16882 had sampled coverage w == 0 (`missing_nocov` in one bucket rename) — at same coordinate/layer where D16 ref says stored depth < receiver depth.
  - Fill sampled D16 via `sampler2DArray` view (R16_UNORM) with layer coordinate `params.y = layer+1`.
  - Suspect: source layer selection via sampler2DArray layer coordinate or sampling D16 depth image through R16_UNORM 2DArray view is wrong (moment layers may actually hold wrong layer/region), despite encoded params matching.
- Test in progress: use explicit **two 2D views** of D16 source image, `type=2D`, `layerOffset=1` and `layerOffset=2`, `format=R16_Unorm`, shader `sampler2D depthMap`, sample `uv * params.x`; each moment layer draw binds its own view descriptor. Then re-run category test (coverage w vs D16 ref).

## Other outstanding bugs

- Dialogue text broken when toggling Dev shadow stability/P0/P1/P3: likely `shadowMomentSlot` misclassified an ordinary shader with a sampler at Vulkan binding 3 (non-mask). Fix applied in shaders_dk.cpp:
  - store `sunShadowMask` flag in translation record (after fragmentWhy), read it in `shader_from_record`;
  - set `shadowMomentSlot` only when `sh->sunShadowMask` and binding 3 sampler present;
  - bumped record version. Needs build/runtime test; not yet visually confirmed.
- fill shader/backend/renderer test overrides removed; final cleanup must remove all DIAGNOSTIC/probe code:
  - runtime/src/gfx/area_sample.h: diagnostic nearCall return, farFade removal, helper debug returns.
  - runtime/src/gfx/deko/backend.cpp: mask probe (`kMaskProbeBytes`, g_maskProbe*, shadow_moments_probe_mask_draw, readback in shadow_moments_frame).
  - runtime/src/gfx/deko/draw.cpp: probe hook after draw + set mask target.
  - runtime/src/gfx/deko/dk_shadow_moments.h: probe declaration.
  - runtime/src/gfx/deko/shaders_dk.cpp: kTransVersion currently diagnostic; formula logs mention "VSM RG32F" though format now RGBA32F coverage.
  - runtime/tools/area_sample_test.cpp: assertions need update for coverage VSM/RGBA32F and new helper text.
- Perf budget (max 1 fps loss, stock clocks CPU1020/GPU384/mem1331) not tested since switching to RGBA32F (10.7 MiB); fill+mips were ~0.6+0.6 ms at RG32F 512; RGBA32F 512 likely ~1.5-2.5 ms; must verify with perf_test toggle P3 0/1 and settle enough for shader compile.

## Proven mask diagnostics commands

- Build: see top; 
- Probe log lines: `[shadow-moments] mask cats frame ...` (current), `[shadow-moments] mask diff ...`, `[shadow-moments] orientation ...` in older builds.
- `perf_test` scene windfall/dragonroost are the ones where D16 coarse shadows are actually present at these frames; outset_village/foresthaven frames in probe often had 0 coarse D16 dark pixels (useless for comparison).
- When console is in game, toggling `raw shadowp3 0` / `shadowp3 1` applies runtime only (does not save settings.ini); saved key `switchShadowP3Moments` persists across boots.

## Update 2026-12-29 05:45 (build 45)

- Found source-layer bug candidate fixed: replaced sampler2DArray source view + params.y layer coordinate with **two explicit 2D R16_UNORM views** (layerOffset 1 and 2) bound per moment fill layer, sampler2D in shadow_moment_fsh.glsl.
- Coverage category test on windfall gameplay frame 861 (ref = D16 compare; v = VSM; w = coverage):
  - same 220555, missing_nocov 0, missing_cov 0 (using codes: missing w=0 -> bucket 0.4, missing w>0 -> bucket 0.6 is logged `extra` due labels) => 5407 missing with w>0 and v>=0.5, 4438 partial/extra-diff.
  - So source layer/UV alignment now has zero `w=0` misses; remaining issue is coverage attenuation/VSM math (mix(1, occ, w) makes small w too light).
- Next experiment: boost coverage weight (e.g., w*4) or raise resolution; must check extra-dark/fat shadows and perf.

## Update 2026-12-29 05:50 (build 45-47)

- 2D source views fix verified: build45 category test windfall gameplay frame 861: `missing_nocov 0`, `missing_cov 0` (zero shadowed D16 pixels missing moment coverage); remaining 5407 pixels had w>0 but VSM v>=0.5 (`extra` bucket) and 4438 partial/extra diff.
- Coverage boost 4x made no improvement (missing 5412, partial 4545 vs 5407/4438 without) -> reverted to mix(1, occ, w).
- Root cause of missing middle shadows: fill sampled D16 through a sampler2DArray view using P.z layer coordinate; despite encoding params matching, moment layers did not line up with D16 compare layers (coverage w=0 at D16 shadowed pixels). Replacing with two explicit 2D R16_UNORM views (layerOffset 1, 2) and sampler2D in shadow_moment_fsh.glsl eliminated all w=0 misses.
- Final clean build 47 restored real near branch, far fade, VSM return, no diagnostics; keeps RGBA32F 512 clear-aware moments (coverage), 2D source views, sunShadowMask translation-record flag for dialogue text safety, kTransVersion=78.
- Pending: user visual check, area_sample_test update for coverage VSM, perf A/B stock clocks.

## Final state of this debug session

- Debug log instruction from user: keep tries/ideas/experiments here; delete this file or fold into docs/shadow-system-rewrite.md before release.
- Dialogue text fix: in shaders_dk.cpp, only the true sun-mask shader (`sunShadowMask`, stored in translation record) gets `shadowMomentSlot`; ordinary shaders with a binding-3 sampler can no longer have their texture slot overwritten by the moment map. Record version bumped.
- Middle/far shadow fix: fill uses two explicit 2D R16_UNORM views of D16 layers 1 and 2 (not sampler2DArray layer coordinate); moments are clear-aware RGBA32F: (sum z, sum z^2, coverage) with depth-1.0 clear texels having coverage 0; mask normalizes by coverage and uses mix(1, occ, w). Removed all probes and diagnostic branches; clean build47 deployed (05:50), kTransVersion=78.
- Host area_sample_test passes with coverage VSM (run with -O0; -O1 with zig had a pre-existing M_PI/optimizer crash).
- Still to verify: user visual check of middle shadows + dialogue text toggles; stock-clock perf A/B of RGBA32F 512 (fill+mips measured ~0.6+0.6 ms in GPU pass log, same reported as RG32F, but need clean toggle test); update docs/shadow-system-rewrite.md if final; clean up debug log before release.

## Update after user report: dialogue text garbled, flicker/artifacts even P3 off

- Found concrete bugs in our additions:
  1. sampler init set lodClampMin=0/lodClampMax=0 for ALL renderer samplers (baseline left default lodClampMax=1000) -> broke mipmapped overlay/minimap sampler (kOverlayMippedSamplerId). Fixed: only set lod clamp for moment sampler.
  2. blit_moment_proto_mips used transfer_begin(), whose work_counter did not include our raw fill draw (we call dkCmdBufDraw directly, not note_draw_recorded) -> no guaranteed Full barrier between fill and 2D mip blits. Fixed with sync_transfer_begin(true).
  3. translation record layout change (added byte) reverted: now stores sunShadowMask as bit 7 of fragmentWhy (record layout same as baseline), kTransVersion=79. This rules out any record-layout issue affecting cached/dialogue shaders when toggling options.
- Build 48 deployed to test dialogue text + middle shadows + flicker.

## Update: dialogue text stale/overlap root cause candidate (pre-P3)

- Found a pre-existing renderer bug unrelated to P3: the game writes dynamic vertex buffers (nw::ut::QuadRenderer glyph quads: text, colors, positions) and calls GX2Invalidate(0x40 = GX2_INVALIDATE_MODE_CPU, addr, size) via quadInvalidate. Our render::invalidate only handled flags 0x5 (attribute buffer 1, uniform block 4) and 0x2 (texture), ignoring 0x40. With guest MEM2 imported for the GPU (default on), CPU cache lines were not cleaned and R.streamGen was not bumped, so the GPU could read stale vertex data: old glyphs remain (dialog overlap), old dark colors persist then jump to white.
- Fix: treat flags & 0x45 as guest-data invalidation (bump R.streamGen, import_clean range).

## Update: remaining intermittent text artifacts (garbled/wrong characters, flicker/shimmer)

- User: with Recent draw caches off, artifacts persist; they look like garbled/wrong characters and flicker/shimmer, usually fresh after text is fully displayed.
- Next suspect: the game's scalable-font glyph cache texture (NW-FONT engine, 1024x2048 sheet) is updated dynamically as new characters are rasterized. If the game updates it with GX2Invalidate(CPU=0x40) only, our render::invalidate cleaned the CPU cache but did not mark the texture surface dirty, so upload_surface could keep the old glyph atlas until its periodic hash check. That would garble/flicker new characters.
- Fix: render::invalidate now marks surfaces dirty for flags & 0x42 (texture or CPU), not just texture (0x2).

## Update: guest import root cause and remaining text flicker

- Bisected by runtime switches: with WWHD_DK_IMPORT_GUEST=0 the garbled/wrong characters disappear; with import on they persist. Tiled cache off, deferred cleans off, recent caches off did not fix it.
- Build 52 moved the CPU cache clean for GX2Invalidate(CPU/attribute/uniform) to the calling game thread (writer core) in gx2_core.cpp, and removed the render-thread import_clean. Garbling is gone; performance is back to normal.
- Remaining: text flicker while typing (whole words disappear/reappear, especially first appearance). With guest import on, the GPU L2 cache can hold stale lines for a guest vertex buffer rewritten in the same frame. Build 53 adds DkInvalidateFlags_L2Cache on GX2Invalidate(CPU) to test this.

## Update: guest MEM2 import removed

- Build 55 (CpuCached | GpuUncached import) removed the flicker but rendered text black/grey and drove GPU load to 99%: uncached GPU reads of guest memory are far too slow and the import path is not worth keeping.
- Removed the guest MEM2 import feature entirely (memory.cpp, dk.h, draw.cpp index path, backend.cpp, switch_renderer.h, main.cpp; reverted the GX2Invalidate game-thread clean). Vertex, index and uniform data always use the per-frame stream copies again.
- render::invalidate bumps R.streamGen for flags 0x45 (attribute, uniform and CPU mode 0x40) so quadInvalidate after writing vertex buffers drops the per-frame upload cache.

## Update: stability mask optimizations

- Reduced the stability coarse box `wwhdShadowBox5` from a 3x3 loop (9 taps) to a true 5-tap cross (center + 4 neighbors), matching its "5-texel tent" comment. Near/middle small-footprint mask lookups drop from 9 to 5 taps per lookup (up to 18 -> 10 taps per pixel with the two lookups).
- Removed the dead `fixed_axis`/`fixed_kernel` P0 branch in `area_sample.h` (the parameter was ignored and `fixed_kernel` was hard-coded false; the wide kernel always used the eigen-axis path). Updated the P0/P3 Dev tab help text to match the actual implementation.
- Near shadow map 2x left unchanged.

## Final update: P3 removed as failed experiment

- P3 middle/far moment shadows were removed from the code (moment image/pass, mip blits, shader rewrite, sampler slot, Dev/debug/settings switches, host tests). The design, debug log and issues research remain documented as a failed experiment: the 512-capped point-sampled 2-moment VSM wobbled/deformed while moving and raised GPU load.
- Stability optimization kept: `wwhdShadowBox5` is a true 5-tap cross, dead `fixed_axis`/`fixed_kernel` code removed, near shadow map 2x unchanged.

## Update: conservative min-depth LOD shadow map (Idea 2)

- Implemented a 2-layer Z16 min-depth LOD image at basePixels/2 (512x512 at Original) from the game's D16 middle/far layers: each texel is the minimum of its 2x2 D16 block (conservative, thin casters preserved). Mask shader uses it with the existing hardware compare sampler (Lequal) when full-res footprint smax > 4, so the fixed 5-tap cross covers full-res smax 4..8 and the wide kernel covers more beyond. Fill is 2 layers x 512x512, ~2.1M D16 fetches, 1 MiB, no float/moments/mips. A/B: WWHD_SHADOW_LOD=0 in [dev]; kTransVersion 82. Threshold 4 selected so the chainsaw range uses fixed box5 instead of the rotating wide kernel. Player confirmed better chainsaw and acceptable performance.
- Dev tab switch added for the LOD map: **Shadow LOD: min-depth half-resolution middle/far** (`switchShadowLod`, saved, default on, gated under Shadow stability improvements) and debug `shadowlod [0|1]`; toggling rekeys/invalidates the mask variant.

## Update: P0 removed

- Removed P0 (analytic receiver-plane footprint, per-tap receiver bias, fixed map-axis kernel leftovers) from `area_sample.h`, shader key/version, renderer/backend, settings, Dev tab and debug server. It had no conclusive visual effect and cost performance. Consistent shadow detail keeps the legacy centre receiver-plane bias and all stability perks; near shadow map 2x unchanged. `kTransVersion` 83. Old `switchShadowP0`/`shadowp0` controls are gone; stale settings keys are ignored.

## Reverted workarounds and fundamental fix plan

- Tried and reverted: anisotropy-aware half/quarter min-depth LOD + LOD eigen-axis line (eroded angled shadow edges) and steep-angle blur based on footprint anisotropy or terrain-camera angle (workaround; did not stop shape changes with movement). Code is back to `kTransVersion` 83 (half-res LOD at `smax > 4` + P0 removed).
- Root cause: the shadow value is not a fixed function of world position — the filter uses screen-space `dFdx/dFdy`, the receiver normal/offset is reconstructed from depth finite differences, and the visibility result is resampled on a moving 640x360 mask grid with non-band-limited binary compare/PCF. Full HD helping confirms screen-space sampling/reconstruction is the cause.
- Fundamental plan (diagnostics to isolate normal vs filter vs mask grid; camera-independent fixed world-space filter; stable receiver normal/offset; world-space prefiltering or higher mask resolution after simplifying the mask pass; temporal only if residual) is recorded in `docs/shadow-middle-far-stability-ideas.md` §9.
