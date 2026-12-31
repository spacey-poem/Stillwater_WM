# Styles

How buttons, rows, chips and switches look, and what happens when the pointer comes, presses and leaves, is a style: one JSON file. The
shell, Files, Settings and plugin apps all draw with the same kit, so all of them follow it, within two seconds or so of a change, with nothing
to build or restart. A file holds numbers, colours and a few words, never code, a path or a picture.

Shipped (`data/styles`, installed in `$PREFIX/share/stillwater/styles`): `stillwater` (the built-in one: the file says all of it, so start from
a copy), `frost` (after GNOME's Adwaita, in glass: neutral buttons with a lit edge, colour only for what matters), `quiet` (no ripple) and `glow` (a
light under the pointer, buttons that give). Settings > Appearance > Theme > Style shows them all, to be tried and chosen. Yours goes in
`~/.local/share/stillwater/styles/<name>.json` (letters, digits, `-_.`; not a shipped one's name).

```bash
stillwater-style --list
stillwater-style --use glow                  # stillwater: the built-in one again
stillwater-style --check my.json             # is it a style, and if not, what is wrong
stillwater-style --draw my.json --to my.png --dark
```

`--use` writes `[Style] name=` in `~/.config/MyShell/TelemetryService.conf`. The file in force is watched: save it and look. One with a mistake
in it isn't used at all (the built-in one is, and the reason is in the program's log); a word it doesn't know is a mistake.

## The file

What isn't said is as in the built-in one.

