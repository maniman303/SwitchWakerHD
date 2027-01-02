# Implementing the 3DS-style shadow system in SwitchWakerHD shaders — correctness analysis

Status: analysis only (2027-01-02), companion to `shadow-3ds-hd-analysis.md` §9.
No code written. This doc answers: given the *current* shaders, what exactly must change
(and what must not), which route through deko3d is sound, and what to probe before coding.

## 1. Current shader pipeline (the contract we must not break)

### 1.1 Caster draws (shadow maps)

Guest VS/PS draws into the 3-layer Z16 array (1024² guest; host near 2048 / middle+far 1024
at Original). Depth bias is guest state (`setShadowDepthBias(3)`, slope `80`, normalized) —
deko applies per-slice scales from `gfx/shadow_bias.h` (`slot_depth_bias`), and the
`WWHD_DK_DEPTH_ONLY` optimization substitutes an empty native PS for non-cutout casters
(`deko/draw.cpp:2825-2828`, `shaders/depth_fsh.glsl`). **Nothing in the 3DS design requires
changing caster shaders** — maps are still depth textures written by the same draws.
What changes is only the *projections* those draws use (CPU hooks, §4), plus keeping the
depth-only optimization (it is orthogonal and already paid for).

One caution: alpha-tested ("cutout") casters keep their guest PS (`fragmentEffects`).
Foliage holes therefore still cost a PS in the map pass, exactly as today.

### 1.2 The mask prepass (PS 2112 bytes, `Fix::GatherRays`)

Identified by size+hash (`area_sample.h:145`: 2112 B, hash `0x62ae9ab4cb625546`), rewritten
in `deko/shaders_dk.cpp:1487-1534` via the shared `area_sample.h` surgery. Per pixel it:

- gathers a 2×2 quad of scene depth (`textureGather` on tex0) and rebuilds the receiver
  view position/normal from three VS-passed rays (R0 centre, R1 +y guest texel, R2 +x);
  our rewrites fix the rays at >1× res (`rewrite_gather_rays`) and centre-bilinear the
  depth + rebuild the normal at mask-pixel texel spacing (`rewrite_shadow_receiver`);
