# Stillwater Desktop Widget Plugin Example (Weather)

This example implements a **Weather** desktop widget using the Stillwater Desktop Widget SDK (`include/stillwater/desktop_widget.hpp`).

## Features Demonstrated
- **`DesktopWidgetSpec`**: Declares the widget's grid size (`defaultCellsW = 3`, `defaultCellsH = 2` on the desktop 96×104 cell grid).
- **Location Services**: Queries `DesktopWidgetHost::location()` (`stillwater::svc::LocationFix` from GeoClue2 / Google Geolocation).
- **Free Weather Provider**: Fetches current conditions and daily high/low from **Open-Meteo** (`https://api.open-meteo.com/v1/forecast`, no API key required) on a background worker thread.
- **Scoped Storage Cache**: Caches the last forecast in `DesktopWidgetHost::storageDir()` (`$XDG_DATA_HOME/stillwater/widgets/weather/weather_cache.json`, mode `0700`).
- **Trusted Loading**: Exported with `STILLWATER_DESKTOP_WIDGET_PLUGIN(...)` and loaded from `~/.local/share/stillwater/desktop-widgets/` or `/usr/local/lib/stillwater/desktop-widgets/`.

## Build & Install
```bash
make
make install
```
