#!/usr/bin/env bash
# Our apps started while the core is busy, headless: behind stillwater-between what the seat has (a pointer, a keyboard) can come in
# one go with the answer to an app's first roundtrip. An app that listens only afterwards never has either: a window that is drawn
# and takes no click. The core is held up a few ms at a time while Settings, Files and an app of stillwater-app start, until each has
# met that moment; each must have both, and hear a click.   PASS/FAIL lines; the clients' protocol logs in /tmp/msc-busy-start/.
#   [ONLY="settings files app"] [BINS=/usr/local/bin] scripts/probe/busy_start.sh [PLUGIN.so]        BINS: other builds of them
# Needs target/release/{stillwater-core,stillwater-between}, build/ and build/plugin-runtime-test/app.wasm (crates/plugin-runtime/tests/run.sh).
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
. "$here/scripts/probe/in_session.sh" busy-start 75 true "$@"
R="$XDG_RUNTIME_DIR"; B="$here/target/release/stillwater-between"
m() { "$core" msg "$@"; }
# This run's own core, by the folder its command names.
pid="$(for p in $(pgrep -u "$UID" -x stillwater-core); do tr '\0' ' ' <"/proc/$p/cmdline" | grep -qF -- "$R/inside.sh" && echo "$p"; done | head -1)"
[ -n "$pid" ] || { echo "FAIL this run's core wasn't found"; echo finished; exit; }
trap 'kill -CONT "$pid" 2>/dev/null' EXIT
# held SECONDS: the core stopped 3 ms of every 3.3.
held() { python3 - "$pid" "$1" <<'P'
import os, signal, sys, time
pid, end = int(sys.argv[1]), time.monotonic() + float(sys.argv[2])
try:
    while time.monotonic() < end:
        os.kill(pid, signal.SIGSTOP); time.sleep(0.003)
        os.kill(pid, signal.SIGCONT); time.sleep(0.0003)
finally:
    os.kill(pid, signal.SIGCONT)
P
}
click() { m pointer "$1" "$2" >/dev/null; sleep 0.2; m pointer "$1" "$2" press >/dev/null; sleep 0.1; m pointer "$1" "$2" release >/dev/null; sleep 0.4; }
# Whether the seat was heard of before the app asked anything after its first roundtrip.
met() { awk '/wl_callback#3\.done/ {on = 1; next} on && / -> / {exit} on && /wl_seat#[0-9]+\.capabilities/ {hit = 1; exit} END {exit !hit}' "$1"; }
# app NAME PROGRAM...
app() {
    local name=$1 log p i met=0 dead=0 heard=""; shift
    for i in $(seq 12); do
        log="$R/$name-$i.log"
        held 1 & local h=$!
        WAYLAND_DEBUG=client "$B" "$@" >"$log" 2>&1 & p=$!
        for _ in $(seq 30); do grep -q 'wl_seat#.*get_keyboard' "$log" && break; sleep 0.1; done
        grep -q 'wl_seat#.*get_pointer' "$log" && grep -q 'wl_seat#.*get_keyboard' "$log" || dead=$((dead + 1))
        wait "$h"
        if met "$log"; then
            met=$((met + 1))
            if [ -z "$heard" ]; then
                for _ in $(seq 30); do m windows | grep -q '"app_id"' && break; sleep 0.1; done
                sleep 0.8; click 960 540
                heard="$(grep -c 'wl_pointer#.*button(' "$log")"
            fi
        fi
        kill "$p" 2>/dev/null; wait "$p" 2>/dev/null
        [ "$met" -ge 3 ] && break
    done
    [ "$met" -gt 0 ] && echo "PASS $name: the moment was met ($met of $i starts)" || echo "FAIL $name: the moment was never met in $i starts: this run says nothing"
    [ "$dead" -eq 0 ] && echo "PASS $name: a pointer and a keyboard at every start" || echo "FAIL $name: $dead of $i starts without a pointer or keyboard"
    [ "${heard:-0}" -ge 2 ] && echo "PASS $name: it hears a click" || echo "FAIL $name: ${heard:-0} button events of a click"
}
for _ in $(seq 80); do m plugin ping >/dev/null 2>&1 && break; sleep 0.25; done
at() { [ -n "${BINS:-}" ] && echo "$BINS/$2" || echo "$here/build/tools/$1/$2"; }
for what in ${ONLY:-settings files app}; do
    case $what in
    settings) app settings "$(at settings stillwater-settings)" --read-only ;;
    files) mkdir -p "$R/some"; app files "$(at files-neo stillwater-files-neo)" "$R/some" ;;
    app)
        id=dev.stillwater.busystart; dir="${XDG_DATA_HOME:-$HOME/.local/share}/stillwater/plugins/$id"; mkdir -p "$dir"
        cp "$here/build/plugin-runtime-test/app.wasm" "$dir/" || { echo "FAIL app: no app.wasm"; continue; }
        echo '{"id": "'$id'", "name": "Busy start", "version": "0.1.0", "sdk": "1", "parts": {"app": "app.wasm"}, "contributes": {"apps": [
            {"id": "notes", "title": "Notes", "icon": "edit_note", "windows": [{"id": "main", "kind": "window", "size": [900, 700]}]}]}}' >"$dir/manifest.json"
        m plugin pkg reload >/dev/null; sleep 1; m plugin pkg enable $id; sleep 1
        app app "$(at app-host stillwater-app)" $id notes ;;
    esac
done
echo finished
