# The small-tree cut: camera shake and frame blur

This note follows the effect from a cut small tree to the pixels, and says why it can look like the
game is stuttering at a steady 30 fps. It is the reference for the built-in mod **Disable tree cuts
blur** and the starting point for improving the shake algorithm.

## 1. The trigger

A small tree is a unit of the `dTree` packet (placed by `d_a_grass` / `d_a_obj_wood`). When Link's
sword reaches it, `dTree_data_c::WorkAt` (`decomp/wwhd_src/d/d_tree.cpp`, game address `025C6A58`)
runs its cut branch:

```cpp
mCut = 1;
anm->mCutAngleY = playerSwordMoveAngY;
anm->mFallSpeedXZ = gravity;        // the top falls along the sword's direction
anm->mFallSpeedY = initialCutSpeed;
...
startShock(&game->play.mVibration, 4, -33, &shock);   // shock = (0, 1, 0)
```

`-33` is `0xFFFFFFDF`. The camera-shake mask is `0x3E`, and `-33 & 0x3E = 0x1E`, i.e. every camera
effect except `SHAKE_BLURE_MATRIX (0x20)`:

| bit | flag |
|---|---|
| `0x02` | `SHAKE_POSITION` |
| `0x04` | `SHAKE_FOVY` |
| `0x08` | `SHAKE_BANK` |
| `0x10` | `SHAKE_BLURE_RATE` |
| `0x20` | `SHAKE_BLURE_MATRIX` (cleared) |

The GameCube source has the same call (`dComIfGp_getVibration().StartShock(4, -0x21, cXyz(0, 1, 0))`),
so the kick and the blur rate are original.

Addresses in this note are the decompilation's (the checkout's `cking.rpx`). The recompiler's hook
list uses the canonical USA addresses: the `StartShock` call is `025C6C50` there, and
`tools/recomp/builds.py` maps it to the checkout's `025C6C10`.

## 2. The vibration side

`dVibrationState_c::StartShock` (`d_vibration.cpp`, `025CB334`) copies the pattern for index 4 from
`CS_patt[4]`. (The decomp's `ext 025CB374` is the recompiler's symbol boundary for the same routine;
the rpx body starts at `025CB334`, and `build/gen`'s `f_025CB374` is the whole `StartShock`.)

```
{ rounds = 0, length = 7, pattern = 0xEC000000 }
```

`dVibrationState_c::Run` (`025CBB90`) turns it into `StartCameraShake(camera, 7, bits, 0xFFFFFFDF,
normalised(0,1,0))` on the first frame of the shock. `StartCameraShake` is
`CameraAccessorsHD::StartShake` (`d_camera.cpp`, `02515298`), which copies the 7 pattern bits into the
camera's `mShakeCyclePattern` (the HD buffers are five bytes; `shakeCamera` reads them from
`mShakeCyclePattern[1]`).

## 3. The camera shake

`dCamera_c::shakeCamera` (`d_camera_util.cpp`, `024FC108`) plays one 30 Hz frame per call:

- `bits = (cycle[idx] << 8) | cycle[idx + 1]` (`idx = pos >> 3`).
- For the four wave entries `[0.4, 0.9, 2.1, 3.2]` (rpx `0x1004A818`), a set mask bit adds
  `wave[i] * amp`; a clear bit shrinks `amp` by `0.43`.
- `res` is multiplied by `0.95 + cM_rndFX(0.05)` and its sign flips on every odd frame
  (`if (mShakeFrame & 1) res = -res`).
- `v = direction + (cM_rndFX(0.045), 0, cM_rndFX(0.045))`, and `v * res` is added to both the eye and
  the centre (a pure translation). `res` also feeds `mFovYShake` (`res * cM_rndFX(0.12)`) and
  `mBankShake` (`res * cM_rndFX(0.15)`, in degrees).

With `pattern = 0xEC000000`, length 7, and the nominal random factor 0.95, the seven frames are:

| frame | `res` after the sign flip | camera Y offset | `(u8)(int)(30 * res)` | previous-frame alpha |
|---:|---:|---:|---:|---:|
| 1 | -3.23 | -3.2 | 160 | 63% |
| 2 | +2.09 | +2.1 | 62 | 24% |
| 3 | -1.61 | -1.6 | 208 | 82% |
| 4 | +0.53 | +0.5 | 15 | 6% |
| 5 | -1.24 | -1.2 | 219 | 86% |
| 6 | +0.38 | +0.4 | 11 | 4% |
| 7 | 0 | 0 | 0 | 0% |

