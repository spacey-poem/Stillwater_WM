#!/usr/bin/env bash
# The focused app's controls and shortcuts in the palette's This App (services/atspi_reader.hpp), headless,
# on real apps: Chrome (its tree is only built when asked for; its own menus carry the keys) and GTK4's
# Calculator and Nautilus (deep trees, actions that aren't presses). About a minute.
# A browser's menu is curated (app_menu_config.hpp): its other controls are found under All Commands (chrome).
# With a menu file of its own that has no menus they are listed as they are (chromemenu).
# The menus those controls open, listed as the palette's next level (chromemenu, gtkmenu): opened in the app,
# closed there on the way out, picked from, and what a press brings up unannounced remembered.
# A slider of Chrome's own that has no minimum (vertical tabs' handle): reading it must not end Chrome (chromevalue).
# Needs target/release/stillwater-core with window_popups_dismiss. The runs go at once.
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-ctl-*.
#   [ONLY=chrome|gtk|chromemenu|gtkmenu|chromevalue] scripts/probe/palette_controls.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
cat >"$tmp/page.html" <<'H'
<!doctype html><title>Probe page</title><h1>Orders</h1><button>Page only button</button>
H
cat >"$tmp/lib.sh" <<'H'
M="$MSC_BIN"
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
P() { "$M" msg plugin palette "$@"; }
rows() { P set "$1"; }
# has WHAT QUERY PATTERN, hasnt likewise: a row of the palette for that query
has() { if rows "$2" | grep -qE -- "$3"; then pass "$1"; else fail "$1: no '$3' for '$2'"; rows "$2" | head -12; fi; }
hasnt() { if rows "$2" | grep -qE -- "$3"; then fail "$1: '$3' for '$2'"; else pass "$1"; fi; }
until_ok() { local n=$1; shift; for _ in $(seq "$n"); do if eval "$*" >/dev/null 2>&1; then return 0; fi; sleep 0.25; done; return 1; }
controls() { P native | sed -n 's/^This App.*controls=\([0-9]*\).*/\1/p'; }
# into QUERY PATTERN: the first row like it, clicked
into() { local i; i=$(rows "$1" | grep -E -- "$2" | head -1 | sed -E 's/^[> ]*([0-9]+) .*/\1/'); [ -n "$i" ] && P click "$i" >/dev/null; }
now() { P status; }                     # the level shown
open_items() { python3 "$T/menus.py" "$1"; }   # the menu items the app has on screen
pick() { rows "$1" >/dev/null; P key enter >/dev/null; }
# A private bus has no systemd to start the registry (dbus-broker asks it): by hand.
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
trap 'kill $(jobs -p) 2>/dev/null' EXIT  # it outlives the run otherwise
sleep 0.3
H
cat >"$tmp/chrome.sh" <<H
. $tmp/lib.sh
google-chrome --user-data-dir=$tmp/prof --no-first-run --no-default-browser-check --ozone-platform=wayland file://$tmp/page.html >/dev/null 2>&1 &
H
cat >>"$tmp/chrome.sh" <<'H'
until_ok 60 'P native | grep -q "This App (google-chrome)"' || fail "chrome didn't come up"
sleep 2
[ "$(controls)" = 0 ] && pass "nothing is read before the palette opens" || fail "read before the palette opened"
t0=$(date +%s%N); P open >/dev/null
until_ok 40 '[ "$(controls)" -gt 5 ]' && pass "chrome woken: $(controls) controls, $((($(date +%s%N) - t0) / 1000000)) ms" || fail "chrome has no controls: $(P native | grep '^This App')"
has "a toolbar button" "this reload" "Reload  \((View · Ctrl\+R|All Commands · Controls)\)"
has "a tab's close button says which tab" "this close" "Close  \(All Commands · .*Probe page"
hasnt "a hidden control stays out" "this restore" "Restore  \(button"
hasnt "the page's content stays out" "this page only" "Page only button"
has "a menu's shortcut, no prefix" "ctrl+shift+n" "Ctrl\+Shift\+N"
has "the same, with spaces and the prefix" "this ctrl shift n" "Ctrl\+Shift\+N"
has "its name, no prefix" "reload" "Reload  \("
hasnt "never from the middle of a word" "eload" "Reload  \("
H
cat >"$tmp/gtk.sh" <<H
. $tmp/lib.sh
gnome-calculator >/dev/null 2>&1 &
H
cat >>"$tmp/gtk.sh" <<'H'
until_ok 60 'P native | grep -qi "This App (org.gnome.Calculator)"' || fail "calculator didn't come up"
sleep 1
P open >/dev/null
until_ok 20 '[ "$(controls)" -gt 10 ]' && pass "calculator: $(controls) controls" || fail "calculator has no controls: $(P native | grep '^This App')"
has "a digit" "this 7" " 7  \(.*button"
hasnt "a label's copy action isn't a control" "this label" "\(label"
shown() { python3 "$T/entry.py"; }
pick "this 7"; sleep 0.5
[[ "$(shown)" == *7* ]] && pass "a pick presses it" || fail "7 was not typed: '$(shown)'"
# gvfs starts a network discovery daemon for it that outlives the run: a stand-in (the run's bin is first on PATH).
printf '#!/bin/sh\nexit 1\n' >"$XDG_RUNTIME_DIR/bin/wsdd"; chmod +x "$XDG_RUNTIME_DIR/bin/wsdd"
nautilus >/dev/null 2>&1 &
until_ok 60 'P native | grep -q "This App (org.gnome.Nautilus)"' || fail "nautilus didn't come up"
sleep 1
P open >/dev/null
until_ok 20 '[ "$(controls)" -gt 4 ]' && pass "nautilus: $(controls) controls" || fail "nautilus has no controls: $(P native | grep '^This App')"
has "a control 24 levels down" "this view options" "View Options"
# An app that hangs costs a read its deadline, and the session nothing.
kill -STOP %3; t0=$(date +%s%N); P open >/dev/null; ms=$((($(date +%s%N) - t0) / 1000000)); kill -CONT %3
[ "$ms" -lt 300 ] && pass "a hung app doesn't hold the palette ($ms ms)" || fail "the palette took $ms ms with a hung app"
H
cat >"$tmp/chromemenu.sh" <<H
. $tmp/lib.sh
mkdir -p "\$XDG_CONFIG_HOME/stillwater/app-menus"
echo '{"version":1,"class":"browser","app_id":"google-chrome","menus":[]}' >"\$XDG_CONFIG_HOME/stillwater/app-menus/google-chrome.json"
google-chrome --user-data-dir=$tmp/prof2 --no-first-run --no-default-browser-check --ozone-platform=wayland file://$tmp/page.html >/dev/null 2>&1 &
H
cat >>"$tmp/chromemenu.sh" <<'H'
until_ok 60 'P native | grep -q "This App (google-chrome)"' || fail "chrome didn't come up"
sleep 2; P open >/dev/null; until_ok 40 '[ "$(controls)" -gt 5 ]'; sleep 0.5
has "the menu button is a branch" "this chrome" " Chrome  \(button\).*branch"
into "this chrome" " Chrome  \(button\)" || fail "no Chrome button"
until_ok 12 'now | grep -q "Settings"' && pass "its menu is listed" || fail "no menu: $(now | head -8)"
now | grep -qE "Print.*Ctrl\+P\)" && pass "an item's keys are told from its name" || fail "Print: $(now | grep -i print)"
now | grep -q "#1" && fail "items twice: $(now | grep -m2 "#")" || pass "each item once"
[ "$(open_items chrome)" -gt 5 ] && pass "it is open in the app" || fail "not open in the app"
i=$(now | grep -E "Find and edit" | sed -E 's/^[> ]*([0-9]+) .*/\1/'); P click "$i" >/dev/null
until_ok 12 'now | grep -q "Paste"' && pass "a submenu is the next level" || fail "no submenu: $(now | head -8)"
P key esc >/dev/null; now | grep -q "Settings" && pass "back to the menu" || fail "not back: $(now | head -5)"
P key esc >/dev/null; until_ok 8 '[ "$(open_items chrome)" = 0 ]' && pass "out of it: the app's menu closed" || fail "still open: $(open_items chrome) items"
into "this file" " File  \(button" || fail "no File chip: $(rows "this file" | tail -3)"  # the address bar's: a bubble
sleep 1.5; P open >/dev/null; sleep 0.8
has "what a press brought up is known the next time" "this file" " File  \(button.*opens a dialog"
P key esc >/dev/null; P open >/dev/null; sleep 0.5
into "this chrome" " Chrome  \(button\)"; until_ok 12 'now | grep -q "New tab"'
i=$(now | grep -E " New tab" | sed -E 's/^[> ]*([0-9]+) .*/\1/'); P click "$i" >/dev/null
until_ok 12 '"$M" msg windows | grep -q "New Tab"' && pass "a pick from the menu does it" || fail "no new tab: $("$M" msg windows | grep title)"
until_ok 8 '[ "$(open_items chrome)" = 0 ]' && pass "and the menu is gone" || fail "the menu stayed"
P open >/dev/null; sleep 1
into "this tab search" "Tab search" ; until_ok 12 '! now | grep -q "Opening"'
echo "tab search: $(now | sed -n "/^--/,\$p" | tr "\n" " ")"; P key esc >/dev/null
H
mkdir -p "$tmp/prof3/Default"
echo '{"vertical_tabs":{"enabled":true}}' >"$tmp/prof3/Default/Preferences"
cat >"$tmp/chromevalue.sh" <<H
. $tmp/lib.sh
google-chrome --user-data-dir=$tmp/prof3 --no-first-run --no-default-browser-check --ozone-platform=wayland file://$tmp/page.html >$tmp/chrome3.log 2>&1 &
H
cat >>"$tmp/chromevalue.sh" <<'H'
chrome=$!
until_ok 60 'P native | grep -q "This App (google-chrome)"' || fail "chrome didn't come up"
sleep 2
for _ in 1 2 3; do P open >/dev/null; until_ok 12 '[ "$(controls)" -gt 5 ]'; sleep 1; P key esc >/dev/null; done
if kill -0 $chrome 2>/dev/null; then
    pass "chrome lives through the palette"
    [ "$(python3 "$T/menus.py" chrome slider)" -gt 0 ] && pass "with such a slider on screen" || fail "no slider on screen: nothing was tested"
