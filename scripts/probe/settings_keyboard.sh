#!/usr/bin/env bash
# The keyboard in all of Settings (libs/ui/ui/kit/key_nav.*) and Settings > System > Accessibility, headless: Tab, Shift+Tab, F6, arrows, Enter,
# Space and Escape as real keys, and where the focus is read over the accessibility bus. Three sessions side by side: page (the Accessibility
# page's stops, switches, ways to other pages), window (the list of pages, folded and not, the search, title bar, a slider, a field, the
# terminal), dialog (the shortcut card). DARK=1. Pictures: /tmp/msc-skeys-*/kb-*.png
#   [ONLY="page window dialog"] [SPLIT=1] scripts/probe/settings_keyboard.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    export STILLWATER_SPEECH_DIR="$here/build/tools/speech" MYSHELL_KEY_CAPTURE_EXE="$here/build/tools/settings/stillwater-settings"
    for s in ${ONLY:-page window dialog}; do
        KEYS_PART=$s "$here/scripts/headless-shell.sh" -s true -n "skeys-$s" -t 75 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
    done
    wait
    bad=0
    for s in ${ONLY:-page window dialog}; do
        out="/tmp/msc-skeys-$s/extra.log"
        sed -nE "s/^(PASS|FAIL) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
export STILLWATER_A11Y_DEBUG=3000 PYTHONDONTWRITEBYTECODE=1
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
if [ -n "${DARK:-}" ]; then  # Settings goes by the file
    mkdir -p "$XDG_CONFIG_HOME/MyShell"
    sed 's/^lastDarkMode=.*/lastDarkMode=true/' "$here/data/defaults/TelemetryService.conf" >"$XDG_CONFIG_HOME/MyShell/TelemetryService.conf"
    "$MSC_BIN" msg plugin dark on >/dev/null
fi
case $KEYS_PART in page) p=accessibility ;; window) p=pointer ;; dialog) p=keys ;; esac
"$here/build/tools/settings/stillwater-settings" --page $p >"$HOME/app.log" 2>&1 &
sleep 2.5
python3 "$here/scripts/probe/settings_keyboard.py" "$KEYS_PART" "$(dirname "$HOME")" && echo finished
"$MSC_BIN" msg quit
