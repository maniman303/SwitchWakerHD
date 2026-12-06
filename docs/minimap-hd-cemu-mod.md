# The Cemu "Minimap HD" pack: how it gets and draws its pictures

Reference for the port's HD minimap (issue #121). The pack is Chironeyes' *Minimap HD* 1.4 for
Cemu (`graphicPacks/WindWakerHD_MinimapHD/rules.txt` + `patch_map.asm`, EU `B7E748DE` and US
`475BD29F`), MIT. This note records what its image and rendering path actually does, because the
port's own minimap is a code-mod port of the same pack and must draw the same pictures.

## It is a code patch, not a texture pack

`rules.txt` declares one code cave and **no texture replacement**: the only `[TextureRedefine]`
section at its end has `formats = 0x001` and `formatsExcluded = 0x001`, a pattern that matches no
texture, used only to defer preset changes until a restart. The pack ships no Nintendo texels and
no upscaled copies (see `ASSET_PROVENANCE.md` in the pack: "Original Nintendo texture pixels ...
are not bundled as standalone assets").

## Retrieving images

The patch hooks the game's multi-archive accessor (`0x02873EF8` EU, `0x02873638` US) and answers
two kinds of request by name:

- `timg` (a texture): from its own table of 14 image buffers (`_resourceTextures`, `_resourceBlob`) -
  project-created UI art plus two native placeholders it fills at runtime - or a **pass-through to the
  native archive**. The two native textures it needs but may not ship are captured when the game
  itself loads them and copied into its own buffer: the compass `MapItemIcon_02^l.bflim` and the wind
  displacement `WindArrowID_00+r.bflim` ("resource signatures, and placeholders for resources resolved
  from the installed game").
- `blyt` (a layout): a **reconstructed copy** of one of four native layouts - `Main_00`,
  `Shortcut_00`, `TreMap_00`, `MenuMap_00` - built from the player's own bytes plus the fields the
  patch adds ("Generated COPY programs reconstruct two layouts ... from the user's validated native
  Main/Shortcut bytes plus our added fields"). The native archives stay read-only.

At runtime it also creates its own map object (`dMap_c`, allocated `0x168` bytes, constructor
`0x02637DE4` EU, region-shifted) because the native one belongs to the GamePad map page; the private
one can be driven while that page is closed.

## What the island "map" is

The balloon layout `BtnMapBalloon_00` is authored in **1280 x 720** layout units:

| pane | size (units) |
| --- | --- |
| `N_StandardPos_00` (the map's slot) | 206 x 206 |
| `P_MapBase_00` / `P_MapBase_01` (parchment) | 206 x 206 |
| `P_DummyMapBig_00` (compact island picture) | 206 x 206 |
| `P_DummyMapFull_00` (zoomed island picture) | 206 x 206 |
| `P_DummyMapSmall_00` (thumbnail) | 46 x 46 |
| `W_MapBalloon_00` | 252 x 252 |

Those picture panes are named *Dummy* because their texture is the game's per-sector art: the
material `P_DummyMapBig_00` names one texture, `r01_b^t.bflim`, and the game swaps in the current
sector's `rXX_b` (`_Full` for the zoomed pane). **Every one of those pictures is 100 x 100** in the
installed 2D pack (the treasure charts' `rXX_col_N` too; only the dungeon floor plans are larger, up
to 780 x 780). The pack changes nothing about that.

The pack does not draw those panes itself. Each HUD tick it asks the native map object for the
current island ("native island texture and geometry", `0x02637A5C` EU), sets the native local-map
projection and markers (`0x02638F80`, `0x026397C8`, `0x02639CF0`), and moves the map's
`N_StandardPos_00` node from the GamePad balloon layout into the **TV main HUD** (`Main_00`) with a
private layout build (`0x0263A214` EU). The game's own layout renderer then draws the island picture
and the native map object's markers.

## Rendering and "upscaling"

There is **no image upscaling anywhere in the pack**. No code copies, resamples or filters a
texture; no texture is redefined; the render resolution is not changed.

What the pack does control is *layout geometry*: the moved slot is scaled to `0.95` of its native
206 units in the compact view, and the game's own zoom animation (`1.0` -> `2.2`, with the pack's
`0.64` overall scale at zoom 3) governs the expanded view. One layout unit is one pixel of the TV
HUD target at 720p (Cemu scales the finished frame to the window). At most this magnifies the
100 x 100 sector picture by about 2x in the compact view and 4-5x expanded - with the game's plain
sampling, no sharpening and no synthetic detail.

That is what the released screenshots show: a soft yellow island silhouette with its ink label on
the dark map background. The sharp screenshots of the pack are its **dungeon** maps, whose native
pictures are 200-780 px wide.

The pack also hides the balloon layout's own decoration on its private pane (the balloon backing,
the dot-line borders and the `T_Deco` labels: `_cleanOwnedPane`, `_hideMapBorders`) and draws its own
parchment frame and optional dark backdrop instead. So the island presentation is the sector picture
on the project's frame - exactly what the code-mod port draws.

## Consequence for the port

The port's HD minimap is the same pack's code-mod port, drawing the same `rXX_b` / `rXX_Full` art
through `wwhd_hud_texture(WWHD_HUD_GAME, ...)`. Its 100 x 100 source is the game's limit; no upscaler
can add detail the source does not have.

What *is* different is an addition of the port's mod, not of the Cemu pack: the mod's **"Smooth
island maps"** option appends `@3` to the texture name. The port answers it with **NoHalo + median**,
the owner's GIMP recipe: a NoHalo upscale and then a median blur (circle, radius 6, percentile 50,
alpha percentile 50). It turns the pixel staircase into clean, round edges without the wiggles the
edge-directed upscalers (xBRZ, Super-xBR, Anime4K) produced on these flat silhouettes - see
[pixel-art-upscaling.md](pixel-art-upscaling.md) for the method, the research and the comparison.

### Why a 500 px picture still looked soft

The HUD draws the minimap panel at **190 (compact) or 300 (expanded) of its 1280 HUD units**, so on a
1280-wide TV picture the panel is 190/300 px; on a 1920-wide one 285/450 px. A 500 px texture is
therefore minified 1.7-2.6x. The overlay's sampler is trilinear over a mip chain, and a 2.6x reduction
asks for LOD 1.4: it blends the 250 and 125 px mips, *below* the 190 px display. The picture was
effectively rendered at ~175 px and stretched - that is the softness. **500 not being a power of two is
not the cause**: deko3d handles NPOT images and their mips; the mip *selection* was.

Two other changes came with it:

- The layout art's transparent texels are bled with the visible colour (two 3x3 passes) before the
  upscale, and a fully transparent mip texel keeps its neighbours' colour instead of black. (The dark
  edge around the island is part of the game's own artwork, not this.)
- The overlay's mipmapped sampler uses a -0.5 LOD bias and 16x anisotropy for the small reductions that
  remain (the compact panel drawn from the expanded panel's picture).

### The display-sized picture

`fork::upscale_smoothed` (`game_layouts_fork.cpp`) scales the picture to the size the HUD draws it at:

- **NoHalo** (Nohalo level 1: the 2x subdivision then bilinear) enlarges the source to `max(500, panel
  pixels)`, then GIMP's **median blur** (circle radius 6, percentile 50, alpha percentile 50) smooths
  the staircase (`runtime/src/mods/nohalo_median.cpp`);
- if the panel's physical size (`300 * TV picture width / 1280`, from `overlay::hud_scale`, set by the
  present pass each frame) is below that result, a **Lanczos-3 downscale** (premultiplied, the support
  widened by the ratio so it low-passes) reduces it to the panel's pixels.

At a 1280-wide window a 100 x 100 island becomes 300 x 300; at 1920 it becomes 450 x 450; before the
first present, or on a window over ~2000 px, the 500 px rule stays. The expanded panel then samples the
picture nearly 1:1, and the compact panel reduces it only ~1.6x through the mip sampler instead of 2.6x.

The median is byte-identical to GIMP 3.2's filter on every visible texel (the only difference is the
colour under fully transparent texels, which the port keeps for the mips; GIMP zeroes it), and a picture
already 500 px or larger on its long side is left exactly as it is.

