# Radial screen blur instead of the previous-frame frame blur

## Goal

A built-in mod for the Switch/deko3d build that replaces the game's frame blur (`mDoGph`
`SHAKE_BLURE_RATE` / `SHAKE_BLURE_MATRIX`, drawn by `drawSceneOverlayPass` `02732D3C`) with a
current-frame radial blur:

- only the current frame is sampled; scene pass 13 is never read;
- the center of the screen stays sharp, the blur grows toward the edges;
- a dithered radial mask hides 8-bit banding;
- the simple version is a bilinear half-resolution downsample, a small Gaussian at that resolution,
  and a bilinear composite back;
- tree cuts, the Swift Sail, boss attacks and every other user of the same blur get the new look;
- Vulkan and Metal keep the original behavior;
- the decomp submodule is not modified.

## Scope

Phase 1 is deko3d/Switch only. The mod is a Switch-only built-in entry. On other platforms the
catalogue does not list it and the runtime hook keeps the original path.

Phase 1 is intentionally not a true sigma-varying Gaussian. The radial mask blends between the sharp
frame and a half-resolution blur; that gives a smooth, cheap "more blurred toward the edges" look. A
second (quarter-resolution) level can be added later if the edges need more blur.

## Trigger and state

The existing function hook `hook_02732D3C` (`tools/recomp/hooks.txt`, implemented in
`runtime/src/interp_fx.cpp`) is the entry point. It is the original `drawSceneOverlayPass`, so it
sees exactly the frames where the game wants its frame blur. **It must stay out of
`tools/recomp/switch_skip_hooks.txt`**: the players' build (`make_sd.py` -> `recomp.py` with
`WWHD_RECOMP_SWITCH_SKIP=1`) otherwise leaves the hook out of the recompiled code and the mod silently
never fires - its shaders still load (`embedded shaders: ... radial blur loaded`) and nothing requests them.
That was the 2026-12-03 report "the blur mod stopped working": `build/gen` had been re-translated from a
skip list that still carried this address.

While the mod is on and `mDoGph`'s blur flag (`0x101F4825`) is set:

1. read the rate byte (`0x101F4826`);
2. use it as the strength (`rate / 255`): it is the original overlay's alpha, and the tree cut's
   negative frames already wrap to 160..219, so the visible intensity matches what the game asked for;
3. post the strength to the renderer (`mods::radial_blur_request`);
4. write `0` to the rate for the original `f_02732D3C_orig` call, then restore it.

Step 4 keeps the original pass's side effect: it still copies the current frame into scene pass 13,
but the previous-frame overlay is drawn with alpha 0, so nothing is ghosted. If the mod is switched
off again, pass 13 is fresh and the original effect returns on the next frame.

If the flag is not set, the original function runs unchanged.

## Where the new pass runs

The HUD switch in `runtime/src/gfx/deko/draw.cpp` (around the `fxaa_scene` call) is the natural
point. It runs on the current shown picture, before the HUD is drawn, and `fxaa_scene`
(`runtime/src/gfx/deko/surfaces.cpp`) is the exact model: take the shown surface, run one full-screen
pass through a temp image, swap.

Changes:

- Extend the HUD-switch condition with `radial_blur_wanted()`.
- Before the optional FXAA call, run `radial_blur_scene(target, strength)`.
- Keep FXAA working afterwards: radial blur first, then FXAA if enabled.
- Add a frame-end fallback in `hud_mark_missed` / `copy_to_scan` for frames that never reach the HUD
  switch (cutscenes, a failed HUD guess). That fallback applies the blur to the final shown picture.
  It can blur a HUD on those frames, which is acceptable for the fallback.

The fallback is a new `radial_blur_frame_end(Surface* shown)`, unconditional with respect to FXAA.
`copy_to_scan` calls it for the shown picture on both the TV and GamePad paths, before the picture is
copied for showing. It only acts when a request is still pending, so the normal HUD-switch path
already cleared it. `hud_mark_missed` keeps its existing FXAA-only logic.

The original blur is applied before bloom/DOF; this pass is after bloom/DOF and before the HUD.
That composition difference is accepted for phase 1.

## Renderer pass

Add to `runtime/src/gfx/deko`:

### Images

