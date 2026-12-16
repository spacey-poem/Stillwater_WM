# Stillwater Bar Widget Plugin Example (Scratchpad)

This example implements the **Scratchpad** bar widget using the Stillwater Bar Widget SDK (`include/stillwater/bar_widget.hpp`).

## Features Demonstrated
- **`BarWidgetSpec`**: Declares the bar button (`id`, `title`, `iconName`, `width`, `height`, `position`, `autoClose`, `draggable`, `wantsKeyboard`).
- **Scoped Widget Storage**: Uses `BarWidgetHost::storageDir()` (`$XDG_DATA_HOME/stillwater/widgets/scratchpad/`, mode `0700`) to store `scratchpad.json` via `stillwater::svc::ScratchStore`.
- **Skia UI Kit Editor**: Renders a multi-page editor using `kit::TextArea`, `kit::iconButton`, and `kit::label`.
- **Clipboard Integration**: Uses `BarWidgetHost::copyText()` and `requestPaste()` / `onPaste()`.
- **Trusted Loading**: Exported with `STILLWATER_BAR_WIDGET_PLUGIN(...)` and loaded from `~/.local/share/stillwater/bar-widgets/` or `/usr/local/lib/stillwater/bar-widgets/` with ownership and non-writable permission checks.

## Build & Install
```bash
make
make install
```
