# Bar styles: the Pill example

A bar style is the shell's bar plus the frame its popouts hang in. The popouts' content (the
start panel, the calendar, the control sheet, ...) is the same in every style; the style decides
where the bar sits, what it draws, where each popout opens and whether popouts are **fused** to
the bar (square at the bar, fillets joining them, like the top bar's drops) or detached
**island** cards.

The four built-in styles (`topbar`, `islands`, `sidebar`, `bottombar`) live in the interface
layer (`plugin/stillwater/styles/bar_style_registry.cpp`). Installable ones are `.so` files
like this one.

## Writing one

Header: `plugin/include/stillwater/bar_style.hpp`. Two classes:

- `BarStylePlugin`: `spec()` (id, title, edge, frame, thickness) and `create()`, which returns
  your bar.
- your bar, a `ui::BarView` (`libs/ui/ui/topbar.hpp`), which:
  - takes a `BarModel` (workspaces and windows, status icons, media, pins, quick actions) in `update()`;
  - keeps one canvas node placed and sized, and paints it with the kit in `paint()`;
  - says what is under the pointer through `hovered()`, using the keys the host acts on:
    `start`, `clock`, `media`, `square`, `status:<key>`, `win:<id>`, `home`;
  - says where each popout opens through `anchor()`, and where each button is through `targetRect()`;
  - hands its canvas across a plugin reload with `stash()` / `adopt()`.

`pill_style.cpp` is all of that in about 200 lines.

## Rules

- Export only `stillwater_bar_style_create` (`STILLWATER_BAR_STYLE_PLUGIN(Class)`), build with
  `-fvisibility=hidden` and, on GCC, `-fno-gnu-unique`.
- **Keep RTTI on**: the host `dynamic_cast`s bars.
- The interface layer hides its symbols, so a style links its own copy of the kit (`sw::ui`,
  static, with `-Wl,--exclude-libs,ALL`). It shares `libskia.so` and the host's `ui::Gpu`.
- The .so must be owned by you or root and not group/other writable, in a folder with the same
  rules. Symlinks are refused.
- Styles are read when the interface layer loads or hot-reloads. A newly installed style shows
  up after the next reload (`myshell-core msg plugin reload`).

## Build, install, try

```bash
cmake --build build --target pill_bar_style
install -Dm755 build/sdk/examples/bar-style/pill_bar_style.so ~/.local/share/stillwater/bar-styles/pill_bar_style.so
myshell-core msg plugin reload
myshell-core msg plugin barstyle          # the styles, * the one in force, and the bar's buttons
myshell-core msg plugin barstyle pill     # or Settings > Desktop > Dock > Installed style
myshell-core msg plugin barstyle topbar   # back to a built-in
```

Over the socket: `GET_BAR_STYLES` (replies `EVENT:BAR_STYLES <json>` and `EVENT:BAR_STYLE <id>`)
and `SET_BAR_STYLE <id> [right|left]`. The choice is saved as `style=<id>` on the account's
`shell_layout.conf` line. If that .so is missing, the layout words on the same line stand.
