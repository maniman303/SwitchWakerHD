# The map screen's island pictures, and every zoom level of them

Research note, 2026-12-06. Evidence: one screenshot of the pause-menu map screen
(`build/shot_map_screen.png`, Outset Island selected) and the game's own data in the installed
2D pack, read against the decompilation. No other console command was sent.

This note answers one question: **how does the map screen get and prepare the island pictures for
all of its zoom levels?** The short answer is that it does not build a bigger island picture at all.
It reads the same 100 x 100 `rXX_b` / `rXX_Full` pictures the HD minimap uses, chooses one per sea
cell with a 49-frame texture-pattern animation, and draws it at different pane sizes, tints and paper
layers. The "200 x 200" and "7000 x 7000" in the screenshot are the map screen's own scale labels,
not texture sizes.

The note is written so the minimap's "Smooth island maps" path can reuse what is useful here later.

## The zoom levels of the sea chart

The pause-menu map has three chart scales and one further magnification of the island view. The
numbers are printed by the layouts themselves, in `T_Deco` text panes:

| view | coverage label | what is drawn | island picture |
| --- | --- | --- | --- |
| whole sea chart | `7000 x 7000` (`Map_00`, `T_Deco_00`) | the 7 x 7 grid of `P_MapUnopened_XX`/`P_MapTouch_XX` cells, grid lines, 11 special-island icons | none |
| one sea square | `1000 x 1000` (`BtnMapBalloon_00`, `T_Deco_00`) | the selected cell, the balloon small (`N_MapBig_00` scale 0.2) | `rXX_b` |
| island view | `200 x 200` (`BtnMapBalloon_00`, `T_Deco_01`) | the balloon at `N_MapBig_00` scale 1.0, its 206 x 206 picture pane | `rXX_b` |
| full zoom ("A" again) | no label (the animation hides `T_Deco_01`) | `N_MapBig_00`/`P_MapBase_00` scaled 1.0 -> 2.2, the 206 x 206 full pane -> 453 x 453, clipped by `P_ZoomMask_00` (511 x 511) | `rXX_Full` for 9 islands, otherwise `rXX_b` |

The screenshot is the **200 x 200 island view**: the balloon is at scale 1.0, `P_DummyMapBig_00`
(206 x 206 units) shows `r2c_b` (Outset), and `P_DummyMapFull_00` is present but at alpha 0. The
`P_MapBase_00` paper behind it supplies the wavy water pattern. Pressing A plays `FullZoomIn`, which
fades the big pane out and the full pane in; the full pane is 206 x 206 too but its group is scaled
to 2.2, so the 100 x 100 texture is drawn at about 453 x 453, with `ClothPattern_01` as a second
texture map.

### The numbers in the screenshot are layout text

The text is authored in the retail layouts (UTF-16 strings inside the `.bflyt` files):

* `Map_00.bflyt`, `T_Deco_00`: `7000 x 7000`.
* `BtnMapBalloon_00.bflyt`, `T_Deco_00`: `1000 x 1000`; `T_Deco_01`: `200 x 200`.

