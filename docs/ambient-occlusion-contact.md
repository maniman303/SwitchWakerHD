# Ambient occlusion and the dark aura behind characters

Status: **fixed** (deko3d / Switch). This is the game's own screen-space ambient occlusion (SSAO), not a
port-only pass; the fix narrows its occlusion range to the contact shadows it exists for.

## 1. The report

With ambient occlusion on, every character (Link and the NPCs) standing in front of a *shadowed* background
gets a dark, blurred copy of its own silhouette: an "aura" exactly around the body. It is visible only where
the background is in shadow (elsewhere the ambient term it darkens is too small to see), and if half the body
is against a shadow, only that half shows it. Turning AO off removes it. In AO terms the whole body was being
treated as touching the background, although a standing character only touches the ground with its feet.

This is not a port-only defect. Cemu's graphic-pack issue
[#600](https://github.com/cemu-project/cemu_graphic_packs/issues/600) has the same screenshots, and Cemu's
author confirms it happens on the console too; a higher internal resolution makes it *more noticeable*
(the port draws at 1.5x or 2x).

## 2. What the game's SSAO does

The effect is `agl::SsaoEffect` (`aglssao`), PS `44BDFD00` (1,584 bytes, hash `26870ca3f2e34dfa`). It is
identified by size and contents in `runtime/src/gfx/deko/draw.cpp` (`is_occlusion`), and on the Switch it
draws at **640x360** while the light buffer is 960x540: the soft look comes from that low resolution, not from
a blur pass (`wwHD_basic.baglssao` sets `blur_num = 0`).

The pass's parameters come from `Misc.bfres` → `wwHD_basic.baglssao` (an AAMP), read into `SsaoEffect`
(`decomp/wwhd_src/include/agl/SsaoTargetSet.h`). The shipped values are:

| parameter | value | meaning |
|---|---|---|
| `radius` | 0.03 | screen-space kernel scale |
| `ao_far` | 10,000 | distance (world units) where the AO radius reaches zero |
| **`dist_attn`** | **320** | **maximum distance the occlusion calculation affects (3.2 m at ~100 units/m)** |
| `density` | 1.1 | strength |
| `depth_offset` | 0.001 | centre-depth bias |
| `sample_pair_num` | 4 | 8 samples |
| `blur_num` | 0 | no SSAO blur pass |

The effect's own *constructor* default for `dist_attn` is **40** (0.4 m): the shipped file chooses 320, i.e.
3.2 m, which is much wider than a contact shadow. A character standing 1–3 m in front of a wall or floor is
therefore accepted as an occluder of that background, and the pass darkens a blurred copy of the character's
silhouette into it.

The pixel shader attenuates each sample by `1 - depthDifference * uf_remappedPS[1].z`. With the deployed
values that constant is `(far - near) / dist_attn = 9999 / 320 = 31.2469` (observed at run time; near = 1,
far = 10,000). The sample offsets (`radius`, the four kernel pairs) are the game's and stay unchanged.

## 3. The fix

`runtime/src/gfx/area_sample.h` (the source-rewrite layer shared by the renderers):

- the SSAO occlusion pixel program is in `kPrograms`: `{1584, 0xc2cae30e906b6255, {0, Fix::AoContact}}`
  (the Cemu program hash of `44BDFD00`; the deko3d key in `draw.cpp` is the other hash of the same bytes);
- `rewrite_ao_contact` multiplies the shader's `uf_remappedPS[1].z` by **8** (the game's eight uses of it).
  That makes the effective `dist_attn` `320 / 8 = 40` — exactly the effect's constructor default, 0.4 m.
  Only geometry actually touching a surface (feet on the ground, a body against a wall) now occludes it; a
  character 1–3 m in front of a background no longer darkens it, so the aura is gone. The kernel radius and
  weights are untouched, so AO elsewhere keeps the game's look, just with a contact-sized range.

Applied where the shader is translated: deko3d (`runtime/src/gfx/deko/shaders_dk.cpp`), Vulkan
(`runtime/src/gfx/vulkan/shaders.cpp`) and Metal (`runtime/src/gfx/metal_draw.mm`). The deko3d translation
cache's version is bumped to 9 (`kTransVersion`) so a record from an earlier session cannot rebuild the old
source; the new source has a new GLSL hash, so the offline DKSH cache simply compiles this one shader once.

On the console the log says, once:

```
[dk] pixel shader 44BDFD00 (1584 bytes): 8 rewrite(s) (gfx/area_sample.h)
```

## 4. Checking it / turning it off

- With AO on, stand Link (or an NPC) so a sun shadow is on the wall/ground behind them: the dark silhouette
  that followed the body is no longer there; the AO that remains hugs the feet and any surface they touch.
- For an A/B of the same frame, the Dev tab's **Skip ambient occlusion** (`g_skipAo`) turns the whole pass
  off; the aura disappears in the old build too, which is how it was identified. To compare the *range*
  instead, `[dev] WWHD_DK_AREA_FIX=0` keeps deko3d's sources as they were (it turns off every
  `gfx/area_sample.h` rewrite, so AO uses the game's 3.2 m again); it is a start-time switch, not live.
- The fix is in the shared source rewrite, so there is no player setting: it is the port's AO from this
  build on. To go back permanently, remove the `AoContact` entry from `kPrograms` and bump `kTransVersion`
  again so cached translations are rebuilt.

## 5. Why not exclude characters instead

Excluding characters from the AO (removing them as occluders in the depth copy) would also remove the
contact shadow under their feet and against walls, and would need a reliable actor mask in a renderer that
draws the whole scene into one depth. Tightening the occlusion distance is exact for the requested
behaviour ("AO only where the character truly touches") and leaves every other AO surface as the game drew it.
