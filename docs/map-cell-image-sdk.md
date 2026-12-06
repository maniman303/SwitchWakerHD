# A single-island cell image for mods: SDK design

Research/design note, 2026-12-06. Follow-up to
[map-screen-island-art.md](map-screen-island-art.md). No implementation yet.

The goal: the minimap (or any mod) asks for **one good picture of the island the player is on**,
at the size of an extended minimap panel, and draws it. The map screen itself is not available
during gameplay, so the picture has to be composed from the installed 2D pack.

## First: the `Map_00` paper cell is not the island picture

A `Map_00` cell (`P_MapUnopened_XX`, 73 x 73) is only the chart's **paper**. It uses
`MapArea_00` (64 x 64) and has no island silhouette. The chart's only island art is 11 special
32 x 32 icons (`MapIsland_00..10`). Selecting a cell makes the map screen create a separate
**balloon** child layout, `BtnMapBalloon_00`; that is where the single-island picture lives.

The single-island cell is these panes of `BtnMapBalloon_00`:

| pane | natural size | texture | role |
| --- | --- | --- | --- |
| `P_MapBase_00` | 206 x 206 | `MapArea_00` (64 x 64) | the paper/water under the island |
| `P_MapBase_01` | 206 x 206 | `MapArea_00` | the second paper layer |
| `P_DummyMapBig_00` | 206 x 206 | `rXX_b` (100 x 100) | the 200 x 200 island view |
| `P_DummyMapFull_00` | 206 x 206 | `rXX_Full` (100 x 100) + `ClothPattern_01` (128 x 128) | the full-zoom island view; the cloth map's UVs tile 3 x 3 |

`N_MapBig_00` is authored at scale 0.2; the map screen's `ZoomIn` scales it to 1.0 (the 200 x 200
view) and `FullZoomIn` to 2.2 (the 453 x 453 full view). The panes' **natural** size is 206 x 206.
The island picture is the 100 x 100 mask; the paper is 64 x 64; the cloth is 128 x 128. That is the
detail ceiling. The picture can be rendered at 512 or 1024 for an extended minimap, but it cannot
gain detail the sources do not have; the 9 `_Full` relief drawings are the best island art.

The map screen's 200 x 200 screenshot (Outset) is the `P_DummyMapBig` picture over the paper; the
full zoom is `P_DummyMapFull` (`_Full` for the 9 islands) over the paper, with the cloth.

## Why the current SDK cannot return it

The guest HUD API today offers:

* `wwhd_hud_texture(WWHD_HUD_GAME, "<Layout>/<texture>[#<material>]")`: **one** layout texture,
  optionally tinted by one material, optionally smoothed (`@2..@4`).
* `wwhd_game_pane_get("layout-pane:<Layout>/<pane>")`: one pane's frame, first texture name,
  visibility, alpha; no material name, no second texture map, no UVs, no natural size.
* `wwhd_hud_emit`: draws rectangles/images, one texture per element; alpha/additive only.

The **200 x 200 view can already be approximated today** with two images:
`wwhd_hud_texture("BtnMapBalloon_00/MapArea_00^t#P_MapBase_00")` behind
`wwhd_hud_texture("BtnMapBalloon_00/r%02x_b^t#P_DummyMapBig_00")`, drawn at the same rectangle.
That is paper + island, with the material tints, and covers the screenshot's cell. What the
current API cannot do is the full-zoom cell: the second paper layer, the two-map
`P_DummyMapFull` material, the cloth's 3 x 3 tiling and the natural pane size/UVs. The full
pane's cloth is a two-map material, which the HUD's alpha/additive blend cannot reproduce
exactly. A generic composition service is the smaller, reusable answer for the full cell.

The map screen itself cannot be captured during gameplay: the pause-menu balloon only exists while
the pause menu is loaded, and the HUD mod draws during sailing. The picture must come from the 2D
pack, like the current island art.

### What works today without an SDK change

* The 200 x 200 view: draw `BtnMapBalloon_00/MapArea_00^t#P_MapBase_00` (paper) and
  `BtnMapBalloon_00/r%02x_b^t#P_DummyMapBig_00` (island) at the same panel rectangle, at the
  panel's display size, without the 500-px NoHalo+median intermediate. That is the map screen's
  200 view (minus its frame/labels) and should already look much closer than the current flat
  smooth path.
