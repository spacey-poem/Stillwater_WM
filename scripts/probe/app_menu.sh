#!/usr/bin/env bash
# The menu made for the focused app (services/app_menu.hpp) in the menu pill, headless, on real apps, with the
# pointer: LibreOffice Calc (its menu bar read whole, run with the menus closed), Nautilus (no menu bar: made from its
# controls), Chrome (dbusmenu and the toolbar), VS Code (titles whose menus are filled as they open). About a minute;
# the runs go at once. An app that isn't installed is skipped. LibreOffice is the snap, run on its own base with
# bubblewrap, so that nothing of the live session is reached.
# Prints PASS/FAIL lines; leaves everything in /tmp/msc-am-* (menu.png: the pill open).
#   [ONLY="calc nautilus chrome code"] scripts/probe/app_menu.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT
echo '<!doctype html><title>Probe page</title><h1>Orders</h1>' >"$tmp/page.html"
cat >"$tmp/lib.sh" <<'H'
M="$MSC_BIN"
pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
A() { local o; o=$("$M" msg plugin appmenu "$@"); printf "%s\n" "$o" 2>/dev/null; }
until_ok() { local n=$1; shift; for _ in $(seq "$n"); do if eval "$*" >/dev/null 2>&1; then return 0; fi; sleep 0.25; done; return 1; }
has() { if A | grep -qE -- "$2"; then pass "$1"; else fail "$1: no '$2'"; fi; }
hasnt() { if A | grep -qE -- "$2"; then fail "$1: '$2'"; else pass "$1"; fi; }
id() { A | grep -E -- "$1" | head -1 | sed -E 's/^\[(-?[0-9]+)\].*/\1/'; }
at() { "$M" msg pointer "$@" >/dev/null; sleep 0.12; }
# click LABEL: that title or row of the pill
click() { local p; p=$(A show | grep -E "^(title|row) [0-9-]+ [0-9-]+ $1\$" | tail -1 | cut -d' ' -f2,3); [ -n "$p" ] || { echo "  no '$1' in: $(A show | tr '\n' '|')"; return 1; }; at $p; at $p press; at $p release; sleep 0.4; }
reveal() { at 400 400; at 0 0; at 1 0; until_ok 12 'A show | grep -q ^shown'; }
rowsn() { A show | grep -c '^row'; }
shot() { grim "$XDG_RUNTIME_DIR/$1.png" 2>/dev/null || true; }
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
trap 'kill $(jobs -p) 2>/dev/null' EXIT
printf '#!/bin/sh\nexit 1\n' >"$XDG_RUNTIME_DIR/bin/wsdd"; chmod +x "$XDG_RUNTIME_DIR/bin/wsdd"
sleep 0.3
H
# ---- Calc
L=/snap/libreoffice/current; G=/snap/gnome-46-2404/current; X=x86_64-linux-gnu
mkdir -p "$tmp/lo"
cat >"$tmp/loaders.cache" <<H
"$G/usr/lib/$X/gdk-pixbuf-2.0/2.10.0/loaders/libpixbufloader_svg.so"
"svg" 6 "gdk-pixbuf" "Scalable Vector Graphics" "LGPL"
"image/svg+xml" ""
"svg" ""
" <svg" "*    " 100