The random factor makes the numbers move by a few percent per cut; the pattern and the alternation do
not change.

## 4. The frame blur

`SHAKE_BLURE_RATE` calls `mDoGph_gInf_c::setBlureRate((u8)ftoi(30 * res))` and `onBlure()`
(`m_Do/m_Do_graphic.cpp`). The HD 3D layer's overlay pass, `drawSceneOverlayPass` (`02732D3C`,
`hd/hd_layer_3d.cpp`), then:

1. takes scene pass 13, which holds the frame drawn last time;
2. draws it over the current frame with alpha `sLayer3DOverlayAlpha / 255` (`0x101F4826`, the byte just
   written) through `sLayer3DOverlayMatrix` (`0x1048CF84`, the identity for this shock);
3. copies the result back into pass 13 for the next frame.

When the flag is off the pass clears pass 13, so the feedback trail is only alive during a blur.

The rate is a byte store. The negative shake frames therefore wrap to `256 - 96 = 160`, `256 - 48 =
208`, `256 - 37 = 219` — not zero. On frames 3 and 5 the screen is dominated by the previous frame.

Writing the feedback as `D[n] = (1 - a[n]) * C[n] + a[n] * D[n-1]` gives, approximately:

```
D0 ~ C0
D1 ~ 0.76 C1 + 0.24 C0
D2 ~ 0.18 C2 + 0.62 C1 + 0.20 C0     <-- mostly the previous frame
D3 ~ 0.94 C3 + ...
D4 ~ 0.14 C4 + 0.81 C3 + ...         <-- mostly the previous frame
D5 ~ 0.96 C5 + ...
D6 ~ C6
```

That is the stutter: the display shows frame 1 on frames 1 and 2, and frame 3 on frames 3 and 4,
while the camera is also alternating ±few pixels at 15 Hz. No frames are dropped; the effect itself
holds the opposite-phase image.

## 5. The port's frame-rate handling

- **30 fps (the default)**: `hook_02732D3C` (`runtime/src/interp_fx.cpp`) calls the original pass
  unchanged. The effect is the original 30 Hz one.
- **60/120/240 fps frame interpolation**: the camera's shake is removed from the blended base camera
  and the new step's shake is added on top (`runtime/src/interp_camera.h`, `blend_shaken`), so every
  drawn frame shakes as the 30 fps frame of that step does. The blur hook divides the alpha by the
  frames per step (`hook_02732D3C`, `WWHD_INTERP_BLUR=0` disables that scaling for a test).
- **True 60** (game logic at 60, decomp version): `shakeCamera` still advances its pattern on the
  tick30 step (the 30 Hz timer rule in `d_camera_util.cpp`); the frame's other steps hold the offsets.
  The shake is therefore still a 30 Hz pattern, and the interpolation path above is not involved.

## 6. Disable tree cuts blur (the built-in mod)

`runtime/src/mods/better_tree_cuts.cpp` is a built-in mod in `mods/manager.cpp`:

```cpp
{"better-tree-cuts", "Disable tree cuts blur", "Gameplay",
 "...", "WWHD_MOD_BETTER_TREE_CUTS", better_tree_cuts, set_better_tree_cuts, false, true}
```