| Key | |
|---|---|
| `format` | 1; must be there |
| `name`, `description` | the name must be there |
| `motion` | curves, below |
| `states` | how strong the wash over a control is, 0 to 0.6: `hover`, `focus` (0.06 at least), `press`, `drag`, `selected` (0.06 at least) |
| `hover`, `press`, `select` | what happens, below |
| `corners` | `button`, `icon-button`, `chip`, `segmented`, `tools` (title bars' tools and window buttons): `"full"` (round), `"shape"` (as the windows' corners are) or px |
| `button` | `filled`, `tonal`, `outlined`, `text`, `elevated`: a look each |
| `icon-button` | `standard`, `filled`, `tonal`, `outlined`: a look each; in it `on` (standard, outlined) or `off` (filled, tonal) for one that can be switched |
| `chip`, `switch` | `off` and `on`: a look each (a switch's `ink` is its handle; `handle`: its size turned off, 12 to 20 px) |
| `row` | `chosen`: a chosen row's `ground`, `ink` and `edge` |
| `segmented` | `row` and `chosen`: a look each |
| `window-buttons` | how the windows' buttons look and where it wants them, below |
| `title-bar` | `ground`, `unfocused` (the window isn't in front) and `line` (under it): colours; not said, or no ground its title could be read on: the theme's |

### Window buttons

On Files, Settings, plugins' apps and the title bars the shell puts on other windows. A window that draws its own (GTK's, a browser's) only takes the place.

| Key | |
|---|---|
| `place` | the left end's and the right end's, as `"close,minimize,maximize:"`; close must be there. `"window-buttons": "..."` alone says only this |
| `size`, `pitch` | px, 10 to 28; from one's middle to the next's, 20 to 40 and 2 more than the size at least. What takes the pointer is as wide as the pitch |
| `marks` | `always`; `hover`: only while the pointer is on one of them |
| `shapes` | `icons`: the kit's; `drawn`: plain strokes, for small ones |
| `close`, `minimize`, `maximize` | a look each; one that isn't there is as in the built-in style |
| `unfocused` | a look for all three on a window that isn't in front; under the pointer they have their own |

`place` is the one thing in a style that isn't a look. It is written into the person's own setting (Settings > Windows > Window buttons)
as the style is chosen, so apps that go by GNOME's or KDE's setting follow too. The next style puts back what was there, unless the person
has moved the buttons since: then theirs stay. (`[Style] buttonsBefore`, `buttonsSet`; `style::choose`.) Editing it in the file in force does
nothing until the style is chosen again.

### Hover

| Key | |
|---|---|
| `effect` | `ripple`: a circle fills the control. `fade`: all of it at once. `grow`: from three quarters of its size. `none` |
| `from`, `follow` | where a ripple starts, `pointer` or `centre`, and whether it goes with the pointer until it has filled the control |
| `soft` | its edge: 0 sharp, 1 as soft as it gets |
| `spot` | px, up to 400: in place of filling the control, a light of this radius that stays under the pointer |
| `base` | with a spot, how much of the wash is all over: 0 to 1 |
| `line` | how much the control's edge lights up: 0 to 1; with any effect |
| `scale` | its size under the pointer: 0.95 to 1.06 |
| `curve`, `time` | a curve's name; its duration times this, 0 to 3 |
| `leave` | how a ripple goes: `hole` (it opens from where the pointer went out), `fade`, `back` (it draws together there) |
| `leave-curve`, `leave-time`, `over` | as it goes; how far past the corners it runs on, 1 to 2 |

`press`: `scale` (0.9 to 1.05), `curve`, `time`. `select`, what is chosen in a list or grid: `effect` (`ripple`, `fade`, `none`), `from` (`pointer`:
where it was clicked; `centre`), `curve`, `time`.

### Menus

`menu`: what a right click opens on the desktop, on an app in the launcher and in Files.

| Key | |
|---|---|
| `effect`, `scale` | `reveal`: a box grows out of the pointer. `pop`: all of it grows and fades in. From what size, 0.5 to 1 |
| `corner` | px, 0 to 28; `own`: each menu's own |
| `open`, `close` | `curve` and `time`, as above; `hero` is the spring windows open on |
| `glass` | real glass under it: the words below. Only the desktop's menu can have it: the others are part of their own window, which has the glass |

`glass`, all of it optional: `band` and `bend` (0 to 40 px: how far in from the edge the lens reaches and how far it bends), `curve` (1 to 8), `split` (0 to 1:
how far it parts the colours), `light` (0 to 4 times the light on the edge), `blur` (0.1 to 1 times the person's), `brightness` (0.7 to 1.3), `saturation`
(0 to 2.5), `tint` (0.3 to 1: how much of the menu's colour lies over it). `from`: the same words as the menu starts; it goes from those to the others on
the menu's curve. In a package's style `setting` names a setting of the package's that is a yes or no: off, there is no glass. Whoever has turned
glass off in Settings has none either.

### Curves

`motion` names up to 16. `standard`, `quick`, `emphasized` and `fade` are the ones everything moves on: say one and it is used in place of the
theme's, in all animations of the interface that go by it. Any other name is the style's own, for `curve`.

| Key | |
|---|---|
| `curve` | four numbers, as CSS's `cubic-bezier`, or six a piece (control, control, end) up to 32 pieces, ending at 1, 1: any curve, sampled |
| `bounce` | in place of a curve: a spring, 0 (none) to 0.8 |
| `time` | ms, up to 1000 |
| `firm`, `firm-time` | for what mustn't overshoot; else the same curve held at its ends (a spring: one with no bounce) |

### Looks and colours

A look: `ground`, `ink` (text and icon), `line` and its `width` (0 to 4 px), `glyph` (the icon, if not the ink), `wash` (what lies over it on hover and press,
if not the ink), `edge` (glass: a line inside it that catches the light, most at the top), and `hover`, `press` in place of `states`' strengths.

A colour is a name of the person's theme (`primary`, `on-primary`, `primary-container`, ..., `surface`, `surface-lowest` to `surface-highest`, `on-surface`,
`on-surface-variant`, `outline`, `outline-variant`, `inverse-surface`, `error`, ...: the lock screen themes' names), `"#rrggbb"`, `"none"`,
`{"color": x, "alpha": 0.5}` or `{"light": x, "dark": y}`. A button that deletes takes error's colours where primary's or secondary's are named.

## In a package

A package can bring styles (`contributes.styles`; docs/plugins.md "Styles"), as Mac-like does for its bar. Installing one or choosing its bar never
puts a style on: the system asks, on a card of its own, and only a click on *Use it* does.

## What a style can't do

- Move, size, hide or word anything (but for the window buttons), or change what takes the pointer: a pressed button that shrinks is still pressed over all of its place.
- Make text that can't be read: an ink with less than 3:1 on its ground is replaced.
- Touch what asks for a password or a yes: the cards over everything, the app installer, an app's folder and address windows, the lock and the login
  screen are always drawn in the built-in one, so they look as people know them. (Settings' own pages follow the style.)
- Slow anything down for good: at rest nothing is drawn, whatever the effect.

Not in it yet: list rows' corners, text fields, sliders, the built-in bars' popouts' motion (they pour out of the bar), and windows' springs (the core's).
Plugins' own drawing goes by its own rules; the controls they ask the host for follow the style.

Code: `libs/ui/ui/style.*` (the type, the check, the files), `kit/controls.cpp` (`hoverRipple`, `Lift`, `centerFill` and each control), `tools/style`,
`tools/settings/pages/style.cpp`; choosing: `libs/ui/ui/style_choice.cpp`; packages': `plugin/stillwater/glue/package_style_glue.cpp`. A style that is shown and not in force: `Ui::Styled`.
Menus: `kit/menu_motion.hpp`; their glass is the core's (`node_glass` in plugin.h, `own_blur` in render/mod.rs).
Tests: `style_test`, `scripts/probe/styles.sh`, `scripts/probe/menu_glass.sh`, `scripts/probe/plugin_style.sh`.