The mod's option is therefore meaningful: off draws the raw layout picture, on draws the display-sized
NoHalo + median one. A sharper island map needs *new art*: these filters remove the pixel staircase but
cannot invent detail the 100 x 100 source does not have.

## Licensing

The Nohalo subdivision in `runtime/src/mods/nohalo_median.cpp` is ported from GEGL's nohalo sampler
(N. Robidoux; LGPL-3.0-or-later); the median follows GEGL's `gegl:median-blur`. The LGPL part stays
under its own license; this project's files remain under the MPL-2.0.

## Addresses and evidence

| item | EU | US |
| --- | --- | --- |
| resource accessor hook | `0x02873EF8` | `0x02873638` |
| HUD tick hook | `0x02676E18` | `0x02676714` |
| map init capture | `0x02679E24` | `0x02679720` |
| private layout build | `0x0263A214` | `0x02639B10` |
| map destructor | `0x026375FC` | `0x02636EF8` |
| island record -> map ("texture and geometry") | `0x02637A5C` | region-shifted |
| map object constructor | `0x02637DE4` | region-shifted |
| local-map projection / Link / boat marker | `0x02638F80` / `0x026397C8` / `0x02639CF0` | region-shifted |

Pack contents: `_resourceBlob` holds `Main_00.bflyt`, `Shortcut_00.bflyt`, `TreMap_00.bflyt`,
`MenuMap_00.bflyt`, the project textures and the `WindArrowID_00+r.bflim` /
`MapItemIcon_02^l.bflim` placeholders. Layout picture sizes are from `BtnMapBalloon_00`'s `pan1` /
`pic1` records (the port reads the same records in `runtime/src/mods/game_layouts.cpp`).

See also [map-screen-island-art.md](map-screen-island-art.md): the pause-menu sea chart's island
pictures, the 7000 / 1000 / 200 chart scales, the `_b` versus `_Full` variants, the 9 islands with a
full-zoom relief drawing, and why the whole `7000 x 7000` chart cannot feed the "Smooth island maps"
path (it is a layout of paper cells and 11 32 x 32 icons, not a 49-island texture).

For the single-island cell itself, see [map-cell-image-sdk.md](map-cell-image-sdk.md): a generic
`wwhd_hud_layout_image` service that composes the balloon's paper and island panes (and the full
pane's cloth) into one extended-minimap-sized picture, plus how the minimap would use it.