- A cached half-resolution `SurfaceImage` for the blur (`g_radialImage`), created with `make_image`
  from the shown surface at `max(1, pw / 2)` by `max(1, ph / 2)`, with the same format.
- The sharp frame is snapshotted with the existing `feedback_copy(shown)` helper. The composite
  writes back into `shown->img`, so the sharp image and the destination are never the same image.
  This avoids a persistent full-resolution temp image.

### Passes

1. **Downsample** `sharp` into the half-resolution image with linear sampling. A trivial fragment
   shader (`radial_down_fsh.glsl`) is enough; the linear sampler does the bilinear downscale.
2. **Composite** `sharp` and the half-resolution `blurred` image into `shown->img` with the radial
   mask and dither (`radial_blur_fsh.glsl`).

Both passes use the existing present vertex shader (`present_vsh`, one full-screen triangle) and the
same state/barrier pattern as `fxaa_pass` (`backend.cpp`):

- `forget_state`, `sync_barrier(Fragments, Image, ReadAfterWrite)`, `commit_descriptors`;
- bind the destination as the only color target, set the viewport to its size;
- bind the textures with `kPresentLinearSamplerId`;
- draw 3 vertices.

### Shader

`radial_blur_fsh.glsl`:

```glsl
vec3 sharp = texture(sharpTex, uv).rgb;
vec3 blur  = 9-tap blur on blurredTex at 1.5 of its texels;   // half-res, so this is wide
float r    = length(uv - 0.5) * 2.0;
float m    = smoothstep(inner, outer, r) * strength * gain;
m += (interleavedGradientNoise(gl_FragCoord.xy + seed) - 0.5) / 255.0;
color = vec4(mix(sharp, blur, clamp(m, 0.0, 1.0)), 1.0);
```

- `inner`/`outer` are in normalized screen radius; implemented as 0.12 / 0.90 (the sharp center was
  0.18), the edges and corners reach full strength.