`ZoomIn` shows `T_Deco_01` (200 x 200) and fades `T_Deco_00`; `FullZoomIn` then hides
`T_Deco_01`. There is no 200 x 200 *texture* anywhere: the picture is 100 x 100, and 200 x 200 is
the coverage of the island view, just as 7000 x 7000 is the coverage of the whole chart and
1000 x 1000 is the coverage of one square. The whole sea is 7 x 7 squares of 100,000 world units;
the island picture covers 20,000 x 20,000 world units (the same 20,000 the minimap uses as
`HDM_ISLAND_SPAN`). In the chart's own labels one unit is 100 world units, so 200 x 200 is the
20,000-unit island picture, 1000 x 1000 is one 100,000-unit square, and 7000 x 7000 is the
700,000-unit sea. The game's balloon uses exactly those scales when it places the markers:
`updateTranslateScale` divides the picture pane's width by 100,000 (a square), `updatePointScale`
divides it by 20,000 (the island picture's span).

## Where the pictures live

Everything is in the installed 2D language pack, not in a 3D archive:

`content/Common/Pack/permanent_2d_<language>.pack` -> `BtnMapBalloon_00.szs` -> `timg/*.bflim`

The archive contains:

| file | size | format | use |
| --- | --- | --- | --- |
| `r01_b` .. `r31_b` (49 files) | 100 x 100 | BC5, `^t` (luminance + alpha), one surface, no mips | the island picture in the small and big panes |
| `r04_Full`, `r0b_Full`, `r0d_Full`, `r14_Full`, `r17_Full`, `r28_Full`, `r29_Full`, `r2c_Full`, `r2d_Full` (9 files) | 100 x 100 | BC5, `^t`, one surface, no mips | the full-zoom picture for 9 islands |
| `ClothPattern_01` | 128 x 128 | BC4, `^r` (luminance), one surface | the cloth weave over the full-zoom picture |
| `MapArea_00` | 64 x 64 | BC5, `^t` | the parchment/water paper behind the picture |
| `MapBalloon_00/01`, `MapDotLine_00`, `MapDecoLine_00`, `Ship_00`, ... | - | - | the balloon's frame, borders, ship marker |

The `rXX` is the sea room in lowercase hex (`r2c` = room 44 = Outset). The naming is exactly the
one the HD minimap composes in `hdm_sector_texture`:

* `BtnMapBalloon_00/r%02x_b^t#P_DummyMapBig_00`
* `BtnMapBalloon_00/r%02x_Full^t#P_DummyMapFull_00`

The files are tiny because the picture is a **luminance mask, not RGBA art**: the material maps the
luminance through a black-to-white colour ramp and takes the alpha from the texture. The map screen
therefore tints the same 100 x 100 shape at draw time; the colour is not in the texture.

### Which 9 islands have a `_Full` picture

The `MapPattern` animation (below) selects `_Full` for these frames only; every other frame uses
`_b` even at full zoom.

| frame (cell index) | room | texture | island |
| --- | --- | --- | --- |
| 3 | 4 | `r04_Full` | Gale Isle |
| 10 | 11 | `r0b_Full` | Windfall Island |
| 12 | 13 | `r0d_Full` | Dragon Roost Island |
| 19 | 20 | `r14_Full` | Fire Mountain |
| 22 | 23 | `r17_Full` | Greatfish Isle |
| 39 | 40 | `r28_Full` | Forest Haven |
| 40 | 41 | `r29_Full` | Cliff Plateau Isles |
| 43 | 44 | `r2c_Full` | Outset Island |
| 44 | 45 | `r2d_Full` | Headstone Island |

These are the 11 special island chart cells minus Forsaken Fortress (room 1) and Tower of the Gods
(room 26): the decomp's `hdSeaChartMenu_c` registers `G_Island_00`, `G_Island_03`, `G_Island_10`,
`G_Island_12`, `G_Island_19`, `G_Island_22`, `G_Island_25`, `G_Island_39`, `G_Island_40`,
`G_Island_43`, `G_Island_44` as the special chart groups. The 9 `_Full` files are precisely the
other 9 of those 11.

The `_Full` picture is the same 100 x 100 size. It is not an upscale; it is a different drawing: a
shaded relief with ridges and darker valleys. `r2c_b` is one flat tan silhouette; `r2c_Full` has
two main land tones and shading. That is the actual source of the "more detail" the map screen shows
at full zoom.

## How the game selects the picture (decomp path)

### 1. The pause screen builds the balloon and the sea chart

`hd_screen_menu_map_states.cpp`:

* `hdMenuMap_c::load` mounts the screen's archives and loads `MenuMap_00`; `createChildFromDescription`
  creates the children from the layout's `L_*` parts. Child 3 is the balloon
  (`L_BtnMapBalloon_00` -> `BtnMapBalloon_00`), child 9 is the sea chart (`L_Map_00` -> `Map_00`).
* `hdMenuMap_c::cacheMap` gets the sea-chart menu (`hdSeaChartMenu_c`) and its 49-cell grid.
* `openDemoEnter` finds the selected `HdPadMapCell`, gives the balloon its clip bounds, and calls
  `icons->showIslandAtOrigin(cell)`. That is the moment the island picture is chosen.
* `updateIslandChanges` refreshes the caption/animation when the selection, discovery or position
  changes.

`hd_screen_sea_chart_menu.cpp` loads `Map_00` (the 49-cell grid). The grid is the touch/selection
layer; the island close-up is not a grid cell, it is the balloon child. The `Map_00` layout has
only paper cells (`MapArea_00`), grid lines and 11 special-island icons (`MapIsland_00..10` at
`P_Island_XX`); it has no 49 island pictures.

### 2. The balloon chooses a frame, not a texture

`hd_btn_map_icon_extra.cpp`:

* `hdBtnMapIcon_c::createLayout` loads `BtnMapBalloon_00` and binds its animations.
* `showIsland(selection)` takes the cell's island index (0..48) and sets the frame of the balloon
  animation at slot 10/group 6 to it (`mapIconSetFrame(..., 10, 6, island)`); `hideIsland` resets
  it. The only balloon animation with 49 frames is `MapPattern`, so that frame is what picks the
  texture names below. `showIslandAtOrigin` also positions the balloon.
* `zoomPrimaryIn`, `zoomPrimaryImmediately`, `selectSecondaryImmediately`, `zoomSecondaryOut` and
  `updateZoomAnimation` drive the `ZoomIn` / `FullZoomIn` / `FullZoomOut` / `ZoomOut` states.

The actual texture selection is the `MapPattern` animation in `BtnMapBalloon_00.szs`
(`anim/BtnMapBalloon_00_MapPattern.bflan`), when read as the game's own animation data:

* It has **49 frames** (one per sea cell) and **58 textures** in its list.
* Three `FLTP` (texture-pattern) tracks target the materials `P_DummyMapSmall_00`,
  `P_DummyMapBig_00` and `P_DummyMapFull_00`.
* The small and big tracks give `r01_b` .. `r31_b` at frames 0..48.
* The full track gives `rXX_Full` at the 9 frames listed above and `rXX_b` at all the others.
* A visibility track shows `P_DummyMapSmall_00` during the 49 frames and shows `P_Unopened_00`
  after the pattern has been selected.

So the game does not swap a texture handle or copy a picture: the layout's material animation sets
a **texture pattern index**, and the layout renderer resolves that index to a `timg/<name>.bflim`
in the same archive. The 49 b files and the 9 Full files are all in `BtnMapBalloon_00.szs` for this
reason; there is no separate "full zoom" archive or second resolution.

### 3. The zoom animations change panes and scales

`BtnMapBalloon_00` is authored in 1280 x 720 layout units:

| pane | size (units) | texture / role |
| --- | --- | --- |
| `N_StandardPos_00` | 206 x 206 | the picture's slot |
| `P_MapBase_00` / `P_MapBase_01` | 206 x 206 | parchment paper (`MapArea_00`, a small 64 x 64 texture) |
| `P_DummyMapSmall_00` | 46 x 46 | the small picture (same `rXX_b`) |
| `P_DummyMapBig_00` | 206 x 206 | the island view picture (`rXX_b`) |
| `P_DummyMapFull_00` | 206 x 206 | the full-zoom picture (`rXX_Full`), second map `ClothPattern_01` |
| `P_ZoomMask_00` | 511 x 511 | the full-zoom clip |
| `B_BtnFullZoom_00` | 452 x 452 | the full-zoom button area |
| `W_MapBalloon_00` | 252 x 252 | the balloon frame |
| `T_Deco_00` / `T_Deco_01` | 150 x 20 | the `1000 x 1000` / `200 x 200` labels |

The animations, read from the game's `.bflan` files:

* `ZoomIn` / `ZoomOut` (5 frames): `N_MapBig_00` and `P_MapBase_00` scale 0.2 <-> 1.0; the small
  picture fades; `T_Deco_00` fades out and `T_Deco_01` comes in; `P_DummyMapFull_00` stays at
  alpha 0.
* `FullZoomIn` / `FullZoomOut` (5 frames): `N_MapBig_00` and `P_MapBase_00` scale 1.0 <-> 2.2;
  `P_DummyMapBig_00` alpha 255 -> 0; `P_DummyMapFull_00` alpha 0 -> 255; `P_ZoomMask_00` alpha
  0 -> 228; the balloon frame, tip and the 200 x 200 label are hidden.

The full pane has already been given the `_Full` texture by the pattern animation while it was
invisible, so the second zoom needs no new texture lookup.

## How the picture is drawn and "prepared"

There is **no CPU image preparation in the game** for the island art: no copy, no resample, no
upscale, no mip generation. The layout engine loads the `.bflim` surface and the GPU samples it
through the layout's texture UVs. What the game does prepare is the **material state**:

* `P_DummyMapSmall_00`: black `(0, 0, 0, 0)` -> white `(184, 132, 49, 255)`, one texture map.
* `P_DummyMapBig_00`: black `(40, 30, 5, 0)` -> white `(184, 132, 49, 255)`, one texture map.
* `P_DummyMapFull_00`: black `(5, 3, 0, 0)` -> white `(149, 105, 36, 255)`, two texture maps
  (`rXX_Full` + `ClothPattern_01`).
* `P_MapBase_00`: black `(224, 193, 95, 0)` -> white `(255, 255, 231, 255)`, `MapArea_00`.

The texture is BC5 luminance + alpha, so the shader interpolates luminance and alpha, then applies
the black-to-white ramp per pixel. The transparent texels let the paper (`P_MapBase_00`) show
through; the paper is a small 64 x 64 texture under the 206 x 206 pane, and its waves repeat across
the pane. The full zoom adds the
cloth map and uses a darker ramp, which is why it looks more textured and less yellow than the
200 x 200 view.

The archive texture is one 100 x 100 surface with **no mip chain**. At the 200 x 200 view the
100 x 100 source is drawn in a 206 x 206 pane: about **2.06 x**. At full zoom the same 206 pane is
scaled to 2.2, so the source is drawn at about **4.53 x**. Both are plain GPU magnification of the
100 x 100 surface; the map screen relies on the small scale and on the art/paper to look clean.

## Why the map screen looks better than the minimap's "Smooth island maps"

Both paths read the same `BtnMapBalloon_00` archive and the same 100 x 100 island masks. The
difference is scale, filtering, variant and layers:

| | map screen 200 x 200 view | map screen full zoom | minimap compact | minimap expanded |
| --- | --- | --- | --- | --- |
| source | `rXX_b` 100 x 100 | `rXX_Full` (9 islands) else `rXX_b` | `rXX_b` 100 x 100 | `rXX_b` 100 x 100 |
| on-screen size | 206 units | 453 units | 190 / 285 px (1280 / 1920 HUD) | 300 / 450 px |
| source scale | 2.06 x | 4.53 x | 1.9 x / 2.85 x | 3 x / 4.5 x |
| filtering | GPU bilinear, no mips | GPU bilinear, no mips | NoHalo 5x + median, then Lanczos downscale, mipmapped overlay | same |
| extra layers | paper (`MapArea_00`) + frame | paper + cloth + darker ramp + mask | mod parchment frame | mod parchment frame |

The map screen's 200 x 200 view is the one in the screenshot: it magnifies the raw mask only about
2.06 x, keeps the hard pixel edge, and puts the paper's waves behind it. The minimap's smooth path
takes the same mask to `max(500, panel pixels)` with NoHalo + median, then downscales it to the
panel; at 190-450 px the result is a softened silhouette. That is a filtering difference, not a
hidden higher-resolution source.

At full zoom the map screen has one genuine advantage: the 9 `_Full` relief drawings. The minimap
never requests them (`hdm_sector_texture(..., 0)` and the `@3` smooth path are both `_b`), so it
cannot show the ridges the map screen shows at full zoom. `_Full` is still 100 x 100 and is not a
sharper version of `_b`; the HD minimap's mod comment is right that it looks dark and dirty when
shrunk, but it is the variant the map screen uses for the full-size island.

## What the minimap can reuse later

1. **Use `_Full` where it exists.** The 9 frames above are the only islands with a relief drawing.
   Requesting `BtnMapBalloon_00/r%02x_Full^t#P_DummyMapFull_00` at the expanded/full size gives the
   map screen's full-zoom look; at compact size it would need a blend or should stay `_b`.
2. **Do not invent a 200 x 200 source.** There is none. The map screen's 200 x 200 view is a
   2.06 x draw of the 100 x 100 mask.
3. **Match the map screen's scale before adding filters.** For the 200 x 200 look, draw the raw
   mask at the panel's physical size (about 2 x, not a 500-px intermediate); the map screen's
   crispness comes from the small enlargement and the lack of a median blur.
4. **Consider the shader order.** The map screen interpolates the luminance/alpha texture and then
   applies the black-to-white ramp in the material. The port's `game_layouts::texture` decodes and
   tints to RGBA first; the minimap then upscales the tinted RGBA. Upscaling luminance+alpha and
   tinting afterwards (or doing it in the sampling shader) is closer to the game's own result.
5. **Paper and cloth are separate layers.** `MapArea_00` (64 x 64, paper/water) is behind the
   picture; `ClothPattern_01` (128 x 128) is the full-zoom weave. The minimap already draws its own
   parchment frame; adding the paper under the mask and the cloth at full size would reproduce the
   map screen's material look.
6. **Keep the world mapping.** `HDM_ISLAND_SPAN` 20,000 matches `updatePointScale`; the picture
   pane covers 20,000 world units and the square is 100,000. The map screen's `200 x 200` is the
   20,000-unit picture, not a texture dimension.

## A single-island cell image for the minimap

The map screen's single-island picture is not a `Map_00` paper cell: it is the balloon's
`P_MapBase_00/01` paper plus `P_DummyMapBig_00` (`rXX_b`) or `P_DummyMapFull_00`
(`rXX_Full` + `ClothPattern_01`). A generic SDK service that composes those panes into one image at
the extended minimap's size, and how the minimap would use it, is designed in
[map-cell-image-sdk.md](map-cell-image-sdk.md).

## Can the whole `7000 x 7000` sea chart be used in the "Smooth island maps" path?

Short answer: **no, not inside the smooth path as it exists today.** The whole chart is not an island
picture and not even a single texture. It is a layout composition of paper cells, grid lines and 11
small special-island icons (`Map_00`). The smooth path is a per-texture operation on one
`wwhd_hud_texture` image (the island mask); it has nothing to attach to in the chart.

### What the whole chart is actually made of

`Map_00.bflyt` is a 1280 x 720 layout whose chart box is **511 x 511 layout units**:

| part | pane / texture | size | role |
| --- | --- | --- | --- |
| chart box | `B_Area_00` | 511 x 511 | the chart's frame |
| 49 cells | `P_MapUnopened_00..48` | 73 x 73 each | the paper squares; material `P_MapUnopened_XX` uses `MapArea_00` (64 x 64 BC5), tinted `(255, 186, 0)` |
| touch overlay | `P_MapTouch_00..48` | 70 x 70 each | two maps: `MapArea_00` + `MapDecoFrame_00` (4 x 4); the `MapTouch` animation only fades this overlay |
| 11 special icons | `P_Island_00,03,10,12,19,22,25,39,40,43,44` | 32 x 32 (one 34 x 34) | `MapIsland_00..10` (32 x 32 BC5), tinted `(184, 132, 49)` |
| grid | `P_Grid_00..` | 4 x 514 / 4 x 392 | `MapLine_00` (4 x 392 BC5), tinted from dark brown to white |
| markers | `P_MapMark_00..` | 72 x 72 | `MapMark_01` (136 x 136, `^s` alpha) |
| ship | `P_DecoShip_00/01` | 50 x 50 | `MapShip_00` (32 x 32) |
| treasure marks | `P_TreasureGet_00..48` | 40 x 40 | `MapTreasureGet_00` |
| label | `T_Deco_00` | 180.8 x 26.6 | the authored text `7000 x 7000` |

There is **no `rXX_b` / `rXX_Full` texture in `Map_00.szs`** and no 49-island picture set. The
`MapTouch` animation (`Map_00_MapTouch.bflan`, bound once per cell group) only changes the touch
overlay's visibility and alpha; the `MapMarkLoop` animation only animates the markers. The only
island art at chart level is the 11
`MapIsland_00..10` icons, all 32 x 32, and they are special-island markers, not the 100 x 100
silhouettes from `BtnMapBalloon_00`.

The 11 icons are at the same cells as the special chart groups in the decomp
(`G_Island_00/03/10/12/19/22/25/39/40/43/44`): rooms 1, 4, 11, 13, 20, 23, 26, 40, 41, 44, 45.
Nine of those 11 are the islands with a `_Full` relief drawing; the chart icons themselves are still
only 32 x 32.

### Why it cannot feed the smooth path

1. **It is not a texture.** `wwhd_hud_texture(WWHD_HUD_GAME, path)` reads one `.bflim` from a layout
   archive. `Map_00/MapArea_00^t` is 64 x 64 paper; `Map_00/MapLine_00^t` is a 4 x 392 line;
   `Map_00/MapIsland_00^t` is a 32 x 32 icon. There is no `Map_00/the-whole-chart` texture to give
   the `@2..@4` smooth path.
2. **It has no 49 island silhouettes.** The 49 cells are paper; only 11 cells have a 32 x 32 icon,
   and those icons are not the 100 x 100 `rXX_b` art. The only 100 x 100 island pictures are in
   `BtnMapBalloon_00` (`rXX_b`/`rXX_Full`), which the smooth path already uses.
3. **The 7000 x 7000 is a label, not a render size.** The chart box is 511 x 511 layout units; the
   game draws it at 511 px in the 1280 x 720 layout. `7000 x 7000` is the chart's logical coverage
   (the same kind of number as the balloon's `1000 x 1000` / `200 x 200` labels). The game never
   renders a 7000 x 7000 image.
4. **A 7000 x 7000 image is not allowed and not useful.**
   - RGBA8 7000^2 = 196 MB; BC1 = 49 MB; BC3 = 98 MB.
   - The mod SDK allows at most **2048 x 2048 per image**, **32 images** and **16 MiB of decoded
     pixels per mod** (`docs/mod-sdk-v2.md`, "Limits"; `mods/ZeldaWWHDMods/docs/sdk/art.md`, HUD
     images).
   - The chart's source art is 64 x 64 paper, 4 x 392 grid lines and 32 x 32 icons. Composing it at
     7000 x 7000 would magnify those small textures about 14-16x; it would add no detail, only memory
     and blur.
5. **The game does not expose the composited chart.** A mod can read individual layout panes
   (`wwhd_game_pane_get("layout-pane:Map_00/P_MapUnopened_XX")`) and individual textures, and can
   draw them itself. It cannot ask the port for the finished chart as a texture; a screen capture
   would be a 1280 x 720 UI frame, not a clean 7000 x 7000 image.

### What could be done instead (still a new feature, not the smooth path)

1. **A whole-sea chart view at the minimap's panel size.** Compose the chart from `Map_00` parts:
   49 paper cells (`MapArea_00`, one image handle with 49 draws), the grid (`MapLine_00`, 8 lines),
   and the 11 `MapIsland` icons. The discovery state is available (`sector_discovered` for cells
   0..48), and the cell positions come from the `P_MapUnopened_XX` panes or from the 511-unit chart
   geometry. This is feasible with the existing HUD API; the whole chart is then ~14 unique images
   and ~60 draw calls, and at 190-450 px it is a downscale of the 511-unit layout. It is a
   **different view**, not an upscaler: the smooth `@3` path should not be applied to 64 x 64 paper
   or 32 x 32 icons; they are drawn near native size. The 13 extra images also compete with the
   mod's local island/chart/dungeon images under the 32-image cap, so a whole-chart view would have
   to release the sea images or share the paper handle.
2. **A whole-sea overview with all 49 island silhouettes.** Use the chart's paper/grid as the
   background, but draw the islands from `BtnMapBalloon_00`'s `rXX_b` at marker size (e.g. the
   73 x 73 cells or a little larger). The game's own chart does not do this; the mod could. At
   a 73 px cell the 100 x 100 mask is **downscaled** to ~0.73x, so the smooth upscale is the wrong
   direction here. This is an overview style, not the local island panel.
3. **Use the chart's paper as the local minimap background.** The useful part for the map screen's
   look is `MapArea_00` (64 x 64 paper/water), which the balloon already uses as `P_MapBase_00`.
   The minimap can draw that one texture under its island mask; it does not need the 7 x 7 chart or
   the 7000 x 7000 composition. The mod already has its own parchment frame; adding the paper is a
   small, separate change.
4. **Use the 11 `MapIsland` icons only as special-island markers** in a whole-sea view. They are
   32 x 32 and lower-resolution than `rXX_b`; they cannot improve the island close-up.

### Bottom line for the smooth path

The smooth path's input is the 100 x 100 `rXX_b` island mask (or `rXX_Full` when we add it), not the
chart. The whole `7000 x 7000` chart adds no island detail and cannot be a single texture or a
7000 x 7000 image within the SDK. If we want the map screen's look, the parts to reuse are the
balloon's `rXX_b`/`rXX_Full`, the `MapArea_00` paper and the `ClothPattern_01` weave; the 7 x 7
chart and its 11 32 x 32 icons are a separate whole-sea overview feature, not part of the island
upscaler.

## Evidence map (decomp and game data)

| what | where |
| --- | --- |
| pause map load, children, selected island | `decomp/wwhd_src/d/hd_screen_menu_map_states.cpp`, `hdMenuMap_c::load`, `createChildFromDescription`, `cacheMap`, `openDemoEnter`, `updateIslandChanges` |
| balloon layout, animations, showIsland, zoom states | `decomp/wwhd_src/d/hd_btn_map_icon_extra.cpp`, `hdBtnMapIcon_c::createLayout`, `initializePanes`, `showIsland`, `zoomPrimaryIn`, `updateZoomAnimation` |
| sea-chart menu, 49 cells, special chart groups | `decomp/wwhd_src/d/hd_screen_sea_chart_menu.cpp` |
| map tiles, scales, zoom/scroll | `decomp/wwhd_src/d/hd_screen_sea_chart_map.cpp`, `bindTilePanes`, `prepareZoomIn/Out`, `chaseTileScale` |
| texture pattern animation | `BtnMapBalloon_00.szs`, `anim/BtnMapBalloon_00_MapPattern.bflan`: 49 frames, 58 textures, `FLTP` tracks for `P_DummyMapSmall/Big/Full` |
| zoom animations | `BtnMapBalloon_00.szs`, `anim/BtnMapBalloon_00_ZoomIn/FullZoomIn/ZoomOut/FullZoomOut.bflan` |
| pictures | `permanent_2d_<language>.pack`, `BtnMapBalloon_00.szs`, `timg/rXX_b^t.bflim`, `timg/rXX_Full^t.bflim` (100 x 100 BC5) |
| paper/cloth | `BtnMapBalloon_00.szs`, `timg/MapArea_00^t.bflim` (64 x 64 BC5), `timg/ClothPattern_01^r.bflim` (128 x 128 BC4) |
| whole-chart parts | `Map_00.bflyt`: `B_Area_00` 511 x 511, 49 `P_MapUnopened_XX` 73 x 73 + `P_MapTouch_XX` 70 x 70, 11 `P_Island_XX` 32 x 32, `MapArea_00` 64 x 64, `MapLine_00` 4 x 392; `Map_00_MapTouch.bflan` only fades the touch overlay |
| labels | `Map_00.bflyt` `T_Deco_00` = `7000 x 7000`; `BtnMapBalloon_00.bflyt` `T_Deco_00` = `1000 x 1000`, `T_Deco_01` = `200 x 200` |
| HUD minimap source spec | `mods/ZeldaWWHDMods/hd-minimap/src/hd_minimap.h`, `hdm_sector_texture`; `runtime/src/mods/game_layouts.cpp`, `game_layouts::texture` |

## Open points

* The interactive GamePad map class (`hdSeaChartMap_c`) has 10 `SeaMapTile_l` slots with per-tile
  scales and is shared with dungeon floors. Its 10 slots are not needed to explain the island
  picture: every sea-chart cell still uses the same balloon and the same 100 x 100 masks. The
  exact role of the 10 slots on the sea chart (scroll/zoom tiles versus floors) is left open here.
* The special chart views (`TreMap_00` rXX_col_N, `Fairy_00`, `TingleTower_00`, ...) are separate
  from the island balloon. Their pictures are the treasure/helpful chart art, not the island
  close-up investigated here.
