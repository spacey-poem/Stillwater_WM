---
name: stillwater-bar
description: Make a bar (panel, dock, taskbar) for the Stillwater desktop as a WebAssembly plugin that draws itself - its own look, its own popouts (control panel, calendar, media, launcher, notifications, menus), widgets of its own, and its own animations for windows minimizing into it and popouts opening. Use when someone wants to create, restyle, animate, debug or package a Stillwater bar or a bar popout, or mentions barStyles, bar-layout, system.read/system.act, window-motion, draw-glass or a .swplugin bar.
---

# A Stillwater bar of your own

A bar is a plugin: a `manifest.json` and a `shell.wasm` (a WebAssembly component, written in Rust here).
You draw every pixel of it. The system keeps what must stay its own: which slots exist, running the
clicks, where a popout goes, and every question that could lose someone's work.

Paths below are in the SDK: `SDK=/usr/local/share/stillwater-sdk` on a machine with Stillwater, or the folder
you unpacked it in, or `sdk/` in a Stillwater checkout.

| Read | For |
|---|---|
| `examples/bar-starter` ("Skiff") | the template to copy: about 750 commented lines, everything below in its smallest form |
| `examples/tidebar` | the full thing: launcher, notifications, menus, media, a feed, frames, a livelier flight (in a checkout: `packages/tidebar`) |
| `docs/apps.md`, "System popouts" | every part `system.read` gives, its fields, every action `system.act` takes |
| `wit/bar.wit`, `wit/system.wit`, `wit/ui.wit` | the exact functions, each with a comment |

## 1. Start

Needs: Rust with `wasm32-unknown-unknown`, `wasm-tools`, `python3` (docs/apps.md section 1).

```bash
cp -r $SDK/examples/bar-starter ~/src/my-bar && cd ~/src/my-bar
```

1. `manifest.json`: your own `id` (reverse DNS, never changed later), `name`, `author`, `description`, and
   `barStyles[0]`'s `id`, `title`, `description`.
2. `build.sh`: point its last line at `$SDK/scripts/build-app.sh`. `Cargo.toml`: the `path` of
   `stillwater-egui` to `$SDK/rust/stillwater-egui`.
3. Build it **before you change anything else**:

```bash
./build.sh                    # out/<id>/ (the package folder) and out/<Name>.swplugin
# while you work: a rebuild in seconds instead of a minute. The one you give away: without these two.
CARGO_PROFILE_RELEASE_LTO=off CARGO_PROFILE_RELEASE_CODEGEN_UNITS=16 ./build.sh
```

4. Put it in place, once by hand:

```bash
id=$(python3 -c 'import json; print(json.load(open("manifest.json"))["id"])')
mkdir -p ~/.local/share/stillwater/plugins && cp -r out/$id ~/.local/share/stillwater/plugins/
```

   The person turns it on in **Settings > Plugins** (it shows what it asks for), then picks it in **Settings >
   Desktop > Bar**. Don't do this for them by editing `plugins.json`: allowing is theirs.
5. From then on copy the folder again after each build (`cp -r out/$id/. ~/.local/share/stillwater/plugins/$id/`):
   the running bar reloads by itself. Permissions added to the manifest later must be allowed again in Settings.

## 2. The manifest

```json
"permissions": ["desktop.read", "system.read", "system.control", "calendar.read", "windows.animate"],
"contributes": { "barStyles": [ { "id": "deck", "title": "Skiff", "edge": "bottom", "frame": "island", "thickness": 52,
  "sealed": { "layout": true, "drawsContent": true, "iconSize": 26, "radius": 12, "indicator": "none",
    "popouts": { "control": { "width": 340, "height": 330 }, "calendar": { "width": 340, "height": 380 } },
    "windowMotion": { "minimize": 380, "restore": 360 },
    "popoutMotion": { "open": 320, "close": 260 } } } ] }
```

- `icon` and `preview` (top level): the plugin's icon, and its square picture in Settings and the installer: a larger look at
  the bar, as shapes on 100 by 100 units in the person's own theme colours and roundness. Change Skiff's to show yours:
  the wallpaper as a gradient, the bar large along its edge, a few icons as boxes (docs/plugins.md "Icon and preview").
