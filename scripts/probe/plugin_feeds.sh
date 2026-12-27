#!/usr/bin/env bash
# Feeds, headless (docs/plugins.md "Feeds"): Tidegauge (sdk/examples/bar-feed, connected) publishes a
# made-up weather; Driftdock (sdk/examples/layout-bar, confined, feeds.read) reads it. Checks the
# snapshot and its source, the change notice, a bad snapshot dropped, unknown fields left out, an unlisted
# kind dropped, that the publisher can't read, withdrawal, turning the publisher off, and feeds.read taken
# back. Prints ok/FAIL lines; about 45 s.
#   scripts/probe/plugin_feeds.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
dock="$root/build/plugin-pkg/dev.example.driftdock"
gauge="$root/build/plugin-pkg/dev.example.tidegauge"
for d in "$dock" "$gauge"; do
    [ -f "$d/shell.wasm" ] || { echo "no $d (sdk/examples/{layout-bar,bar-feed}/build.sh build/plugin-pkg)" >&2; exit 1; }
done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
out=/tmp/msc-feeds
rm -rf "$out"
mkdir -p "$out"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
q() { "\$MSC_BIN" msg plugin "\$@"; }
check() { if grep -q -- "\$2" <<<"\$3"; then echo "ok   \$1"; else echo "FAIL \$1: \$3"; fi; }
r=dev.example.driftdock p=dev.example.tidegauge
feeds() { sleep 0.5; q pkg run \$r/feeds; }
count() { grep -o 'changes=[0-9]*' <<<"\$1" | cut -d= -f2; }
plugins="\${XDG_DATA_HOME:-\$HOME/.local/share}/stillwater/plugins"
mkdir -p "\$plugins"; cp -r "$dock" "$gauge" "\$plugins/"
for i in \$(seq 40); do q pkg list 2>/dev/null | grep -q \$p && break; sleep 0.5; done
{
q pkg enable \$r >/dev/null
check "nothing published yet" "feeds=0" "\$(feeds)"
q pkg enable \$p >/dev/null
a=\$(feeds)
check "the weather, with who published it" "feeds=1 weather\[\$p|Tidegauge\]condition=partly-cloudy,temperature=14.5,place=Harbour,night=false" "\$a"
check "the reader was told" "changes=[1-9]" "\$a"
check "the publisher reads nothing" "sees 0 feeds" "\$(q pkg run \$p/weather good)"
b=\$(feeds)
check "a new snapshot replaces it" "temperature=15,place" "\$b"
check "told once more" "changes=\$((\$(count "\$a") + 1)) " "\$b"
q pkg run \$p/weather good >/dev/null
check "the same again: not told" "changes=\$(count "\$b") " "\$(feeds)"
q pkg run \$p/weather bad >/dev/null
check "a bad condition: the last good one stays" "changes=\$(count "\$b") .*condition=partly-cloudy,temperature=15," "\$(feeds)"
q pkg run \$p/weather extra >/dev/null
c=\$(feeds)
check "an unknown field is left out" "night=false\$" "\$c"
q pkg run \$p/weather undeclared >/dev/null
check "a kind it doesn't list: dropped" "feeds=1 " "\$(feeds)"
l=\$(q pkg log \$p)
check "log: the bad snapshot" "dropped: weather needs a valid 'condition'" "\$l"
check "log: the field left out" "left out: tracking" "\$l"
check "log: the kind not listed" "feed 'tides': dropped" "\$l"
q pkg run \$r/exits >/dev/null
check "the confined reader publishes nothing" "feeds=1 weather\[\$p" "\$(feeds)"
q pkg run \$p/weather withdraw >/dev/null
check "withdrawn" "feeds=0" "\$(feeds)"
q pkg run \$p/weather >/dev/null
check "back" "feeds=1" "\$(feeds)"
q pkg disable \$p >/dev/null
check "the publisher off: gone" "feeds=0" "\$(feeds)"
q pkg enable \$p >/dev/null
check "on again: back" "feeds=1" "\$(feeds)"
list="\${XDG_CONFIG_HOME:-\$HOME/.config}/stillwater/plugins.json"
sed -i 's/"desktop.read", "feeds.read"/"desktop.read"/' "\$list"; sleep 3
check "feeds.read taken back: still confined" "\$r.*(confined)" "\$(q pkg list)"
check "feeds.read taken back: none" "feeds=0" "\$(feeds)"
echo done
} >$out/answers.txt 2>&1
EOS
"$root/scripts/headless-shell.sh" -t 45 -s true -p "$plugin" -n feeds -C "$seed" -- "bash $seed/drive.sh" >"$out/run.log" 2>&1 || true
cat "$out/answers.txt"
! grep -q FAIL "$out/answers.txt" && grep -q '^done' "$out/answers.txt"
