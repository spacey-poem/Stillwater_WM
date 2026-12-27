# Bar layouts and the strip: what changes per mode

The interface layer has four built-in bar styles plus any from plugins
(`plugin/include/stillwater/bar_style.hpp`). Anything that moves along the
workspace strip, or draws over it, should ask the questions below instead of
testing a layout name. The overview (`roles/overview.cpp`) is written this way.

## The layouts

| Style | `shellLayout` / `sideStyle` | Strip | Bar | Edge shadow inset (overview) |
|---|---|---|---|---|
| Islands | sidebar / islands | column | floating cards on the right or left | the screen's edges |
| Side bar | sidebar / bar | column | edge-to-edge on the right or left | that edge at the bar's inner side |
| Top bar | topbar | row | the 34 px strip on top (`topStripPx()`) | the top at the strip's lower edge |
| Bottom bar | bottombar | row | edge-to-edge along the bottom | the bottom at the bar's upper edge |
| Installed | the family its edge and frame map to | `BarStyleSpec::horizontalWorkspaces` | its own (`thickness`) | as its family |

## The questions to ask

- **Which way does the strip run?** `axis()` returns a `StripAxis` (interface.hpp):
  - `along` / `across` of a point;
  - `length` / `breadth` of a rect;
  - `rect()` from parts along and across;
  - `backKey` / `forwardKey` along the strip and `crossBackKey` / `crossForwardKey` across it;
  - `scroll(dx, dy)`: a row takes the larger part, so a sideways touchpad scroll and a mouse wheel both move it.
  
  `horizontal()` honours an installed style's `horizontalWorkspaces`.