* The 9 `_Full` islands can be drawn today as `BtnMapBalloon_00/rXX_Full^t#P_DummyMapFull_00`
  as the top image; its material tint is the full pane's tint, and the cloth is omitted. The
  cloth is the part that needs the service.

### What needs the service

* One image/cell instead of two/three draws.
* The full pane's two material maps and the cloth's 3 x 3 tiling.
* The natural pane frames/UVs and a generic pane list (paper, second paper, island).
* The same call for other layouts/panes (item icons, chart cells, dungeon plans).

## Proposed generic SDK extension

Add one HUD service:

```c
/* v1: one image of a list of the game's own picture panes, composed at the HUD's display size.
 * panes: "<Layout>/<pane>" names separated by '\n' (1..8, all pic1 panes), bottom first;
 *        the first pane defines the cell.
 * override: "" or "<Layout>/<texture>[#<material>]"; replaces the first texture map of the
 *           last pane (the island picture). The material/tint of the pane stays.
 * width, height: the cell's size in HUD layout units (1280 x 720); 0 = the pane's natural size.
 * flags: bit 0 = the smooth island picture (NoHalo + median on the overridden map).
 * Returns an owned image handle (release with wwhd_hud_release; 0 on failure). */
u32 wwhd_hud_layout_image(const char* panes, const char* override,
                          u32 width, u32 height, u32 flags);
```

The call is generic: it knows nothing about islands, sea cells or the minimap. Any mod can render
any list of `pic1` panes from any layout in the 2D pack. The minimap uses it with:

```
panes:
  BtnMapBalloon_00/P_MapBase_00
  BtnMapBalloon_00/P_MapBase_01
  BtnMapBalloon_00/P_DummyMapFull_00     (or _Big_00 for the 200 view)
override:
  BtnMapBalloon_00/r%02x_Full^t#P_DummyMapFull_00
  (or r%02x_b#P_DummyMapBig_00; the 40 islands without _Full use _b in the full pane)
```

The result is one image: paper + island (+ cloth), exactly the map screen's cell without its frame,
labels and markers. The mod draws its own parchment frame on top.

### Limits and versioning

* Image size: the host caps at 2048 x 2048; the per-mod quota stays 32 images / 16 MiB decoded.
  One 512 x 512 cell is 1 MiB; 1024 x 1024 is 4 MiB.
* Pane list: at most 8 panes, names as in the existing `layout-pane:` keys (64-byte limit each);
  the whole request string at most 512 bytes.
* `wwhd_setting_get("layout-image.version", WWHD_SETTING_U32)` returns 1 on a host with the
  service, 0/absent otherwise. The mod falls back to the old `wwhd_hud_texture` path on 0.
* The service is an import, like `wwhd_hud_texture`; a mod built with it is for a port with the
  service (the built-in HD minimap ships with the same port). A package for older ports should
  not use the import or should ship a fallback build.

## Host implementation sketch

### 1. More of the layout picture pane

`runtime/src/mods/game_layouts.cpp` already parses a `pic1` pane's frame, first texture and
material. The data it needs is in the same section:

* `+0x54`: four vertex colours (RGBA).
* `+0x64`: `u16` material index.
* `+0x66`: `u16` texture-map count (1 or 2).
* `+0x68 + 32 * map`: four UV pairs (u, v) for that map.

For `P_DummyMapFull_00`, map 0 is `rXX_Full` with UVs 0..1 and map 1 is `ClothPattern_01` with
UVs 0..3. `P_DummyMapBig_00` and `P_MapBase_00` have one map with UVs 0..1.

Extend `game_layouts::Pane` with:

* `natural_width`, `natural_height` (`width / scale_x`, `height / scale_y`; the authored 206);
* a small `std::vector<Map>` (`texture`, four UV corners, material map index);
* the material name (already) and the material's map list/flags (already has the texture names).

No change to the file format; the data is already in the archive.

### 2. Compose the pane list

For a list `[paper, paper2, island]`:

1. Find each pane in its layout; require `pic1`; use the natural size and the pane's centre. The
   listed panes are rendered explicitly: a pane the static layout has hidden or animated to alpha
   0 (the full-zoom pane in `BtnMapBalloon_00`) is still drawn because the caller asked for it.
