# Lock screen themes

What the lock screen and the login screen look like is a theme: one JSON file. It holds numbers, colours and a few words, never code,
a path or an address, so somebody's can be drawn before they have signed in. The system draws it (`stillwater-lock-view`) and
keeps the password. A theme can't hide the field or what is said of it.

Shipped: `horizon` and `backlit` (`crates/lock-view/themes`, installed in `$PREFIX/share/stillwater/lock-themes`): both are only
such a file, so start from one of them. Yours goes in `~/.local/share/stillwater/lock-themes/<name>.json` (letters, digits, `-_.`; not a shipped
one's name) and is picked in Settings > Lock screen > Look, which writes `theme=<name>` in `~/.config/stillwater/lock_screen.conf`.

```bash
stillwater-lock-view --check my.json                      # is it a theme, and if not, what is wrong
stillwater-lock-view --draw my.json --to my.png --size 1920x1080 [--scale 1.5] [--light]
```

(It is in `$PREFIX/lib/stillwater-core/bin`.) A file that isn't a theme shows as Horizon. A word it doesn't know is an error, not ignored.

## Two of a kind

Anywhere a value stands, two may stand instead, and the one that holds is used:

- `{"dark": x, "light": y}`: by the person's theme.
- `{"wide": x, "narrow": y}`: narrow is less than 860 px wide, or a portrait monitor.

## Lengths

A plain number is in units (`unit`, 14 px if not given). An object adds up its fields, then its limits hold:

| Field | |
|---|---|
| `w`, `h`, `long`, `short` | shares of the screen's width, height, longer and shorter side |
| `unit`, `px` | units; logical pixels |
| `min`, `max` | limits in px |
| `min-h`, `max-w` | limits as shares of the height, of the width |

## Colours

A name, or `"#rrggbb"`. The names are the person's own theme: `surface`, `surface-dim`, `surface-high`, `surface-lowest`, `background`,
`on-surface`, `on-surface-variant`, `primary`, `on-primary`, `secondary`, `tertiary`, `error`, `error-container`, `outline`,
`outline-variant`, and `glow-1`, `glow-2`, `glow-3`, three vivid ones; also `black`, `white` and what `colors` names. Or:

| | |
|---|---|
| `{"mix": [a, b], "by": 0.4}` | that much of the way from a to b |
| `{"vivid": a}` | a pale colour as light of that colour |
| `{"color": a, "alpha": 0.5}` | see-through |
| `{"across": [a, b, ...], "angle": 30, "over": "clock"}` | up to 16, from left to right over the screen, or over the clock |

## The file

| Key | |
|---|---|
| `format` | 1 |
| `name`, `description` | for Settings; the name must be there, as must `format` and `layout` |
| `unit` | a length: what everything is measured by |
| `colors` | names of your own |
| `shapes` | names for `{"circle": [x, y], "radius": r}` and `{"rect": [x, y, w, h], "radius": r}` |
| `layers` | what is behind, from the back to the front; 24 at most |
| `motion` | seconds: `typed-time`, `key-fade`, `wrong-hold`, `wrong-fade`, `breath`, `leaving`; and `typed-full`, how many characters are `typed` = 1 |
| `style` | the field and the cards: `panel`, `panel-opacity`, `line`, `line-opacity`, `ink`, `dim`, `accent`, `on-accent`, `field-align` (`left`, `center`, `right`) |
| `edge` | how far the corners' buttons are from the screen's edge |
| `layout` | where things are |
| `clock`, `date`, `title` | their text |

### Layers

`{"fill": colour}` is the whole screen. Every other one is light from a shape:

| | |
|---|---|
| `shape` | one of `shapes`, or `clock`: the numerals themselves |
| `color`, `wrong` | its colour, and what it turns to after a wrong password |
| `falloff` | how it fades from the shape's edge, up to 6 that add up: `side` (`out`, `in`, `both`, `edge`: a line on it), `curve` (`exp`, `gauss`, `fade`, `smooth`, `flat`), `reach` (a length), `strength` (0 to 1), `power` (for `fade`) |
| `blur` | for the clock, in place of `falloff`: a length |
| `outside` | not where this shape is |
| `opacity` | a number, or `{"base", "typed", "key", "wrong", "checking", "breath", "leaving"}`: `base` and that much more as each goes from 0 to 1 |

`typed` grows with what is typed, `key` is a key's flash, `checking` and `breath` are while the password is checked, `leaving` as it unlocks.
A layer that doesn't move costs nothing after its first frame.

### Layout

Up to 8 stacks: `{"at": [x, y], "anchor": "top|middle|bottom|first", "align": "left|center|right", "from": ..., "width": w, "gap": g, "items": [...]}`.
`anchor` is which part of the stack is at `at` (`first`: the middle of its first item); `from` the same sideways, as `align` when not given.
Items: `clock`, `date`, `title`, `accounts`, `field`, `message`, `media`, each once at most; `field` and `message` must be there.

The battery, the power button, the count of open apps and "Switch user" are always in the right corners: they are the system's.

### Text

`{"size", "max-width", "weight", "stretch", "color", "opacity"}`. The clock has a `style` too: `line` (`09:41`) or `stacked` (the hours over the minutes).
The font is the one in the person's theme.

## How it runs

`tools/lock/view.md`: the lock, the drawing program and what they say to each other. While the program is gone, or Escape was held for 3 s, the lock draws a
plain screen by itself. Tests: `cargo test -p stillwater-lock-view`, `scripts/probe/lock_screen.sh`.