On by default. The mod is an instruction hook at the `StartShock` call
(`tools/recomp/hooks_better_tree_cuts.txt`, `@025C6C50`; the EU build's instruction is `025C6C10`).
`runtime/src/mods/better_tree_cuts.cpp`'s `site_025C6C50` runs before the `bl`, with `r5` already
set to `-33`, and clears `SHAKE_BLURE_RATE (0x10)`:

```cpp
extern "C" void site_025C6C50(Cpu* c) {
    if (mods::better_tree_cuts()) c->r[5] &= ~0x10u;
}
```

(The `radial_blur` mod of section 9 only sees shocks that keep this rate, so this one wins for tree
cuts.)

The camera still does the position/FOV/bank kick; only the previous-frame overlay is left out. Off,
the original `-33` shock runs, bit for bit. The switch is in **Settings -> Mods -> Built-in** (saved
as `mod.better-tree-cuts.enabled`); `WWHD_MOD_BETTER_TREE_CUTS=0` turns it off for a run.

The hook serves both game builds: the normal one runs `WorkAt` recompiled, and the decomp build keeps
`WorkAt` recompiled because a function with an unmoved instruction hook is not replaced by its
decompiled body (`tools/recomp/recomp.py`, `decomp_kept`). The decomp submodule is not modified.

## 7. Reproducing and measuring

With the debug server on, `tools/switch/wwhd_debug.py info` prints the play address. During a cut:

```
peek <play+0x599C> 0x24        # vibration: pattern idx, pattern, length, rounds, flags, coord, frame
peek <play+0x4858> 4           # camera process pointer
peek <cam+0x248+0x554> 0x48    # mShakeLength/frame/direction, mEyeShake, mCenterShake,
                               # mFovYShake, mBankShake, mShakeFlags, mBlureType, mBlureTimer
peek <cam+0x248+0x5A0> 0x20    # mBlurePositionType, mBlurePosition, mBlureScale, mBlureAlpha
peek 0x101F4825 2              # mBlure, mBlureRate
```

Expect `length = 7`, `pattern idx = 4`, `flags = 0xFFFFFFDF`, and the rate sequence around
`160, 62, 208, 15, 219, 11, 0` on the original effect. With the mod on, `SHAKE_BLURE_RATE` is absent:
the camera fields still change but `mBlure` stays 0.

## 8. Directions for a better shake

- **Shorter, one-directional kick**: the alternating sign is what turns a thud into a 15 Hz strobe.
  A pattern with a few positive frames followed by a damped return (or a shorter 3-4 frame pattern)
  reads as an impact rather than judder.
- **Scale with the hit**: the tree cut uses the same amplitude as explosions and boss hits. A tree
  could use a smaller pattern (or scale `res` in `WorkAt`), while keeping the heavy ones as they are.
- **Blur magnitude, not signed value**: `30 * fabs(res)` (or a clamp to a sane maximum) removes the
  negative-byte wrap. It is a global change to every `SHAKE_BLURE_RATE` shock, so it needs a visual
  A/B on the other effects.
- **Blur along the motion**: the identity matrix overlays the previous frame in place. A blur matrix
  built from the camera's step-to-step screen-space delta would smear along the shake instead of
  double-exposing it. The `SHAKE_BLURE_MATRIX` path already has the fade-in plumbing for this.
- **Sub-step interpolation at 60 fps+**: the current `blend_shaken` holds a step's shake over its
  in-between frames. Blending `mEyeShake`/`mCenterShake` between the two steps (with the same sign
  convention) would remove the hold, at the cost of changing the 30 fps-equivalent frames.
- **A strength option**: an accessibility or "shake strength" setting can scale the pattern amplitude
  and the blur rate without touching the pattern tables. Keep it off by default for player defaults,
  as the port's settings rule says.

Any of these needs a console or Eden A/B; the FPS counter alone cannot tell this apart from a frame
pace problem.

## 9. Radial blur instead of the previous frame (built-in mod)

The built-in mod **Radial screen blur** (Switch/deko3d only, on by default) replaces the
previous-frame overlay with a blur of the current frame: sharp in the center, softer toward the
edges, with a dithered mask. It serves every user of the blur (tree cuts, the Swift Sail, boss
attacks), not only the tree cut. The guest side is the existing `hook_02732D3C`: the rate byte is used
as the strength and the original pass still runs with a zero rate, so scene pass 13 stays fresh
without the blend. The renderer applies the blur at the HUD switch, or at the frame end when no HUD
switch came. The design, the pass placement and the A/B list are in
[docs/radial-blur-plan.md](radial-blur-plan.md). Its **Blur strength** slider (0-10, default 7.5) is in
the mod's settings page.

**Disable tree cuts blur** (on by default) wins for tree cuts: while it is on, its instruction hook
removes `SHAKE_BLURE_RATE` from that one shock, so a tree cut has no frame blur at all, not even the
radial one. With that mod off, a tree cut gets the radial effect like the other shocks.