2. The first pane is the cell; the later panes are placed by their centre relative to the first
   (for the balloon paper/island both centres are the same; the parent `N_MapBig` scale 0.2 is
   ignored because the picture is rendered at its natural 206 x 206).
3. For each output pixel, for each map, sample the texture at the map's UV rectangle (wrap for
   the cloth's 0..3 tiling, bilinear), apply the material's black-to-white ramp and the vertex
   colours/alpha, then blend the maps in order.
4. For the second map (the cloth), the game's material shader combines two texture stages. The
   first map is the relief; the cloth is a luminance weave. A `map0 * map1` multiply for the
   colour, with map0's alpha, is a close approximation; validate it against a full-zoom map
   screen capture. If exactness matters, the two-texture stage table
   (`MaterialPixelUniforms` / `MaterialGpuState`) has to be ported, or the game's own renderer
   used (below).
5. If `flags & SMOOTH`, run `game_layouts::nohalo_median` on the overridden island map (map 0 of
   the last pane) at the output size; the paper and cloth stay linear. This is the existing
   recipe, now applied before compositing rather than to the whole picture.
6. Bleed transparent texels (the existing `bleed_transparent`) and return straight-alpha sRGB
   `Image`, like `game_layouts::texture`.

The output size: the request is in HUD layout units; the host multiplies by the current
`overlay::hud_scale` (the same scale the existing `@3` path uses) to get the display-sized image.
The mod draws the image in those layout units, so it is 1:1 on the panel.

### 3. Service and guest header

* `runtime/src/mods/guest_mods.cpp`: `svc_hud_layout_image(Cpu*)` reads the pane/override strings
  with `hud_path`, calls a new `game_layouts::layout_image(...)`, and creates a HUD image with
  `hud::store().create_image`, noting failures in the Mods tab.
* Import table: add `{"wwhd_hud_layout_image", svc_hud_layout_image}`.
* `runtime/guest/include/wwhd_guest.h`: the declaration above, the flag, the version key, and the
  limits.
* `docs/mod-sdk-v2.md` / `mod-sdk-v3.md`: a "layout picture image" section with the minimap example.
* Optional: extend the structured `wwhd_game_pane` query with `material`, `natural_width/height`
  and the map list for mods that want to compose the layers themselves; the image service does
  not need it.

## How the minimap uses it

Replace the current `island_image(room)`:

1. Compute the room from `snap.sector` (1..49); build the override:
   * `r%02x_b` for the 200 view;
   * `r%02x_Full` for the 9 islands (Gale, Windfall, Dragon Roost, Fire Mountain, Greatfish,
     Forest Haven, Cliff Plateau, Outset, Headstone) at the expanded/full view;
   * `r%02x_b` for the other 40 even in the full pane.
2. Call `wwhd_hud_layout_image` with the paper panes and `P_DummyMapBig_00` (compact) or
   `P_DummyMapFull_00` (expanded/full), the panel's size in layout units, the override and the
   mod's "Smooth island maps" flag.
3. Cache the returned handle by room + big/full + panel size + smooth; release the old image on a
   room/panel change (`release_sea_images`).
4. Draw the cell where the mod draws `img_island` now; the cell already contains the paper, so it
   can replace the separate `img_base` paper; the mod's parchment frame and markers stay on top.
5. Fall back to the existing `wwhd_hud_texture(rXX_b@3)` path when `layout-image.version` is 0 or
   the call returns 0.

The result for the current island is the map screen's 200 x 200 cell (or its full-zoom cell for
the 9 `_Full` islands) at the extended minimap's pixels, with the paper and cloth, rather than the
flat `rXX_b` on the mod's plain backing.

### Sizes and choices

* Compact panel (190 layout units): `P_DummyMapBig_00` + `rXX_b`, like the map screen's 200 view;
  the panel is ~1.9x the 100 x 100 source, the map screen's 2.06x.
* Expanded/full panel (300/450 layout units): `P_DummyMapFull_00` + `rXX_Full` for the 9; for the
  other 40 the full pane with `rXX_b` is the same as the map screen's full zoom.
* The API's smooth flag is the mod's existing "Smooth island maps" option; off draws the raw
  composition.
* One cell image per panel/room; the mod's 16 MiB/32-image budget: 1 MiB at 512, 4 MiB at 1024.
  Release the old cell before creating a new one.