- `strength` comes from the game rate (`rate/255`): the rate is the original overlay's alpha, not a
  blur radius. It is multiplied by the mod settings strength (below; default 5 = the mask's 1.5x) and
  clamped at 1. The 9-tap kernel at 1.5 texels widens the blur.
- Dither is a per-pixel interleaved gradient noise; a frame seed avoids a fixed pattern.

### State and accounting

After the composite:

- `note_write(shown)` (it was drawn into by the pass) and `shown->syncWrite = sync_epoch()`;
- increment a `radialBlurPasses` counter (for the 5 s `[dk]` line and `perf_test`);
- do not swap the image; the views stay valid, so no `surfaceEpoch`/`textureEpoch` bump is needed
  for the target itself.

`radial_blur_scene` runs at most once a frame (its own frame mark, like `fxaa_scene`): a second HUD
draw cannot blur what is already drawn. `surfaces_frame_start` clears a request the previous frame
did not consume, so a stale request never blurs the next frame.

The half-resolution image is private to the mod. On format or size change, free and recreate it.

## Mod entry

`runtime/src/mods/radial_blur.cpp`:

- `bool radial_blur();`
- `void set_radial_blur(bool);`
- `float radial_blur_strength();` / `void set_radial_blur_strength(float);` — 0..10, the mod settings
  slider: 5 is the default (the mask's 1.5x), 10 is 3x, 0 is no blur.
- `float radial_blur_gain();` — `strength * 0.3`, the shader's mask multiplier (0..3).
- `void radial_blur_request(int strength);`
- `int radial_blur_peek();`
- `void radial_blur_clear();`

**Disable tree cuts blur** (on by default) keeps priority for tree cuts: its instruction hook at the
`StartShock` call removes `SHAKE_BLURE_RATE`, so a tree cut has no frame blur at all, not even the
radial one. With that mod off, a tree cut gets the radial effect like the other shocks.

`runtime/src/mods/manager.cpp`, only under `__SWITCH__`:

```cpp
{"radial-screen-blur", "Radial screen blur", "Gameplay",
 "Replaces the game's previous-frame blur with a current-frame radial blur: sharp in the center, softer "
 "toward the edges. Switch (deko3d) only. Off: the original frame blur.",
 "WWHD_MOD_RADIAL_BLUR", radial_blur, set_radial_blur, false, true}
```

- On by default: it is meant to replace the game's frame blur for every player.
- Saved as `mod.radial-screen-blur.enabled`; `WWHD_MOD_RADIAL_BLUR=0` turns it off for a run.
- **Blur strength** slider (0..10) in the mod's settings page (`overlay/overlay.cpp`, builtin_options),
  saved as `mod.radial-screen-blur.strength`, `WWHD_MOD_RADIAL_BLUR_STRENGTH=0..10` for a run.
- The host `mod_manager_test` count stays 28 because the entry is compiled only on Switch.

## Files

- `runtime/src/mods/radial_blur.cpp` (new)
- `runtime/src/mods/mods.h`
- `runtime/src/mods/manager.cpp` (`__SWITCH__` entry; saved strength)
- `runtime/src/interp_fx.cpp` (`hook_02732D3C` mod path)
- `runtime/src/gfx/deko/dk.h` (`radialBlurPasses` counter)
- `runtime/src/gfx/deko/dk_surfaces.h` (`radial_blur_scene` / `radial_blur_frame_end` declarations)
- `runtime/src/gfx/deko/surfaces.cpp` (scene function, cached half-res image, frame-end fallback)
- `runtime/src/gfx/deko/backend.cpp` (pass functions, shader load)
- `runtime/src/gfx/deko/draw.cpp` (HUD switch condition and call)
- `runtime/src/overlay/overlay.cpp` (the **Blur strength** slider in the mod's settings page)
- `runtime/src/gfx/deko/shaders/radial_down_fsh.glsl` (new)
- `runtime/src/gfx/deko/shaders/radial_blur_fsh.glsl` (new)
- `docs/radial-blur-plan.md`, `docs/tree-cut-shake-blur.md` (link/description)
- `CHANGELOG.md`

## Checks

- `tools/switch/build_switch.py` (Switch NRO; catches shader embedding and C++ errors)
- `mod_manager_test` on the host (count unchanged; no stubs needed)
- manual on the console later:
  - tree cut with the radial mod off/on, and with **Disable tree cuts blur** on/off (that mod wins for
    tree cuts: no blur at all while it is on);
  - the **Blur strength** slider at 0, 5 and 10 while a blur is on;
  - Swift Sail boost;
  - a boss attack that uses the frame blur;
  - 30 and 60 fps;
  - FXAA off and on;
  - dynamic resolution / a scaled internal resolution;
  - a cutscene with no HUD (frame-end fallback);
  - toggle the mod off during a blur and confirm the original effect returns without a stale frame.

## Risks

- **Image heap**: one half-resolution image per shown picture size (~0.9 MB at 720p RGBA8) plus
  `feedback_copy`'s full-size snapshot of the same picture (~3.7 MB), both persistent while the mod is
  used. The half-size image is freed and recreated on a size/format change, and after 300 idle frames
  or when the mod is switched off.
- **Pass order**: after bloom/DOF, before the HUD. Accepted for phase 1.
- **HUD fallback**: a no-HUD frame's frame-end fallback can blur a HUD if the HUD switch was missed.
  Accepted; the normal path is the HUD switch.
- **Rate semantics**: the rate is an alpha, not a radius. Using it directly as the strength keeps the
  original visible intensity, including the tree cut's wrapped negative frames.
- **60/120 fps**: the hook runs per drawn frame; the request is consumed by that frame's HUD switch
  or its frame-end fallback. No previous-frame history is involved.
- **Cross-renderer**: the entry and the pass are Switch/deko3d only. Vulkan/Metal keep the original
  path and do not list the mod.

## Rollback

Remove the mod entry (or switch it off). The hook's original path is untouched when the mod is off:
the rate is not zeroed, `f_02732D3C_orig` runs exactly as before, and pass 13 keeps its normal
contents.

## Status

Implemented in this change. First console look: the effect worked but read too light, so the blur was
widened from a 5-tap cross to a 9-tap kernel at 1.5 half-resolution texels and the sharp center
shrunk (inner 0.18 -> 0.12). The mask strength is the mod's **Blur strength** slider (0..10, gain
`value * 0.3`): the default 5 is the mask's 1.5x, 10 is 3x, 0 is no blur. Built and deployed
(Switch NRO, shaders embedded, on by default; `WWHD_MOD_RADIAL_BLUR=0` turns it off). The remaining
A/B checks below are still to run.
