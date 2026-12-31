# App automation: the plan

Goal: an AI agent that can work any app from a text description of it, without filming the screen.
A picture is the last resort, never the normal way.

Status, 2026-12-22: the app menu is built. **Now: phase 0, making it good.** Nothing after it is started.
2026-12-28: beside it, a first agent for one window that shares nothing but its picture: docs/web-agent.md (Chrome, by OCR). Its broker,
card and acts by name are meant for the later phases too; there the tree from AT-SPI would come first and OCR fill the gaps.

## Decided

- The menu is ours, made by fixed rules from what an app shares, and it is a system component. The corner menu and the
  palette's This App both show it; later parts (the description, learned menus, OCR) build on the same tree.
- Real-time AI is in the cloud: a local model's start-up delay breaks it. Local AI is for ahead of time only (cloud for
  that too, for now). OCR isn't covered by this: it is a small program, and runs here.
- "Learn this app" is a button the person presses, never something that runs by itself (battery).
- An agent may read content (text, fields, messages), not only controls. Proposed, not yet agreed: allowed app by app,
  off until then, as what it reads goes to a cloud model.
- What an app doesn't share is read with Tesseract, tagged, and sent as text. An image only when that isn't enough.
- The agent gets the AT-SPI and the OCR/vision data together, and a quick visual map to check that the screen is still the
  one its commands were made from.

## What there is

Focused window -> read (dbusmenu, AT-SPI) -> one tree (`services/app_menu.*`) -> corner menu and palette -> run, after
checking that the control is still the one listed. Each app's mode: Settings > Automation > App menus. Files and tests: the
"focused app's menu" entry in CLAUDE.md.

| Kind of app | What it gives | Tried with |
|---|---|---|
| Menu bar readable while closed | everything, runnable unopened | LibreOffice Calc |
| Exported menus (dbusmenu) | the menus, plus the toolbar's controls | Chrome |
| Menu titles only | a menu's items once it is opened | VS Code (mode Full) |
| No menu bar | its buttons, sorted by `menuHomeOf` | Nautilus |
| Shares nothing | no menu | games, canvases |

Files and Settings say what they show on the accessibility bus themselves (`libs/ui/ui/a11y`, CLAUDE.md "Our own apps on
the accessibility bus"): names, roles, states, values and presses. A press names what it was meant for: a file by its path,
not its place in the list, and nothing behind a dialog can be pressed. Not told: where each character is, the terminal's text,
rows that aren't drawn (a list item says its place and how many there are).

## Phase 0: the menu (now)

Known gaps:

- [ ] The app's own menu shows behind ours while a menu that fills in on demand is open (VS Code, Nautilus).
- [ ] LibreOffice reports wrong keys for all but letters. `keysText` drops those it can tell; a few remain
      ("Show Formulas" as Ctrl+W).
- [ ] An entry of a closed menu is enabled or not as the app last said, which can be out of date (Calc showed 136 disabled).
- [ ] Sorting for apps with no menu bar: go through the common ones and correct `menuHomeOf`.
- [ ] Not tried: Firefox (a first look: 15 named buttons, and 35 menu entries hidden or without names), Writer and Draw (didn't
      run in the test rig), Qt/KDE apps, Flatpaks (is the window's pid the one on the accessibility bus?), Windows
      programs, PWAs.
- [ ] Decide whether the corner menu is on as shipped. `data/defaults` says off, but a settings file without the key counts as on.

Done when the apps used daily each give a menu that is complete, in a sensible order and the same every time, and every
entry runs or says why it can't.

## Later

1. **Describe** (read-only). The tree as TOML, with names that hold between sessions (today's ids are per run), then the
   content AT-SPI shares: fields, lists, selections, dialogs.
2. **OCR** into the same format. `tesseract stdin stdout tsv` gives each word's box and confidence; the pixels come from
   the ABI's `window_read` (offscreen windows too), and `shot_render` already prepares a picture for it. Time it on real
   windows first.
3. **What changed.** App events (dialog opened, text changed) and the core's `window_damage`, so that only what changed is
   read and sent. This is also how an agent knows that a step worked.
4. **Fill in and run**: set text and values, choose list items, any window by its id. Built together with its limits: a
   permission per app, a visible indicator, a stop key, and a question before anything is sent, deleted or paid.
5. **Recipes.** A task that worked, saved as steps and replayed without AI; the agent is called only when a step no
   longer matches.
6. **Learn this app**: opens the menus that fill in on demand once, and saves them with the visual map. Then the cropped
   image for what is left (icons, charts, low confidence).

A sketch of the format:

```toml
[[text]]
id = "t14"
in = "Save dialog"
role = "field"
label = "Name"
value = "Untitled 1"
from = "atspi"

[[text]]
id = "t15"
in = "canvas"
value = "Total: 4,210"
from = "ocr"
confidence = 0.93
```

Rules for what is sent:

- The app's own text comes before OCR: it is exact, and says what is a field, ticked or disabled. OCR can't.
- Lines or blocks, not words; positions stay here and the agent says "click t14". A dense page with a box per word can
  cost as many tokens as its picture.
- Password fields are never read. Windows hidden from screen capture stay hidden.

## Open questions

- Content per app and off by default: yes or no?
- Where recipes and learned maps are kept, and whether they can be shared between machines.
- How an app's update is noticed, so that its learned map is made again.
