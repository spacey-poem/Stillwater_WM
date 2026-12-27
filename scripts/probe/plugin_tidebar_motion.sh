#!/usr/bin/env bash
# Tidebar's own minimize and restore (packages/tidebar src/flight.rs), headless (docs/plugins.md "Bars that
# animate windows"): PASS/FAIL lines and screenshots in /tmp/msc-tidemotion-*/.
# Three runs side by side: how it looks at points of the way, and what
# happens round it: two at once, turned round half way, closed on the way, a window hidden from captures, a
# changed bar on the way, the permission taken back; and a bar whose flights crash, hang or are slow (built here, the
# crate's `faults` feature; the first time about a minute more): the window always gets where it was going.
#   scripts/probe/plugin_tidebar_motion.sh [PLUGIN.so]        DARK=1: the dark theme; ONLY=look|round|faults
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
pkgs="$root/build/plugin-pkg"
[ -f "$pkgs/dev.example.tidebar/shell.wasm" ] || { echo "no $pkgs/dev.example.tidebar (packages/tidebar/build.sh)" >&2; exit 1; }
[ -x "$root/build/probe/scroll_probe" ] || "$root/scripts/probe/build.sh" >/dev/null
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
# The helpers are the popouts probe's.
sed -n "/common.sh\" <<'EOS'/,/^EOS/p" "$root/scripts/probe/plugin_tidebar_popouts.sh" | sed '1d;$d' >"$seed/common.sh"
cat >>"$seed/common.sh" <<'EOS'
flight() { q pkg run dev.example.tidebar/flight; }
text() { seq 1 60 | sed 's/.*/&  The ferry leaves the harbour at a quarter past, wind and tide allowing./' >$run/text.txt; zenity --text-info --title="$1" --filename=$run/text.txt --width=700 --height=480 >/dev/null 2>&1 & sleep 1.5; }
wins() { q launches | grep -oE '^window [0-9]+' | cut -d' ' -f2; }
ask() { python3 -I -c 'import os, socket, sys; s = socket.socket(socket.AF_UNIX); s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock"); s.sendall((" ".join(sys.argv[1:]) + "\n").encode()); s.settimeout(0.1)
try: s.recv(4096)
except TimeoutError: pass' "$@"; }
down() { ask MINIMIZE_WINDOW $1; }
up() { click $(centre min:$1); }
snap() { touch $run/shots/shot; sleep 0.8; for f in $run/shots/*.png; do mv "$f" "$run/$1.png"; done; }  # now, not once calm
EOS

cat >"$seed/look.sh" <<'EOS'
start
text "Harbour times"; text "Second window"
w=$(wins | tail -1); s=$(q skiabar target win:$w); echo "window $w at tile $s"
shot rest; flight >/dev/null
for at in 0.02 0.09 0.16 0.23 0.32; do
    down $w; sleep $at; snap down-$at; sleep 0.5
    up $w; sleep $at; snap up-$at; sleep 0.5
done
# The pointer lies still: the bar comes to rest by itself, not stopped half way (paints=0 with something still moving).
move 640 300; stuck=0
for i in 1 2 3; do
    down $w; sleep 3.5; q pkg run dev.example.tidebar/state >/dev/null; sleep 0.7; s=$(q pkg run dev.example.tidebar/state | head -1); echo "$s"; grep -q 'paints=0 .*moving=true' <<<"$s" && stuck=$((stuck + 1))
    ask RESTORE_WINDOW $w; sleep 3; q pkg run dev.example.tidebar/state >/dev/null; sleep 0.7; s=$(q pkg run dev.example.tidebar/state | head -1); echo "$s"; grep -q 'paints=0 .*moving=true' <<<"$s" && stuck=$((stuck + 1))
done
has "its motions never stop half way" '^0$' "$stuck"
s=$(flight); has "the plugin drew them going down" 'minimize frames=[1-9][0-9]+ last=1.00' "$s"; has "and coming back" 'restore frames=[1-9][0-9]+ last=(1|0.9)' "$s"; echo "$s"
shot after
python3 - $run/rest.png $run/after.png <<'PY'
import sys
from PIL import Image, ImageChops
a, b = (Image.open(p).convert('RGB') for p in sys.argv[1:3])
box = (0, 0, a.width, a.height - 80)
d = ImageChops.difference(a.crop(box), b.crop(box)).convert('L').point(lambda v: 255 if v > 24 else 0)
n = sum(1 for v in d.getdata() if v)
print(("PASS" if n < 1500 else "FAIL"), "back as it was:", n, "pixels differ")
PY
EOS

cat >"$seed/round.sh" <<'EOS'
start
text "One"; text "Two"
set -- $(wins); a=$1; b=$2; echo "windows $a $b"
flight >/dev/null
down $b & down $a; sleep 1.2
s=$(flight); has "both went down through the plugin" 'minimize frames=[1-9]' "$s"; echo "$s"
up $b; sleep 0.1; down $b; sleep 1.2
has "turned round on the way: it is minimized" '[0-9]' "$(q skiabar target min:$b)"
up $b; sleep 1.2; has "and back again" '[0-9]' "$(q skiabar target win:$b)"
flight >/dev/null; sleep 1.5; has "at rest no flight is drawn" 'frames=0 .*frames=0 ' "$(flight)"
q capture hide $b >/dev/null; down $b; sleep 1.2
has "a window hidden from captures: the host's own flight" 'minimize frames=0 ' "$(flight)"; has "it is minimized all the same" '[0-9]' "$(q skiabar target min:$b)"
up $b; sleep 1.2; q capture show $b >/dev/null
down $b; sleep 0.15; q barstyle bottom >/dev/null; sleep 1.5
has "the bar changed on the way: nothing is left hanging" 'minimized|min' "$(q launches | grep "^window $b" ; q skiabar target min:$b && echo min)"
q barstyle ext-dev-example-tidebar-tide >/dev/null; sleep 1.5
revoke windows.animate; flight >/dev/null
up $b; sleep 1.3; s=$(flight); has "without the permission the host draws it" 'restore frames=0 ' "$s"; has "and it comes back" '[0-9]' "$(q skiabar target win:$b)"
shot end
q pkg log dev.example.tidebar | tail -5
EOS
cat >"$seed/faults.sh" <<'EOS'
start
text "One"; b=$(wins | tail -1)
back() { for i in $(seq 20); do q pkg run dev.example.tidebar/state 2>/dev/null | grep -q 'draws=true' && break; sleep 0.5; done; }
f() { q pkg run dev.example.tidebar/flight $1; }
f slow; down $b; sleep 1.3
has "slow: said in its log" 'window animation takes' "$(q pkg log dev.example.tidebar)"
has "slow: it is minimized" '[0-9]' "$(q skiabar target min:$b)"
f none; f >/dev/null; up $b; sleep 1.3; has "from then on the host's own flight" 'restore frames=0 ' "$(f)"; has "slow: it is back" '[0-9]' "$(q skiabar target win:$b)"
for how in trap hang; do
    q pkg disable dev.example.tidebar >/dev/null; sleep 0.6; q pkg enable dev.example.tidebar >/dev/null; q barstyle ext-dev-example-tidebar-tide >/dev/null; back; sleep 0.6
    f $how; down $b; sleep 1.6
    has "$how: the window is minimized" "^window $b .*ws=0 " "$(q launches | grep "^window $b")"
    has "$how: the compositor goes on" 'generation' "$(q status)"
    ask RESTORE_WINDOW $b; sleep 1.5
    has "$how: and it is back" "^window $b .*ws=[1-9]" "$(q launches | grep "^window $b")"
done
shot end
q pkg list | grep tidebar; q pkg log dev.example.tidebar | tail -4
EOS
case "${ONLY:-faults}" in *faults*) FEATURES=faults "$root/sdk/scripts/build-app.sh" "$root/packages/tidebar" "$root/build/plugin-pkg-faults" >"$seed/build.log" 2>&1 || { cat "$seed/build.log"; exit 1; } ;; esac
one() {
    local run=/tmp/msc-tidemotion-$1; rm -rf "$run"; mkdir -p "$run"
    local from=$pkgs; [ "$1" != faults ] || from=$root/build/plugin-pkg-faults
    { echo '#!/bin/bash'; echo "run=$run pkgs=$from"; cat "$seed/common.sh"; echo 'mkdir -p $run/shots'; cat "$seed/$1.sh"; echo 'echo finished; kill $(jobs -p) 2>/dev/null; "$MSC_BIN" msg quit >/dev/null'; } >"$seed/$1.run.sh"
    MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t 80 -s true -p "$plugin" -n "tidemotion-$1" -- "bash $seed/$1.run.sh >$run/answers.txt 2>&1" >"$run/run.log" 2>&1 || true
}
for r in ${ONLY:-look round faults}; do one "$r" & done
wait
rc=0
for r in ${ONLY:-look round faults}; do echo "== $r"; cat "/tmp/msc-tidemotion-$r/answers.txt"; grep -qx finished "/tmp/msc-tidemotion-$r/answers.txt" || { echo "FAIL the run was cut off (a busy machine?)"; rc=1; }; grep -q '^FAIL' "/tmp/msc-tidemotion-$r/answers.txt" && rc=1; done
exit $rc
