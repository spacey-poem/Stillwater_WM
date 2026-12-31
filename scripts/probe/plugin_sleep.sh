#!/usr/bin/env bash
# Bars that aren't in use sleep, and compiled code comes from the compile service (docs/plugins.md "Compiled plugins"),
# headless, the interface in a process of its own: two bars enabled with the built-in one in use load nothing; the one chosen
# runs, a command wakes the other for a while; both sleep again; a reload; one nobody compiled yet (the built-in stands in,
# then its own); and what all of it leaves in memory. Mac-like's code is asked of this machine's compile service when it
# has one. About 90 s.
#   scripts/probe/plugin_sleep.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
app="$here/build/tools/app-host/stillwater-app"
if [ -z "${MSC_BIN:-}" ]; then
    for f in build/plugin-pkg/dev.example.{maclike,tidebar}/shell.wasm build/split/stillwater-interface build/tools/app-host/stillwater-app; do
        [ -e "$here/$f" ] || { echo "no $f (packages/*/build.sh, cmake -S plugin/split -B build/split)" >&2; exit 1; }
    done
    export SPLIT=1 STILLWATER_WASM_LIB="$here/target/release/libstillwater_wasm.so"
    export STILLWATER_APP_BIN=/bin/true  # nothing asked of the service but below
fi
. "$here/scripts/probe/in_session.sh" plugin-sleep 90 true "$@"

m() { "$core" msg plugin "$@" 2>&1; }
until_() { local w=$1 r; shift; for _ in $(seq 40); do r="$("$@")"; grep -qE "$w" <<<"$r" && break; sleep 0.5; done; echo "$r"; }
mac=dev.example.maclike tide=dev.example.tidebar
dir="${XDG_DATA_HOME:-$HOME/.local/share}/stillwater/plugins"; mkdir -p "$dir"
cp -r "$here/build/plugin-pkg/$mac" "$here/build/plugin-pkg/$tide" "$dir/"
# Tidebar as nobody has compiled it: a section of its own that says nothing, so another name in the service's folder.
rm "$dir/$tide/SIGNATURE"
uncompiled() {
    python3 - "$dir/$tide/shell.wasm" "$dir/$tide/manifest.json" <<'PY'
import json, os, sys
open(sys.argv[1], "ab").write(bytes([0, 21, 4]) + b"none" + os.urandom(16))
d = json.load(open(sys.argv[2])); d["contributes"]["commands"][0]["keys"] = "Super+Alt+F8"; json.dump(d, open(sys.argv[2], "w"))
PY
}
uncompiled
# The interface: this run's core's child (its /proc is closed, but for this).
p="$(for c in $(pgrep -x stillwater-core); do tr "\0" " " </proc/$c/cmdline | grep -q "$XDG_RUNTIME_DIR/inside.sh" && echo "$c"; done | head -1)"
ui() { pgrep -P "$p" -x sw-interface | tail -1; }
anon() { awk '/^RssAnon/ {print int($2 / 1024)}' "/proc/$(ui)/status"; }
compiles() { cat /proc/"$(ui)"/task/*/comm | grep -c swr-compile; }

[ -n "$(ui)" ] || echo "FAIL the interface's process not found"
m pkg enable $mac >/dev/null
served=""
if [ -S /run/stillwater-wasm.sock ] && "$app" --precompile; then served=1; fi
m pkg enable $tide >/dev/null
r="$(m pkg list)"
has "enabled, not in use: Mac-like asleep" "$mac .*: asleep" "$r"
has "enabled, not in use: Tidebar asleep" "$tide .*: asleep" "$r"
[ "$(compiles)" = 0 ] && echo "PASS nothing was compiled for them" || echo "FAIL compiled for bars not in use"
start=$(anon)
has "both can be chosen" "ext-dev-example-maclike-dock.*ext-dev-example-tidebar-tide" "$(m barstyle list | tr '\n' ' ')"

m barstyle ext-dev-example-maclike-dock >/dev/null
has "chosen: it runs" "$mac .*: running" "$(until_ "$mac .*: running" m pkg list)"
has "chosen: its bar is there" "PASS" "$(sleep 1; m pkg run $mac/state | grep -qi 'bar [0-9]\|paint' && echo PASS || m pkg run $mac/state)"
has "the other sleeps on" "$tide .*: asleep" "$(m pkg list)"
if [ -n "$served" ]; then
    [ "$(compiles)" = 0 ] && echo "PASS its code was the service's" || echo "FAIL compiled in the interface though the service had it"
    # A bar that draws takes some 50 MB (its fonts, pictures, wasm memory); compiling it here would leave 150.
    a=$(anon); [ "$a" -lt $((start + 90)) ] && echo "PASS memory with it: $start -> $a MB" || echo "FAIL memory with it: $start -> $a MB"
fi

m reload >/dev/null; sleep 2
r="$(until_ "$mac .*: running" m pkg list)"
has "over a reload: the one in use runs" "$mac .*: running" "$r"
has "over a reload: the other sleeps" "$tide .*: asleep" "$r"

# Not compiled yet: the built-in stands in for as long as it takes.
m barstyle ext-dev-example-tidebar-tide >/dev/null
has "not compiled yet: it comes" "$tide .*: running" "$(until_ "$tide .*: running" m pkg list)"
has "not compiled yet: its bar is there" "PASS" "$(sleep 1; m pkg run $tide/state | grep -qi 'bar [0-9]\|paint' && echo PASS || m pkg run $tide/state)"
has "the style is that one" "\* ext-dev-example-tidebar-tide" "$(m barstyle list)"
sleep 1; a=$(anon); [ "$a" -lt $((start + 260)) ] && echo "PASS compiled here, given back: $start -> $a MB" || echo "FAIL compiled here: $start -> $a MB"
has "out of use: asleep" "$mac .*: asleep" "$(until_ "$mac .*: asleep" m pkg list)"

m barstyle builtin >/dev/null
has "a command wakes it" "." "$(m pkg run $mac/state)"
has "a command wakes it: running" "$mac .*: running" "$(m pkg list)"
r="$(until_ "$tide .*: asleep" m pkg list)"
has "the built-in again: Tidebar asleep" "$tide .*: asleep" "$r"
has "after the command: asleep" "$mac .*: asleep" "$(until_ "$mac .*: asleep" m pkg list)"
m barstyle ext-dev-example-maclike-dock >/dev/null
has "chosen again: it runs" "$mac .*: running" "$(until_ "$mac .*: running" m pkg list)"
m pkg disable $mac >/dev/null
has "turned off in use: the built-in" "$mac .*: disabled" "$(m pkg list)"
has "still there" "bar: canvas" "$(m barstyle list)"

# A command nobody waits for (a key's) on a bar that isn't compiled: kept until it is, then run.
m pkg disable $tide >/dev/null; uncompiled; m pkg enable $tide >/dev/null; sleep 1
k() { "$core" msg realkey "$@" >/dev/null; }
k 125 press; k 56 press; k 66; k 56 release; k 125 release
has "a key's command: it wakes" "$tide .*: running" "$(until_ "$tide .*: running" m pkg list)"
log="$(grep -E "plugin (keys|command)" "$XDG_RUNTIME_DIR/core.log")"
has "a key's command: taken" "plugin keys: $tide/state" "$log"
has "a key's command: run" "plugin command $tide/state: run" "$log"
echo finished