else fail "chrome died: $(grep 'dbus\[' "$T/chrome3.log")"; fi
H
cat >"$tmp/gtkmenu.sh" <<H
. $tmp/lib.sh
gnome-calculator >/dev/null 2>&1 &
H
cat >>"$tmp/gtkmenu.sh" <<'H'
until_ok 60 'P native | grep -qi "This App (org.gnome.Calculator)"' || fail "calculator didn't come up"
sleep 1; P open >/dev/null; until_ok 20 '[ "$(controls)" -gt 10 ]'
into "this main menu" "Main Menu.*branch" && pass "the menu button is a branch" || fail "main menu: $(rows "this main menu" | tail -3)"
until_ok 12 'now | grep -q "F1"' && pass "its items, named by their labels, with keys: $(now | grep F1)" || fail "no menu: $(now | head -12)"
P key esc >/dev/null; until_ok 8 '[ "$(open_items gnome-calc)" = 0 ]' && pass "out of it: the app's menu closed" || fail "still open: $(open_items gnome-calc) items"
into "this main menu" "Main Menu.*branch"; until_ok 12 'now | grep -qE "Ctrl\+\?"'
i=$(now | grep -E "Ctrl\+\?" | sed -E 's/^[> ]*([0-9]+) .*/\1/'); P click "$i" >/dev/null
until_ok 12 'python3 "$T/menus.py" gnome-calc dialog | grep -qv "^0$"' && pass "a pick opens its dialog" || fail "no shortcuts dialog"
H
cat >"$tmp/menus.py" <<'H'
# How many menu items (or, with a second word, objects of that role) an app has on screen.
import sys
import gi
from gi.repository import Gio, GLib
s = Gio.bus_get_sync(Gio.BusType.SESSION)
a = s.call_sync("org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", None, None, 0, 2000)[0]
b = Gio.DBusConnection.new_for_address_sync(a, Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
def c(d, p, i, m, v=None):
    try: return b.call_sync(d, p, i, m, v, None, 0, 1000).unpack()
    except GLib.Error: return None
A = "org.a11y.atspi.Accessible"
want = sys.argv[2] if len(sys.argv) > 2 else "menu item"
n = 0
for d, p in c("org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root", A, "GetChildren")[0]:
    pid = c("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixProcessID", GLib.Variant("(s)", (d,)))[0]
    if sys.argv[1] not in open(f"/proc/{pid}/comm").read(): continue
    todo = [(d, p, 0)]
    while todo:
        x, y, deep = todo.pop()
        lo = (c(x, y, A, "GetState") or ([0, 0],))[0][0]
        if deep > 1 and not lo >> 30 & 1: continue
        if lo >> 25 & 1 and want in (c(x, y, A, "GetRoleName") or ("",))[0]: n += 1
        todo += [(q, r, deep + 1) for q, r in (c(x, y, A, "GetChildren") or ([],))[0]]
print(n)
H
cat >"$tmp/entry.py" <<'H'
# The texts of Calculator's entry, over the accessibility bus.
import gi
from gi.repository import Gio, GLib
s = Gio.bus_get_sync(Gio.BusType.SESSION)
a = s.call_sync("org.a11y.Bus", "/org/a11y/bus", "org.a11y.Bus", "GetAddress", None, None, 0, 2000)[0]
b = Gio.DBusConnection.new_for_address_sync(a, Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
def c(d, p, i, m, v=None):
    try: return b.call_sync(d, p, i, m, v, None, 0, 1000).unpack()
    except GLib.Error: return None
A = "org.a11y.atspi.Accessible"
todo = [("org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root")]
while todo:
    d, p = todo.pop()
    if (c(d, p, A, "GetRoleName") or ("",))[0] in ("text", "text box", "entry"):
        t = c(d, p, "org.a11y.atspi.Text", "GetText", GLib.Variant("(ii)", (0, -1)))
        if t: print(t[0])
    todo += (c(d, p, A, "GetChildren") or ([],))[0]
H
run() { timeout 75 "$root/scripts/headless-shell.sh" -n "ctl-$1" -t 58 -s true -p "$plugin" -- "T=$tmp bash $tmp/$1.sh" >/dev/null 2>&1 || true; }
for k in ${ONLY:-chrome gtk chromemenu gtkmenu chromevalue}; do run "$k" & done; wait
bad=0
for k in ${ONLY:-chrome gtk chromemenu gtkmenu chromevalue}; do
    echo "== $k"; cat "/tmp/msc-ctl-$k/extra.log"
    grep -q '^PASS' "/tmp/msc-ctl-$k/extra.log" && ! grep -q '^FAIL' "/tmp/msc-ctl-$k/extra.log" || bad=1
done
exit $bad