- `edge`: `bottom`, `top`, `left`, `right`. `thickness`: 43 to 64.
- `layout` + `drawsContent` + `desktop.read` make the bar yours to draw. Without them the system draws the icons.
- Leave out what you don't draw: a popout not listed is the system's own, so is a motion.
- Pictures of your own for the apps: `"appIcons": "assets/icons/apps.json"` in `sealed` (docs/plugins.md "App icons"): a list of pictures and the app ids
  each stands for; an app you have none for gets its own icon on your tile. Somebody else's drawings: check their licence, ship its text, name them in `credits`.
- A style for the system's buttons, switches and window buttons can come along: `"styles": [ { "id": "deck", "title": "Skiff", "file":
  "assets/deck.json" } ]` beside `barStyles`, and `"style": "deck"` in the bar's entry (docs/styles.md has the file's words, `stillwater-style --check` and
  `--draw` try it). The system asks the person before using it; nothing the bar does can.
- Ask only for what you use. Each kind needs:

| You draw | Manifest | Permissions, beside `desktop.read` |
|---|---|---|
| control panel | `popouts.control` | `system.read`, `system.control` |
| calendar | `popouts.calendar` | `calendar.read` |
| what plays | `popouts.media` | `media.read`, `system.control` |
| launcher | `popouts.launcher` | `apps.read`, `apps.control` |
| app, window and tray menus | `popouts.menu` (`width`, `height`, `header`, `strip`, `row`) | `apps.control` |
| the focused app's menus, under their titles | `popouts.app-menu` (`width`, `height`: the most; `glide`: ms from one title's to the next); titles from `bar_layout::menus`, items `system::read("app-menu")`, give its width to `fit_popout` too; return `false` for Left and Right to go to the next title | `menus.read`, `menus.control` |
| notifications list | `popouts.notifications` | `notifications.read`, `system.control` |
| windows minimizing | `windowMotion` (120-900 ms) | `windows.animate` |
| the app's menu titles (File, Edit...) | nothing: `bar-layout.menus`, placed as slots; the system opens the menus | `menus.read` |
| the song that plays, on the bar | `mediaButtons: true`: status slots `media` (opens the popout), `media-previous`, `media-play`, `media-next`; the song from `system.read("players")` | `media.read` |
| popouts opening | `popoutMotion` (120-900 ms) | none |
| weather and other feeds | nothing | `feeds.read` |

  Popouts are 200-720 px wide and 120-900 high. Mistakes in here are not errors: the part is left out and the
  plugin's log says why (section 8).

## 3. The rule: private

Asking for any permission in that table makes the plugin **private**: it sees the desktop, so it has no way
to send anything out. Together with `net`, `files`, `notify`, `launch`, `media`, `background`, `publishes`, `shareWithBars` or an app part it is
refused, not warned about. No links open from it either. So:

- Need something from the network (weather)? Another plugin fetches and publishes it as a feed; you read it with
  `feeds::read()`.
- Anything not in `system.read` you can't have. Don't look for a way round; say so to the person.
- No passwords, no permission questions: a secured network opens Settings by itself.
- The system asks before anything is lost, on its own card (force stop; `power-menu` for log out, restart, shut
  down). Never draw such a question yourself.

## 4. The bar (`src/lib.rs`)

`update` comes whenever anything on the bar changes. Then: lay out, tell the host, redraw.

1. `bar_layout::slots(host)`: one per thing on the bar, in order: `Start`, `App`s, `Status`es, `Shortcut`s, `Clock`,
   `Notifications`. `handle` is its identity. Apps have `group` (the workspace), `app_id`, `title`, `running`, `focused`,
   `minimized`, `pinned`. `bar_layout::looks(host)`: the same handles with `icon`, `label` (the clock's text), `color`,
   `hovered`, `pressed`, `open`.
2. `bar_layout::place(host, flow, placements)`: a rect for each. **The final rects, at once, never animated ones**: clicks,
   popouts and minimizing windows aim at them. Animate only what you draw. A slot you don't place isn't there for the
   person, so place all of them; when the apps don't fit, let them scroll (`flow.scroll`, `scrolls: true`, and take
   `scroll_offset` off while drawing).
3. `paint(c)` is called for three things. Ask in this order:
   `window_motion::flying(host)` (a flight: section 6), `bar_layout::painting(host)` (a frame, only with `"frames"`), else the bar.
4. Draw with egui, then put the host's pictures over it with `bar_layout::draw_slot(host, c, handle, rect, tint)`: an app's icon in
   its colours (`tint` none), a glyph in the colour you give. An empty `icon` with a `label` (an input source) is text.
   Programs' tray icons are `Status` slots with a picture of their own; `bar_layout::tray_icons(host)` says which, and which asks
   for attention. Give them the bar's ink as `tint` as well: it doesn't colour them, it tells the host when one needs a plate.
5. When `bar_layout::draws_content(host)` is false (permission taken back) paint the background only.

You don't handle clicks: the host runs them and `looks` says `hovered`, `pressed`, `open`. `pointer` gets enter, motion and
leave only, for effects that follow the pointer. Hiding under a maximized window is the host's too.

**egui here** (`rust/stillwater-egui`): `stillwater_egui::bridge!(crate::stillwater::plugin)` after `wit_bindgen::generate!` makes
`EguiSurface`; call `egui_timer(id)` from `plugin.timer`. Text comes out in the system's own font and hinting; use
`FontId::proportional`. `Picture::glyph("volume_up", ink).at(rect)` is any Material Symbols glyph, `Picture::new(icon)` an app's icon. Any other UI
library that makes triangles works too, through `canvas.draw_mesh`.

**Colours**: only from `theme::current_palette()` (0xAARRGGBB, `color()` turns one into egui's), read in each paint, never kept or
hard-coded. They follow the wallpaper and the dark theme.

**Motion**: `ctx.animate_value_with_time` and `animate_bool_with_time`, keyed by the slot's handle, ask for frames while they move
and stop. Call `request_repaint()` only while something is really moving: a bar that always moves drains batteries.

## 5. Popouts (`src/popouts.rs`)

The host makes the card (place, glass, corners, closing outside it) and hands you its surface as
`bar_widget::GuestPopout::new(widget_id, host)`:

| `widget_id` | Opened by |
|---|---|
| `bar:control:<tab>` | a status icon; tab: `overview`, `audio`, `wifi`, `bluetooth`, `battery`, `tailscale` |
| `bar:calendar`, `bar:media`, `bar:launcher`, `bar:notifications` | the clock, the media icon, the start button, the bell |
| `bar:menu:<key>` | a right click; what is in it: `system::read("menu")` |
| a `barWidgets` id of yours | its own icon |

**Reading.** `system::read("sound")` gives items with an `id` and text fields; missing means nothing to say. Keep the answer
until `plugin.setting_changed` comes with `system:sound`, then read again and `invalidate()` what is open. Don't poll, and don't keep
ids past the session. Handle an absent part: a desktop has no battery, some machines no sound.

**Acting.** `system::act("volume", "", 40.0)`: taken only within half a second of a real press, drag, wheel or key in that
popout, one for each. Never from a timer, on opening, or two in a row for one click. False: refused. Show the new
value at once and hold it about 1.5 s, or the control jumps back while the system catches up (`set` and `shown` in the starter).

**Height.** `bar_layout::fit_popout(&surface, 0.0, height)` at the end of `paint` makes the card as high as its content (120 px to the
manifest's `height`; not a menu). Lay out in the manifest's height, not the present one, or a list never grows back: keep the
largest height seen in `paint`; in `new` the surface doesn't have its size yet. A menu's height is `header` + `strip` +
`row`s + 9 per separator exactly: set egui's `item_spacing` to 0 there, or the last row is cut.

**Keys.** Return `false` for Escape and the host closes the popout.

**A widget of your own** is an entry in `contributes.barWidgets` with a `popout` size, and a face (`get_face`: icon, label, badge;
`bar_widget_host::refresh_face(id)` when it changes). It needs no permission. Keep its data with `storage::get` and `set`.

## 6. Animations (`src/flight.rs`)

While a window minimizes into the bar or comes back, or a popout opens or closes, `paint` gets a canvas over the whole way and
`flying` answers with a `Flight`:

- `window_rect` (at rest), `tile` (its place on the bar): both may move on the way, so use the ones given each time.
- `minimizing`: into the bar (a popout: closing). `progress`: 0 to 1, even in time; do the easing yourself.
- `app_id`: empty for a popout. That includes the system's clipboard card and app windows that open from a bar button (the
  scratchpad): your animation is theirs too, unless their widget asks for `"motion": "host"` or `"none"`.

Then, in this order:

1. `draw_glass(host, c, &outline, alpha)`: the shape's edge as a closed line, 3 to 512 points. It gives the blur, rim and shadow
   the card has at rest.
2. `draw_window(host, c, &vertices, &triangles, alpha)`: its picture as a mesh, `u`, `v` 0..1. Bend, tint, fade; it can't be read.
3. `draw_icon` and whatever else you like over it.

Your own popouts (not the system's cards) may be made of glass of your own: `popout_look(host, Some(look), tint)` at rest, said each time
the bar is painted, and `flight_look(host, look)` in a paint of one on its way: start thick and clear, settle to the one at rest. Give
people a switch for it (Mac-like's `glass-menus`): not everybody likes text on clear glass.

What makes it right:

- **One function** maps a point (u, v) of the window to where it is now; the outline and the mesh both come from it. In the starter
  that is `Fold::at`: change it and you have another animation. Ideas: swing, squash, slats, a drop of water (Tidebar).
- At the resting end (`progress` 0 minimizing, 1 opening) that function gives **exactly** `window_rect`, or it jumps when it lands.
  At the other end fade to nothing: the bar shows the icon there.
- The picture is cut to the outline. Let the mesh go 1.5 px past it, with hard edges, and give that rim its own row of cells
  (each end twice), or a pale line shows along the edge.
- Points close together along the outline, on the straight sides too: next to a corner a long gap bulges.
- Under 12 ms a frame. Three slower in a row and the system's own animation takes over (the log says so). A 12 by 24 mesh is
  plenty. Nothing is asked of you at rest.
- For another edge than the bottom let the side nearest the bar lead.

### Its settings (`settings/`)

While the bar is in use, Settings > Desktop shows a page the package draws under the list of bars: `"settings": "settings.wasm"` in
`parts`, `"settingsPage": "<id>"` on the bar style, and a small crate in `settings/` (`build.sh` builds it too). Skiff's has the bar's
height and a switch, through `bar_settings`; its setters work only from `control`, `pointer` or `key`. For settings of your own, declare them
under `"settings"` in the manifest, `settings::set` them in the page, and read them in the bar with `settings::get` and `setting_changed`.
It has no storage, no links and no notifications. Leave out both manifest lines and the folder for the plain rows Settings makes itself.

## 7. Limits

- A call over about 250 ms is stopped, and the plugin with it. All of it runs on the compositor's thread: keep a paint to a few
  milliseconds, and read or measure in `update`, not in every frame.
- No threads, no files, no sockets, no clipboard. Time: `host::now_ms`, `host::wall_clock`. Repeating: `host::timer_start`.
- `world: "shell"` wants every export, also those you don't use: keep the empty ones at the end of `lib.rs`.

## 8. When it doesn't work

```bash
stillwater-core msg plugin pkg list        # "running (confined)", or why not
stillwater-core msg plugin pkg log <id>    # host::log, panics, what of the manifest was left out, refused actions
stillwater-core msg plugin pkg reload <id>
stillwater-core msg plugin barstyle        # the styles, and the one in force
```

| You see | It is |
|---|---|
| The style isn't in Settings | `pkg list` doesn't have it (wrong folder) or gives the reason. Off or not allowed yet: its row offers that |
| The system's icons on your bar | `drawsContent` or `desktop.read` missing or taken back |
| Clicks land beside the icon | `place` got animated or old rects: call it in every `update` |
| Your popout isn't there, the system's opens | not under `popouts`, or one of its permissions isn't given |
| `act` returns false | no fresh input behind it, a second act for one click, or `system.control` is missing |
| The popout keeps old values | `setting_changed` doesn't drop the part, or doesn't invalidate |
| The system's animation plays | `windows.animate`, `windowMotion`, too slow; also by design for full-screen windows and those hidden from capture |
| Nothing after a copied build | the folder is signed and was changed after: copy all of `out/<id>`, `SIGNATURE` too |

`pkg run <id>/state` (the starter's test command: layout, spots, frames) answers only in a test session, not on a live desktop.
Leave it in; it says nothing to anybody else.

## 9. Before you hand it over

- [ ] Light and dark theme; a scale of 1.5 or 2; a wide and a narrow screen.
- [ ] No windows open; twenty apps (they scroll); long titles; a pinned app that isn't running; a minimized window.
- [ ] Every slot placed: start, status icons, shortcuts, the bell, the clock.
- [ ] Each popout opens, closes with Escape and a click outside, and opens again while the last one is still closing.
- [ ] No sound device, no battery, no network, an empty calendar.
- [ ] Each permission taken back in Settings: the bar still stands.
- [ ] Windows and popouts end exactly where they rest: no jump, no flash of the edge.
- [ ] Nothing moves when nobody touches it.
- [ ] No permission asked for that you don't use.
- [ ] A full build (without the two variables), `version` raised, signed (docs/apps.md section 6), and `out/<Name>.swplugin` opened with
      `stillwater-app --install`: what it shows is what people will see.