## Alternatives, and why not

* **Single-pane API** (`wwhd_game_pane_image` for one picture): smaller, but the mod still has to
  draw the paper, the cloth and the second map. The pane-list service is barely more work and
  returns the cell the user actually wants.
* **Map-specific API** (`wwhd_map_island_image(room, full, size)`): easiest for the minimap, not
  generic; the pane-list service lets other mods render item icons, chart cells or dungeon plans
  with the same call.
* **Game-renderer offscreen**: create a layout instance, set the island texture pattern, draw it
  to an offscreen target with the game's own shaders. Exact, including the two-map blend and the
  frame/labels, but it needs the guest layout build/draw path, a render target and the game
  thread; much larger than a software compositor, and the balloon's live state would still need
  to be driven. Keep it as the fallback if the two-map approximation is not good enough.
* **Capture the pause-menu screen**: not available while sailing, and only screen resolution;
  the map screen is not drawn during gameplay.
* **Render `Map_00` at 7000 x 7000**: the chart cells are paper and 32 x 32 icons; no island art;
  the image limits and source sizes make it useless (see map-screen-island-art.md).

## Risks and open points

* **Detail ceiling**: 100 x 100 island, 64 x 64 paper, 128 x 128 cloth. The composed image is
  bigger, not more detailed; the 9 `_Full` reliefs are the only better 2D island art. A genuinely
  more detailed island would need the 3D island model rendered (a different feature) or new art.
* **Two-map blend**: the cloth's exact stage combine is in the layout shader; a software multiply
  is an approximation. Validate against a full-zoom screenshot; if it fails, use the game renderer
  for the full pane or skip the cloth.
* **Material tints**: `game_layouts::apply_material` already matches the game's black/white ramp
  for one map; use it per map before compositing; vertex colours/alpha.
* **Cost**: a 512/1024 CPU composite per island/panel change, not per frame; cache. The pixel loop
  is simple; keep it off the render thread if needed (the image is created on the game logic/HUD
  thread, like the current texture decode).
* **Quotas**: one cell image plus the mod's existing images; the 32-image/16 MiB cap; release on
  change.
* **Host compatibility**: the new import means a newer port; the built-in minimap ships with it;
  the fallback path remains for older hosts.
* **HUD scale changes**: the display-sized image is made for the current `overlay::hud_scale`. A
  window/TV size or dock/undock change makes it stale. The mod can recreate it on a room/panel
  change, but the guest has no direct HUD-scale key today. Either expose a scale/epoch key (the
  port knows `overlay::hud_scale`), or let the mod request a fixed pixel size (512/1024) and draw
  it; the fixed size is simpler and enough for an extended panel, at the cost of sampling when
  the panel is larger.
* **Licensing**: the service reads the player's installed game data at runtime; nothing is
  shipped. The same rule as `wwhd_hud_texture`.

## Test plan

1. Parser unit tests: a synthetic `pic1` with one and two maps, UVs 0..1 and 0..3; natural size
   under a scaled parent; material/vertex colours.
2. Compositor reference: render `P_MapBase_00` + `P_DummyMapBig_00` with `r2c_b` at 206 x 206;
   compare to the 200 x 200 map-screen balloon crop (`build/shot_map_screen.png`); render
   `P_DummyMapFull_00` with `r2c_Full` at 453 x 453 and compare to a captured full-zoom screen.
3. Guest service test: a small mod calls `wwhd_hud_layout_image`, receives an image, draws it; the
   image is released; a missing/oversized request is refused with a note.
4. Minimap A/B: current `rXX_b@3` versus the composed cell at compact/expanded and 720p/1080p;
   check the paper/cloth, the `_Full` islands, the image quota and the load time.
5. Memory/perf: the cell image at 512/1024; decode/composite time on the console; no per-frame
   allocation.

## Bottom line

Yes, a generic SDK extension can give the minimap one good single-island cell: a pane-list image
service that composes the balloon's paper and island (and the full pane's cloth) from the 2D pack
at the extended panel size. The `Map_00` paper cell is not that picture; the balloon's
`P_MapBase` + `P_DummyMapBig/Full` is. The source remains 100 x 100, so the gain is the map screen's
paper/material look and the 9 `_Full` reliefs, not new resolution.
