#!/usr/bin/env bash
# Files and Settings on the accessibility bus (libs/ui/ui/a11y), headless, each in a session of its own and
# read by the library screen readers use (python3-gi's Atspi): the tree, presses, sliders, text, dialogs,
# events, a password told as dots only, a file reference that went stale, and nothing drawn for a reader
# until there is one. Under a minute. PASS/FAIL lines; all said is in /tmp/msc-a11y-*/extra.log.
#   [ONLY=settings|files] scripts/probe/a11y_apps.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    for s in ${ONLY:-settings files}; do
        A11Y_PART=$s "$here/scripts/headless-shell.sh" -s true -n "a11y-$s" -t 80 -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1 &
    done
    wait
    bad=0
    for s in ${ONLY:-settings files}; do
        out="/tmp/msc-a11y-$s/extra.log"
        sed -nE "s/^(PASS|FAIL) /\1 $s: /p" "$out"
        grep -q '^FAIL' "$out" && bad=1
        grep -qx finished "$out" || { echo "FAIL $s: cut off: $out"; bad=1; }
    done
    exit $bad
fi
trap 'kill $(jobs -p) 2>/dev/null' EXIT
export STILLWATER_A11Y_DEBUG=3000 PYTHONDONTWRITEBYTECODE=1
# A private bus has no systemd to start the registry (dbus-broker asks it): by hand.
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
sleep 0.3
log="$HOME/app.log"
if [ "$A11Y_PART" = settings ]; then
    "$here/build/tools/settings/stillwater-settings" --page sound >"$log" 2>&1 &
    sleep 2
    python3 "$here/scripts/probe/a11y_settings.py" "$log" && {
        # The reader is gone (libatspi's deregister doesn't reach the registry: only its leaving does)
        for _ in $(seq 40); do [[ "$(tail -n 1 "$log")" == *"no longer read" ]] && break; sleep 0.2; done
        [[ "$(tail -n 1 "$log")" == *"no longer read" ]] && echo "PASS once the reader is gone it stops" || echo "FAIL once the reader is gone it stops"
    }
else
    mkdir -p "$HOME/Docs/Sub"; echo in >"$HOME/Docs/Sub/in.txt"; echo hello >"$HOME/Docs/a.txt"; echo '# T' >"$HOME/Docs/b.md"
    "$here/build/tools/files-neo/stillwater-files-neo" "$HOME/Docs" >"$log" 2>&1 &
    sleep 2
    python3 "$here/scripts/probe/a11y_files.py" "$HOME/Docs"
fi && echo finished
"$MSC_BIN" msg quit