- offsets the receiver along its normal by `20·(1−|N·L|)^9` world units (guest formula);
- projects into the selected cascade using `combined[3]` matrices
  (`uf_remappedPS[6..17]`), cascade selected by the three split thresholds
  (`uf_remappedPS[1..3].x`, **arbitrary slot order — count crossed thresholds**, layer ends
  up in the compare vec4's `.z`);
- does **two** hardware depth-compare lookups on `sampler2DArrayShadow` (the unit found
  generically by the rewrite), UVs dithered by a screen hash (amplitude measured 0), blended
  `0.8/0.2`, plus the tail's far fade (`uf[18]` range);
- writes `vec4(R, G, B, R)`: **G = shadow mask, B = `1−|N·L|` softness** (read later by lit
  materials for penumbra), **R = AO** (written by the AO pass, PS 1584 `Fix::AoContact`,
  into the same light buffer — the mask pass's R.x is replicated to A).

Our current additions on top (`rewrite_shadow_area`, `area_sample.h:964+`): footprint kernel
(derivatives of base UV, SVD, 8–12 taps × 2 rows, eigen-axis), fixed 5-tap/2×2 boxes,
near/middle crossfade (alternate projections computed unconditionally), receiver-plane
Jacobian bias. All fail-closed by source-shape matching; the shader key bakes map widths +
mode bits (`shaders_dk.cpp:1382-1395`) and `kTransVersion` must bump on any change.

### 1.3 Mask chain and consumption

Primary mask surface (guest 640×360 RGBA8) → in-place 3-tap Gaussian blur (PS 448 ×2,
`Fix::GuestTapsLevel0`) → shrink to 160×90 → blur → enlarge to **320×180, the surface lit
materials sample** → host scaling: P1 renders the 160/320 surfaces at 2× host
(`deko/surfaces.cpp:798-816`, `shadow_mask_surface`), so the sampled level is host 640×360.
deko additionally builds mip-chain copies (`mip_chain()`, `draw.cpp:654-659`) for 2-level
buffers whose sampler LOD clamp reaches level 1 — *which level each material class actually
samples is a probe item (§6), not an assumption to code against.*

Materials are guest-compiled PSes sampling the sampled surface's G (and B). **Every route
below keeps materials untouched** — that is the whole point: the 3DS port could rewrite
materials because it owns its material compiler (`Look` structs); we recompile binaries
and cannot afford per-material variants (cache keys, sealed shader template, perf unknown).

### 1.4 What must survive any replacement (checklist)

1. **Channels/format**: same target surface, same `vec4(R,G,B,R)` semantics; if a route
   writes only G/B it must use a colour-write mask and prove R/A ownership/order (§6).
2. **Guest predication**: out-of-crop / out-of-depth-range / behind-light pixels return
   lit via guest control flow *outside* the compare calls. Replace only the compare
   expressions and that logic survives for free; replace the whole body and you must
   re-derive it (bright-rim equivalent).
3. **Cascade selection**: use the guest-selected layer (`q.z`, splits counted in arbitrary
   order). Never recompute layer from view depth assuming `uf[1] < uf[2] < uf[3]`
   (documented trap, `shadow-system.md` §4.2).
4. **Compare function**: comes from guest sampler words →
   `make_sampler(compare=true)` → `DkSampler.compareEnable/compareOp`
   (`descriptors.cpp:112-115`, op = Latte `DEPTH_COMPARE_FUNCTION`). Hardcoding
   `Less` in a native sampler risks inverting lit/shadow. Read the actual value from
   `WWHD_DK_TRACE_DRAWS` output (`draw.cpp:622-628` prints sampler words + `cmp`).
5. **Far-fade tail** (`0.8·s1 + 0.2·s2 + farFade` → both `R3i.x`/`R0i.x`): keep the tail;
   a direct helper must feed *both* accumulators the same value (existing crossfade code
   already does exactly this writeback — reuse the shape).
6. **Normal offset**: guest `20·(1−|N·L|)^9` world units. Proven not to be the flicker
   cause; changing it changes acne/contact hardening. The 3DS 1.6-texel offset is
   *per-layer texel-sized* (near texel ≠ far texel); porting it means baking per-layer
   offsets keyed by layer — do it as a separate A/B, never bundled with the kernel change.
7. **Biases**: caster polygon offset (normalized 3/80, per-slice scales in
   `shadow_bias.h`) + receiver bias. Fixed extents change depth span and texel world size,
   so both need recomputation for the new spans (existing `shadow_bias` machinery already
   normalizes by span/texel — reuse, re-derive constants). D16 floor (2/65535) stays.
8. **Resolution scaling**: mask/depth ratios feed `uf_texNScale`, gather-ray rewrite and
   blur `GuestTaps` console-grid helpers. Any new code must use those uniforms, never
   baked 1.0 ratios. Test at resScale 1×, 2×, and docked 1.5× profile.
9. **Two contexts**: TV and GamePad each run the mask with their own matrices/splits.
   Shader variants are global (fine); hook state must stay per-context (existing hooks do).
10. **Variant plumbing**: new baked constants ⇒ extend the mask key
    (`shaders_dk.cpp:1382-1395`), bump `kTransVersion`, mirror the rewrite in
    `tools/switch/dksh_cache/translate.cpp`, and note the sealed shader template
    (`tools/switch/shader_template.ref`, issue #88) needs re-distilling for releases —
    `guard.py` will refuse inconsistent artefacts.

## 2. deko3d capabilities (verified in-tree)

- **Samplers** (`third_party/deko3d/include/deko3d.h:655-675`): `DkSampler` has
  min/mag filter (Nearest/Linear), mip filter (None/Nearest/Linear), wrap modes,
  lodBias/ClampMin/Max/**lodSnap**, `compareEnable` + `compareOp`
  (Never…Always, `:636-646`), border colour, `maxAnisotropy`, reduction mode
  (weighted/min/max). Our `make_sampler` (`descriptors.cpp:72-117`) maps guest words:
  linear mag/min when guest says so, compare from guest function — **and explicitly no
  anisotropy for compare samplers** (`:107`), which matches Maxwell practice; do not rely
  on aniso+compare.
- **Hardware PCF**: linear filtering + compare → filtered compare over the 2×2 texel
  footprint. This is production-proven here (guest sampler is linear; `shadow-system.md`
  §2: "compare sampler linear 2×2 PCF only"). In GLSL: `texture(sampler2DArrayShadow, vec4(uv, refDepth, layer))`.
- **Formats**: shadow maps are Z16 3-layer arrays (guest fmt 5 →
  `DkImageFormat_Z16`, `formats.cpp:42`); depth formats available Z16/ZF32/Z24S8/
  ZF32_X24S8 (`depth_peek_dk.cpp:93`); `comparison_format_info` (`formats.cpp:135`) gives a
  ZF32 view for RGBA8 placeholders. A native pass *can* sample scene depth as a float
  texture — precedent: the placeholder conversion path (issue #126).
- **GLSL via UAM** (`third_party/uam/README.md:20-31`): `#version 460`; explicit
  `layout(binding=N)` required for every UBO/sampler/image; **loose uniforms unsupported**
  (no location query) ⇒ native shaders take parameters only via UBOs; `textureSize`,
  `textureGather` (non-shadow), `texelFetch`, derivatives all used by in-tree shaders
  (`present_fsh.glsl`, `area_sample.h` helpers). `layout(pixel_center_integer)` is an
  error; `origin_upper_left` is a warning/no-op — mind `gl_FragCoord` Y convention
  (device-flag-defined) in any native full-screen pass.
- **Native passes**: build-time UAM compilation, embedded DKSH headers, `bind_shaders`
  (`backend.cpp:312-317`), UBOs via stream alloc (`TextUbo` precedent `:344-352`), reserved
  descriptor slots for renderer passes (`dk_surfaces.h:63-74`). Guest-shader substitution
  at draw level has precedent: depth-only PS (`draw.cpp:2825-2828`).
- **Runtime guest compilation**: guest GLSL→DKSH is compiled on-device (threaded) — so a
  *rewritten guest* shader needs no build-time step and can bake per-mode literals via the
  variant key. A *native* shader cannot be generated at runtime; its constants are fixed
  at build time and everything variable must arrive via UBO. This asymmetry drives §3.

Unverified (probe before relying, §6): `textureGather` on a *shadow* sampler in UAM output;
aniso+compare; `textureSize` on `sampler2DArrayShadow`.

## 3. Routes

### Route A — GLSL surgery on the guest mask (recommended first)

Replace the two compare calls with a direct helper, reusing the existing crossfade-path
writeback shape (both accumulators, tail intact):

```glsl
float wwhdShadowDirect(sampler2DArrayShadow t, vec4 p) {
    // p keeps the guest order used by wwhdShadowTap: (u, v, layer, compareDepth),
    // with the normal offset already applied to the projected position by earlier code.
    // Do not "fix" this to textbook (u,v,ref,layer) order — the decompiled convention
    // above is what the shipped kernel uses (area_sample.h wwhdShadowTap).
    return texture(t, vec4(p.xy, p.z, p.w - bias));
}
```

- One compare per pixel (hardware 2×2 PCF), **no derivatives at all** — removes the
  divergent-derivative hazard class and the unconditional alternate projections.
- `bias`: start with the existing receiver-bias floor only (or none) and A/B; the slope
  term exists to serve the *wide* kernel's off-centre taps — with one tap it is mostly
  the caster-bias story (§1.4.7).
- Keep guest normal offset, dither (measured zero amplitude; with both calls fed the same
  `p`, dedupe to one call like the existing `all(equal(q2,q1))` reuse), far-fade tail,
  predication, and all bindings/uniforms. Fail-closed shape checks already exist.
- Works identically in the GL/Vulkan lanes (shared `area_sample.h`) — but gate the new
  mode to deko first and fail closed elsewhere until each backend's compare filtering is
  verified (Metal depth-compare sampling is the risky one).

Cost expectation: strictly cheaper than today's kernel (12 taps + crossfade projections).
This route alone does **not** fix the 640-grid resampling — it pairs with §4.

### Route B — Route A + full-res primary surface

Scale the primary mask surface to 1280×720 host (extend `shadow_mask_surface` set, or a
mode-gated scale factor) so the compare runs per scene pixel; blur/shrink/enlarge draws
then operate at scaled sizes through the existing surface-scaling + `GuestTapsLevel0`
machinery. Risks: (i) every area-sample rewrite keyed to mask:depth ratio must be
re-derived for 1:1 (gather rays become identity; receiver centre-bilinear becomes a plain
sample — the rewrites must *disable*, not just retune, or normals skew); (ii) measured
cost of the *old* kernel at 1280 was +11 ms — with Route A's single tap the mask PS gets
~4× cheaper per pixel than that experiment, but the blur chain still runs full-screen
passes at 720p; measure before/after each sub-step. (iii) `uf_texNScale` for the blur
units changes with surface scale — handled by existing uniform scaling, verify by probe.

### Route C — native deko mask pass substituted at the guest mask draw

Fullscreen triangle, own VS/FS (build-time UAM), reading scene depth (ZF32 view), the
3-layer shadow array, and a UBO with inverse view-proj + cascade matrices + splits.
Substitute when the guest draw is the mask (identify by PS size 2112 / target surface,
precedent: depth-only substitution), write G/B (and R/A — see ownership probe) to the
*sampled* surface directly, and skip the guest chain draws (blur/shrink/enlarge into the
chain surfaces) in this mode. Cleanest end-state (one pass, full res, no resampling
anywhere) but the most new machinery: matrices must be captured from the guest uniform
block at that draw (stage bindings) or mirrored from hooks (`shadow_trace` already records
matrices — a host copy exists), Y-orientation must match what materials expect (probe:
compare G channel against guest-generated mask on a matched frame via `shadowprobe`),
and R/A ownership must be solved. Do only if A+B still crawls.

### Route D — per-material direct compare (true 3DS shape) — rejected

Rewriting every lit material PS to own a shadow unit (as the 3DS painter does with `Look`s)
means hundreds of guest variants, shader-manifest/template invalidation, unknown perf, and
it duplicates the light-buffer consumers' B-channel penumbra logic. No benefit over B/C
for the proven failure mode. Reject.

## 4. The non-shader half the shaders depend on (hooks)

Route A/B assume the maps themselves become 3DS-shaped, via existing hook points
(`interp_fx.cpp`, `gfx/shadow_crop.h`, `hook_027C8270`): fixed half-extents
(near ±1200 / far ±4000 around a centre 960 ahead of the eye, then tune), sun-axis light
view for **both** layers (New mode already freezes cascade 0), texel-snapped centre with
±0.2·reach hysteresis and 0.3° sun hold (anchor/snap machinery exists for near),
elevation clamp `way.y ≤ −0.45`, far casters = world lists (consistent-detail flag),
depth span from rotation-invariant need (existing crop depth logic) — **not** a blind
6000. The combined matrices reach the mask through `uf_remappedPS[6..17]` unchanged, so
the shader work and hook work are separable and A/B-testable in either order. Note the
middle cascade disappears in this mode (near+far only): layer indices in the guest compare
(`q.z` ∈ {0,1,2}) must be remapped by the rewrite (fold 1→near-width config, 2→far) or by
hooks repointing split thresholds — decide in the probe phase, do not assume.

Also: with fixed extents the middle/far sub-rect trick (`coarse_uv_ratio`) dies —
maps are full-frame per layer; `ratioLit` must be 1.0 in this mode or every middle/far
lookup samples the wrong quarter.

## 5. Verification plan (per route step, before any default change)

1. **Probes first**: `WWHD_DK_TRACE_FRAMES` + `TRACE_DRAWS` to list every consumer of
   640/320/160 surfaces and the sampler words (compare fn, lod clamp) on the mask unit and
   light-buffer units; `shadowprobe` captures to pin channel ownership (who writes R,
   in what order) and which mip level materials read. Answers §6 unknowns with data.
2. **Matched-pose A/B**: existing `outset_flicker2` replay + camonly/walkpose probes —
   static-point mask flips must collapse vs New; idle-vs-walk far flips unchanged
   (foliage sway is out of scope, §8 of companion doc).
3. **Visual-break checks**: acne/peter-panning at grazing sun (elevation clamp edge),
   cascade-boundary pop at ≥1000u straddling meshes, contact hardening at Link's feet,
   B-channel penumbra still soft (compare a softness-heavy view), GamePad-picture shadows,
   resScale 2× and docked profile, cutscene/example cameras with hardcoded splits.
4. **Perf gate**: interleaved `bench rec` at Outset clean, stock clocks; must hold ≥29.5 fps
   (3DS numbers do not transfer, companion §7).
5. **Cache hygiene**: `kTransVersion` bump, dksh_cache mirror, manifest/template note.

## 6. Open questions to probe (do not guess these in code)

- Exact mip level / LOD clamp materials sample on the light-buffer unit
  (`mip_chain` + sampler words), per material class if it differs.
- R (AO) channel: which draw writes it, blend mode, and whether chain passes carry it —
  decides whether Route C may write G/B only.
- Guest `DEPTH_COMPARE_FUNCTION` value on the mask's shadow unit (trace prints it).
- `textureGather`/`textureSize` on shadow samplers under UAM (tiny offline compile test
  via `tools/switch/dksh_cache` translate path, machine-side, no console needed).
- Whether middle-layer removal needs shader-side layer remap or hook-side split rewrite
  (depends on how `q.z` is produced in the decompiled body — visible in dumped GLSL).
- Far-fade tail semantics at the far split with fixed ±4000 extent (fade distances in
  `uf[18]` are guest-tuned for fitted far; may need rescale or disable).

Bottom line: Route A (single-tap direct helper inside the existing rewrite, tail and
predication intact) + §4 hooks is the smallest correct step; B only with the ratio-keyed
rewrites explicitly re-derived; C only if A+B measurably still crawls. Materials, caster
shaders, and the compare sampler plumbing need **no** changes in any route.

## 7. Putting it behind a Dev-tab radio (`ShadowMode::k3ds`)

The mode joins the existing three-way **Shadow mode** radio (Dev tab → "Shadows (A/B test)",
`overlay_switch.cpp:531-566`) as a fourth, saved, opt-in choice. Default stays **New** —
fresh installs are unchanged (AGENTS.md player-defaults rule); this is a Dev-tab A/B
option, not a `[dev]` variable, which also satisfies the rule that every A/B-testable
option needs a Dev-tab switch.

### 7.1 Plumbing (exact touch points, from the current code)

| File | Change |
|---|---|
| `runtime/src/gfx/renderer.h:219-228` | Append `k3ds` to `ShadowMode` (append-only; existing values unchanged). Redefine predicates per §7.2. |
| `runtime/src/gfx/deko/backend.cpp:2111-2128` | `shadow_mode_key()`: add `k3ds → "3ds"` (**critical**: the switch has no `k3ds` case today and falls through to `"new"` — an unhandled new enumerator would silently save/read as New). `set_shadow_mode()` already invalidates shader variants + logs on change; extend the log line with the 3ds state. |
| `runtime/src/platform/settings_switch.cpp:310-325` | Parse `switchShadowMode=3ds`; unknown values still log + fall back to New. Legacy `switchShadowStability` migration untouched. Saving needs no new code: the overlay already posts `hostui::set(kKeyShadowMode, key)` generically (`overlay_switch.cpp:558`). |
| `runtime/src/platform/overlay_switch.cpp:539-561` | Add 4th `kModes` entry `{k3ds, "3DS-style: fixed sun maps", "shmode_3ds", tip}`. **Critical**: the draw loop is hardcoded `i < 3` (`:551`) — a 4th entry is silently invisible until the bound becomes the array size. Update the `help()` text: in this mode Consistent shadow detail's crossfade is forced off (hard switch) and the fixed maps replace the crop holds. |
| `runtime/src/platform/debug_switch.cpp:462-469` | Accept `shadowmode 3ds`; extend the reply string with the 3ds state. Existing `shadowdiag` bits keep working in this mode (§7.2). |
| `runtime/src/gfx/switch_renderer.h:30-33` | Declaration comment update only (signatures unchanged; `shadow_mode_key` is reused). |

Help-tip draft (honest scope, per companion §8): *"Experimental: fixed-extent sun maps
(±1200/±4000 units, texel-snapped, camera-independent grid) with a hard cascade switch and
a single depth-compare tap — replaces the fitted cascades, crop holds and footprint kernel.
Wind-sway foliage motion is unchanged. A/B against New"*. Applies from the next shadow
pass; saved — same semantics as the existing three.

### 7.2 Predicate redesign and gate matrix

Do **not** simply add `k3ds` and let `shadow_stability() = mode != kOff` inherit the whole
baseline: crop holds would fight the fixed extents, and the crossfade/kernel would remain.
Recommended: `shadow_stability() == (kStability || kNew)`, new `shadow_3ds()`, and decide
every gate site explicitly (grep `shadow_stability()|shadow_motion_fix()` at implementation
time — the current sites are):

| Site | Today | In `k3ds` |
|---|---|---|
| `renderer.h` `shadow_full_mask()` | `= shadow_stability()` | `stability \|\| 3ds` (Phase 0/A keeps the P1 chain; revisit at Route C) |
| `shaders_dk.cpp` mask key bits (`:1390-1394`) | stability + motion bits | **+ `shadow_3ds()` bit** — without it, switching modes reuses the wrong compiled variant |
| Mask receiver rewrite (`shaders_dk.cpp:1490-1495`) | gated by stability | ON in Phase 0 (mask still half-res); re-derive at Route B (1:1). Its `shadow_motion_fix()` argument: pass `motion \|\| 3ds` pending what that flag toggles at impl time |
| Near/middle crossfade (`shaders_dk.cpp:1509`) | `shadow_uniform()` | **forced 0** (hard switch is the design point; the Picture toggle then has no crossfade effect in this mode — say so in help) |
| `coarseBox`, footprint kernel call (`:1518-1524`) | kernel always | `3ds` → new `rewrite_shadow_direct` (Route A); fail-closed fallback = today's kernel + one log line |
| `receiverBias` (`:1519`) | `shadow_uniform()` | floor-only variant (new rewrite parameter); slope term serves the wide kernel, not one tap |
| `surfaces.cpp` chain-surface scale (`:820`) | `shadow_full_mask()` | ON (Phase 0) |
| `surfaces.cpp` primary-surface scale (`:821,991`) | `shadow_motion_fix()` | OFF until Route B; then `(motion \|\| 3ds)` |
| `surfaces.cpp` near-map 2× (`:836`) | `shadow_stability()` | ON: `(stability \|\| 3ds)` — fixed ±1200 at 2048² ≈ 1.17 u/texel |
| `surfaces.cpp` surface cache key (`:905-906`) | stability/full-mask/motion bools | **+ `shadow_3ds()` bool** — without it, rescaled surfaces survive a mode switch with the wrong size |
| `interp_fx` `hook_027C8270` near fixed axis (`:3698`) | motion-fix, near ctx | `3ds`: fixed sun-axis for **both** near and far contexts (new branch; fixed-extent patch lives here) |
| `interp_fx` crop holds / near snap (`:3720-3727`) | `uniform && stability` | OFF in `3ds` (fixed extent replaces them; the existing clear path empties `g_crop_state` — verify it triggers under the redefined predicate) |
| `interp_fx` `farCoverage` (`:3727`) | `far && stability` | OFF in `3ds` |
| `interp_fx` `hook_027987BC` view-mode fix (`:4137`) | motion-fix | `3ds`: apply mode-2 sun-axis view to all cascade contexts |
| Split/fade 60 fps blend (`hook_027987BC` tail) | `split_blend_on()` | OFF in `3ds` — fixed splits must not be interpolated; gate at `split_blend_on()` |
| `hook_02736C10` far world-cast lists (`:4109`) | `shadow_uniform()` | **forced ON** during the pass in `3ds` (far map must contain world casters or the hard switch pops to lit) |
| `stabilize_far_cascades()` (`:4085`, gated inside — verify) | far mode-2 quantize | wanted in `3ds`; verify patch order vs the fixed-extent patch in the same pass |
| `update_shadow_bias_scales` (`:4027`) | `fixedReference = stability` | ON in `3ds` (`stability \|\| 3ds`), spans recomputed from fixed extents |
| Middle cascade (slice 1) draws | rendered in all modes | v1: keep rendering (wasted but correct); skipping = later optimisation (deko slice skip in draw path). Shader layer remap per companion §4 |
| `shadowdiag` bits | independent | remain valid A/B switches inside `3ds` (some become no-ops, harmless) |

Backend scope: `ShadowMode` is shared (`renderer.cpp`), the key/switch wrappers are
Switch-side (`deko/backend.cpp`), and the rewrite lives in shared `area_sample.h` but is
*applied* per backend translator. V1: `k3ds` is deko-only — other backends treat it as New
with a one-time log (closest behaviour, no silent wrong picture). Add the shared-rewrite
branch only when the direct helper is verified per backend (Metal compare filtering first).

### 7.3 Rollout order (each step independently A/B-able via the radio)

0. **Plumbing only**: enum + radio + key + predicates with `k3ds` mapped to New behaviour
   at every gate (log `[shadow] mode 3ds (plumbing only, behaves as new)`). Proves the
   switch, saving, variant invalidation and surface rescale with zero visual change —
   verify switching produces no picture change and no stale-variant artefacts.
1. **Hooks** (§4): fixed extents/snap/holds-off/forced far lists behind `shadow_3ds()`,
   shader still today's kernel. Gate: matched probes + fps.
2. **Route A shader**: direct helper behind `shadow_3ds()` in `rewrite_shadow_area` path.
   Gate: §5 probes (static flips collapse; acne/bias checks).
3. **Route B** (full-res primary) only if still crawling, with ratio rewrites re-derived.
4. Promotion to default is a separate, later decision against the §5 gates — the radio
   existing does not imply it.

Doc debt at implementation time (not now): `docs/shadow-system.md` mode description,
`docs/shadow-flicker-tasks.md` probe results, `kTransVersion` bump + dksh-cache mirror,
sealed-template re-distill note (§1.4.10).