H
cat >"$tmp/calc.sh" <<H
. $tmp/lib.sh
[ -x $L/lib/libreoffice/program/soffice.bin ] && [ -d $G ] && command -v bwrap >/dev/null || { echo "SKIP no LibreOffice snap"; exit; }
lo() { bwrap --ro-bind /snap/core24/current / --dev-bind /dev /dev --proc /proc --ro-bind /sys /sys --tmpfs /run --tmpfs /home --tmpfs /var/tmp \
 --bind /tmp /tmp --ro-bind /snap /snap --ro-bind /etc/passwd /etc/passwd --bind "\$XDG_RUNTIME_DIR" "\$XDG_RUNTIME_DIR" --setenv HOME $tmp/lo \
 --setenv LD_LIBRARY_PATH $G/usr/lib/$X:$L/usr/lib/$X:$L/lib/$X:/snap/mesa-2404/current/usr/lib/$X --setenv GDK_PIXBUF_MODULE_FILE $tmp/loaders.cache \
 --setenv XDG_DATA_DIRS $L/usr/share:$G/usr/share:/usr/share --setenv XKB_CONFIG_ROOT $G/usr/share/X11/xkb --setenv SAL_USE_VCLPLUGIN gtk3 \
 $L/lib/libreoffice/program/soffice.bin --norestore --nologo --calc -env:UserInstallation=file://$tmp/lo/prof; }
(lo; lo) >"\$XDG_RUNTIME_DIR/app.log" 2>&1 &
H
cat >>"$tmp/calc.sh" <<'H'
until_ok 100 '"$M" msg windows | grep -q "LibreOffice Calc"' || fail "Calc didn't come up: $(tail -1 "$XDG_RUNTIME_DIR/app.log")"
sleep 3
[ "$(A | wc -l)" -lt 3 ] && pass "nothing is read before it is asked" || fail "read before: $(A | wc -l)"
t0=$(date +%s%N); A read >/dev/null; until_ok 30 '[ "$(A | wc -l)" -gt 300 ]' && pass "its menu bar: $(A | wc -l) entries, $((($(date +%s%N) - t0) / 1000000)) ms" || fail "only $(A | wc -l) entries"
A >"$XDG_RUNTIME_DIR/menu.txt"
has "a deep entry with its keys" "File > New > Spreadsheet  Ctrl\+N  <- press"
has "check items say their state" "View > .*\((on|off)\)"
[ "$(A | grep -cE "^\[[0-9]+\] File  *$|^\[[0-9]+\] File$")" = 1 ] && pass "one File" || fail "File: $(A | grep -E "\] File$")"
echo "titles: $(A | sed -E 's/^\[[0-9]+\] //' | grep -v ' > ' | tr '\n' ',')"; echo "disabled: $(A | grep -c '(disabled)')"
"$M" msg plugin palette open >/dev/null; sleep 0.6
until_ok 12 '"$M" msg plugin palette set "this freeze" | grep -q "Freeze"' && pass "the palette lists the same menu" || fail "palette: $("$M" msg plugin palette set "this freeze" | head -8)"
"$M" msg plugin palette close >/dev/null; sleep 0.5
reveal && pass "the corner brings the pill down" || fail "no pill: $(A show | head -1)"
until_ok 12 'A show | grep -q "^title .* Insert$"'; click Help && [ "$(rowsn)" -gt 3 ] && pass "Help's rows: $(rowsn)" || fail "Help has $(rowsn) rows"
shot menu
click "About LibreOffice.*"; until_ok 16 '"$M" msg windows | grep -q "About LibreOffice"' && pass "a click ran it with the app's menu closed" || fail "no About dialog"
H
# ---- Nautilus
cat >"$tmp/nautilus.sh" <<H
. $tmp/lib.sh
command -v nautilus >/dev/null || { echo "SKIP no nautilus"; exit; }
nautilus >/dev/null 2>&1 &
H
cat >>"$tmp/nautilus.sh" <<'H'
until_ok 80 '"$M" msg windows | grep -q "org.gnome.Nautilus"' || fail "nautilus didn't come up"
sleep 2; reveal && pass "the corner brings the pill down" || fail "no pill"
until_ok 20 '[ "$(A | wc -l)" -gt 8 ]' && pass "a menu made of its controls: $(A | sed -E 's/^\[[0-9]+\] //;s/  <-.*//' | grep -v ' > ' | tail -n +2 | tr '\n' ',')" || fail "no menu"
A >"$XDG_RUNTIME_DIR/menu.txt"
sleep 0.5; T=$(A | grep -E '^\[[0-9]+\] Menu  <- opens' >/dev/null && echo Menu)
[ -n "$T" ] && pass "its menu button is the first menu" || fail "no Menu: $(A | head -5)"
click Menu; until_ok 16 '[ "$(A show | grep -c "^row")" -gt 3 ]' && pass "filled as it opens: $(rowsn) rows" || fail "not filled: $(A show | tail -3)"
shot menu
at 400 500; at 400 500 press; at 400 500 release; sleep 0.8
[ "$(python3 "$T0/menus.py" nautilus)" = 0 ] && pass "left: the app's menu closed" || fail "still open in the app"
reveal; until_ok 12 'A show | grep -q "title .* Menu"'; click Menu; until_ok 16 'A show | grep -q "^row.*Keyboard Shortcuts"'
click "Keyboard Shortcuts"; until_ok 16 'python3 "$T0/menus.py" nautilus dialog | grep -qv "^0$"' && pass "a click on its row opens the dialog" || { fail "no dialog"; grep -i "not pressed" "$XDG_RUNTIME_DIR/core.log" | tail -2; }
H
# ---- Chrome
cat >"$tmp/chrome.sh" <<H
. $tmp/lib.sh
command -v google-chrome >/dev/null || { echo "SKIP no chrome"; exit; }
google-chrome --user-data-dir=$tmp/prof --no-first-run --no-default-browser-check --ozone-platform=wayland file://$tmp/page.html >/dev/null 2>&1 &
H
cat >>"$tmp/chrome.sh" <<'H'
until_ok 80 '"$M" msg windows | grep -q "Probe page"' || fail "chrome didn't come up"
sleep 2; reveal || fail "no pill"
until_ok 40 'A | grep -q "Controls > Reload"' && pass "toolbar controls beside its own menus" || fail "no Controls: $(A | grep -v ' > ' | tr '\n' ' ')"
A >"$XDG_RUNTIME_DIR/menu.txt"
has "its own menus" "<- dbusmenu"; has "tabs" "Tabs > Probe page"
echo "titles: $(A | sed -E 's/^\[[0-9]+\] //' | grep -v ' > ' | tr '\n' ',')"
shot menu; click File; sleep 0.6; shot file; click "New tab"; until_ok 16 '"$M" msg windows | grep -q "\"title\": \"New Tab"' && pass "File > New Tab by its dbusmenu" || fail "no new tab: $(A show | head -14 | tr '\n' '|')"
H
# ---- VS Code
cat >"$tmp/code.sh" <<H
. $tmp/lib.sh
command -v code >/dev/null || { echo "SKIP no code"; exit; }
code --user-data-dir=$tmp/code --extensions-dir=$tmp/codeext --ozone-platform=wayland --disable-workspace-trust --skip-welcome $tmp/page.html >/dev/null 2>&1 &
H
cat >>"$tmp/code.sh" <<'H'
until_ok 90 '"$M" msg windows | grep -qi "visual studio code"' || fail "code didn't come up"
sleep 4; "$M" msg windows | grep app_id; reveal || fail "no pill"
until_ok 40 'A | grep -qE "\] File  <- opens"' && pass "its titles: $(A | sed -E 's/^\[[0-9]+\] //;s/  <-.*//' | grep -v ' > ' | tail -n +2 | tr '\n' ',')" || fail "no File: $(A | head -5) $("$M" msg plugin palette native | grep "This App (")"
A >"$XDG_RUNTIME_DIR/menu.txt"
click File; until_ok 16 '[ "$(A show | grep -c "^row")" -gt 5 ]' && pass "File filled as it opens: $(rowsn) rows" || fail "File: $(A show | grep ^row | head -3)"
A | grep -E '\] File' >"$XDG_RUNTIME_DIR/file.txt"; shot menu; click "New Text File"; until_ok 16 '"$M" msg windows | grep -q "Untitled-1"' && pass "File > New Text File" || fail "no new file: $("$M" msg windows | grep title)"
H
sed -n "/menus.py\" <<'H'/,/^H\$/p" "$root/scripts/probe/palette_controls.sh" | sed '1d;$d' >"$tmp/menus.py"
for k in calc nautilus chrome code; do mkdir -p "$tmp/conf-$k/MyShell"; printf '[TopBar]\nappMenuCorner=true\n\n[AppAutomation]\ncom.microsoft.VSCode=atspi\ncode=atspi\n' >"$tmp/conf-$k/MyShell/TelemetryService.conf"; done
run() { timeout 80 "$root/scripts/headless-shell.sh" -n "am-$1" -t 64 -s true -C "$tmp/conf-$1" -p "$plugin" -- "T0=$tmp bash $tmp/$1.sh" >/dev/null 2>&1 || true; }
for k in ${ONLY:-calc nautilus chrome code}; do run "$k" & done; wait
bad=0
for k in ${ONLY:-calc nautilus chrome code}; do
    echo "== $k"; cat "/tmp/msc-am-$k/extra.log"
    grep -q '^PASS\|^SKIP' "/tmp/msc-am-$k/extra.log" && ! grep -q '^FAIL' "/tmp/msc-am-$k/extra.log" || bad=1
done
exit $bad