- **Is the view zoomed out?**
  - `viewAimedOut()`: the camera is headed out or held there (the overview, or a carried window's view). It is the plugin's own state, so it is true from the call that zooms.
  - `viewZoomedOut()`: anything is off 1:1, including while opening or closing.
  - `overviewShown()`: the overview itself is open.
  
  Don't test `world.workspaces.overview` or `cameraZoom_` directly.
- **What glass does a translucent surface get?** One rule for every bar style and popout:
  - In the plugin: `glassBehind(box, gesture)` / `popoutGlass(theme, box, gesture)`.
  - In libs/ui: `hero::backdropMaterial(windows, box, gesture)`, where the bars read `BarModel::windows`.
  - The result is LIVE only where a window will be under the box once the view settles (camera and zoom included), or during a gesture. Otherwise it is the cached desktop picture (DESKTOP).
  - Zoomed out, the core redoes no desktop blur. Every glass, a screen-fixed popout too, draws three layers, the way the screen stacks them:
    - the room: a blur of the plugin's backdrop nodes (the desktop range less the wallpaper and the desktop itself). They hold still, so it is taken once per overview and kept (`glass_room`);
    - the desktop picture made at rest, zoomed with the desktop (`desktop_crop` maps the box through the camera). Past the picture's edge it fades over the blur's reach on screen, centred on the edge;
    - LIVE only: a live blur of what's above the desktop. The desktop range is left out of it, since the layers below draw it, and so is the glass's own room (captured, it would cover its own picture).
  - Test: `scripts/probe/scenario.sh popblur`, with `POPBLUR_EMPTY=1` to start on the empty workspace.
  - Bars add only their own reasons for LIVE: a sheet hanging from them, the menu raised, or revealed over a maximized or fullscreen window.
- **Theme colours?** `themePalette()` (cached by the theme file's stamp). Overview tints, the ring, labels and the monitor symbols all use it.

## The overview per mode

- **Pivot:** the tile area's centre on both axes. The zoomed-out workspace sits in the middle of the room the bars leave. It then moves clear of the monitor symbols and the monitor previews: down for a row, left for a column.
- **Monitor previews** (`roles/output_previews.cpp`): each extra monitor's wallpaper and windows, in a line along the strip: down the right for a column, along the top for a row (`outPreviewBoxes()`). Pointing at one, or carrying a window over it, lights it and its symbol. Its windows can be clicked and carried off.
- **Keys:** the along arrows step a workspace. The across arrows pick the windows on the workspace in view, sorted across the strip first, and a ring in the primary colour shows the pick. Return goes to the pick, or closes the overview where it is if nothing is picked. Escape closes it.
- **Touchpad:** a scroll along the strip moves it and settles on the nearest workspace when the fingers lift. A three-finger swipe across the strip opens or closes the overview.
- **Chrome:**
  - the splash gradient backdrop;
  - an inset edge shadow (see the table);
  - per-workspace tints (primary container for the one in view, highest surface for the others);
  - a numbered workspace's number;
  - the monitor symbols.
  
  Only what changed is sent each camera frame.

## Effects tied to one layout

- **The QML shell's drop sheets** (`protocols/hero.cpp`, `heroDropFor`): only under the top bar, because the shell lays them out from its own 34 px strip. The Skia bars have fused popouts on every edge (`PopoutFrame::Fused`), so they don't need it.
- **The compact strip's shadow level** (`protocols/layer_shadow.cpp`): the QML top bar's namespace only.

## Motion on the pixel grid (the core)

Every motion is drawn where its springs put it, between pixels, and ends on a whole physical pixel. Without that, a slide steps unevenly and the last frame jumps a fraction of a pixel. Eight parts: all in `crates/compositor` alone but the fractional geometry, an appended ABI (no version bump):

- **Settling** (`wm.rs`, `UNIT_SETTLE`): springs measured in units (a workspace step, the overview's progress, a window's open scale, a minimize) count as settled within 3e-5, about a twentieth of a pixel across a screen. Pixel rects already settle within 0.05 px (`RectSpring::SETTLE_PX`). The old 0.0005 left most of a pixel to jump.
- **Landing** (`Wm::land`, `LAND_PX` = 6): over a motion's last 6 physical px, the strip's offset and each window's rect are eased onto the whole pixel they rest on. A window also eases onto its own size when that is within 2 px. The window's glass, rim, shadow and contents all read that one rect. While the fingers move the camera (`free_scroll`) the strip isn't steered, because its rest moves with them. Zoomed out, rest positions stay fractional: everything is resampled there anyway.
- **Drawing between pixels** (`render/elements.rs`, `Exact` in `ClippedSurface`): a window off the grid, or not at its own size, is drawn at its exact rect. smithay only draws into whole pixels, so the element covers the whole pixels round the rect, with its texture source widened to match. The clip shader's `own` cover then cuts it back to the exact edges, antialiased. At rest, on the grid at its own size, it is drawn 1:1 as before. `FX_SUBPIXEL=0` turns this off, to compare.
- **Fractional geometry from the plugin** (`ms_frect`, plugin.h): `item_rect_f`, `node_rect_f`, `node_shapes_f`, `item_reveal_f`, `node_picture_f` take logical px with fractions; `plugin.hpp` has `Item::rectF`, `Node::rectF`/`shapesF`, `Host::itemRevealF`/`nodePictureF` (whole px on an older core). At scale 1 a logical px is a screen pixel, so anything the plugin moves itself (a card on the pointer, a sheet held to a finger, a Skia drawing's shadow shape) stepped a whole pixel at a time with `ms_rect`. The drag card (`tile_drag.cpp`, `carry_icon.cpp`), the popout sheets (`libs/shell_ui/shell_ui/base/hero.cpp`, `protocols/hero.cpp`) and the XP stage's shadow use them.
- **When a rest lands** (`wm::Land`, on windows, nodes and reveals; `scene::landed`): rounding is a step, so a rest that keeps moving and is rounded each frame moves a pixel at a time. A target a spring heads for lands once it has held still for `LAND_HOLD` (0.12 s), fading in; a fractional target placed with `MS_CURVE_INSTANT` is drawn exactly where it is put; whole-px instant placements land at once, as before. A box lands relative to the pixel its item's corner is on (rigid with a moving item); zoomed, nothing is steered.
- **Canvases between pixels** (`render::texture_cover`): a canvas cut by a reveal's outline (`canvas_part`, `sheet_element`) or square (`canvas_element`) covers the whole pixels round its box and keeps its texture at one scale; the outline's shader cuts the edge. Before, its crop was squeezed into the pixels the box rounded to: the edge stepped and the content was resampled at a new scale each frame (a sheet growing jittered). Compose canvases stay on whole pixels (their plugin paints them for those).
- **Fills, rings, pictures and icons between pixels** (`render/mod.rs`, `box_uniforms` and `place_texture`): the pixel-shader elements (`rounded_rect`, `outline`, `dim`, `grain`) are whole logical px, so they get their exact box as `bx` and cut to it themselves, antialiased over one physical px (`px`). Before, they filled the element, up to a pixel off and larger than the box: a window growing out of its drag card had a second edge beside its own. Snapshots, rounded and zoomed canvases, icons and the zoomed wallpaper are placed by `place_texture` and cut to `bx` by the backdrop program. Landed on the grid at their own size they are drawn 1:1.
- **Shrunken pictures** (`MINIFY` in `shaders.rs`, `minify_taps` in `elements.rs`): one linear tap reads 2x2 texels, so a window zoomed out in the overview skipped some and its text shimmered. Windows, canvases, snapshots and sheets are read with four taps spread over the output pixel (sixteen when shrunk more than about 3.6 times). The spread grows from nothing at the size a window rests at, so landing has no step and a resting window is untouched. `FX_MINIFY=0` turns it off, to compare.

Tests: `cargo test -p stillwater-core landing` checks that a workspace step and the overview there and back end on a pixel, with no frame that hitches. `scripts/probe/scenario.sh subpixel` runs the same motions headless at scale 1.25 and checks that the frame after the round trip matches the first, pixel for pixel. `cargo test -p stillwater-core scene::tests` checks the landing rule: a spring rest on a pixel without a hitch at 1, 1.25 and 2, an instant fraction left exact, a chased target never stepped, a box rigid with what it rides.

## Frames when little changes (the core)

A frame is drawn only when something visible changed:

- **Pointer only:** if only the cursor moved, the core reuses the last frame's element list and swaps in the new cursor (`cursor_frame` in `render/mod.rs`). There is no scene build and no effects pass. A drag-and-drop, the debug boxes, a fade or the damage overlay force a full frame.
- **Plugin setters:** `item_*`, `node_*`, `camera_*`, `*_params`, `shroud_set` and the others compare against what the core already holds. They ask for a frame only when the value differs, so a plugin may resend the same state every tick for free. `msg commits` lists each call as `plugin <name>`, with calls/s and the frames it caused.
- **Canvases:** a widget repaints only what changed. The bars and the start panel skip an `update()` whose model equals the last one, and the panel's caret blink damages only its 1×16 box.
- **Async canvases** (the Skia widgets, painted on the plugin's raster thread): a damage asks for no frame, since that frame would only show the old buffer again while the paint is out. The core starts the paint at the end of the loop iteration (`plugin_start_async_paints`), and `canvas_ready()` asks for the frame that shows it: one compose per change, not two. A frame drawn for another reason starts a waiting paint too. `msg commits` counts these damages with 0 redraws.

Test: `IDLE_SECS=4 scripts/probe/scenario.sh idle` (run with `-t 110`) holds still on the desktop, with the start panel open, in the overview, and while the pointer moves. It writes `idle.txt` with the frame stats, `msg commits` and a blur trace for each phase.

## Testing

`scripts/probe/scenario.sh ovmodes` (run `scripts/probe/build.sh` first) runs the overview in each layout over window probes and a numbered workspace. It writes `ovmodes.txt` (axis, pivot, picks, steps, scroll, Return), screenshots, and a blur trace of the open view per layout. Run it with `MYSHELL_CORE_HEADLESS_SHOTS=DIR` for screenshots when grim isn't installed:

```bash
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/shots scripts/headless-shell.sh -s true -n ovm -t 115 \
    -p "$PWD/build/plugin/stillwater/libstillwater-interface.so" -- "$PWD/scripts/probe/scenario.sh ovmodes"
```

`msg plugin overview axis <dx> <dy>` sends a touchpad scroll with both parts; the core's `msg axis` sends only `dy`.
