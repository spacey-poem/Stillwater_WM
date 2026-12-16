#!/usr/bin/env bash
# Watchlist (~/Workspace/Stillwater/watchlist-app, dev.stillwater.watchlist), headless: the content
# controls (sdk/wit/ui.wit "Content controls", libs/ui/ui/kit/media.*) on real TMDB data.
#   Installed from its image, the token seeded into its settings, then: Home (the hero banner,
#   shelves, a tile hovered with its menu button), a shelf paged with its arrow, a tile's menu, a
#   movie's page (backdrop, poster, ratings, status pills), a show's page (seasons as disclosure
#   cards, episode rows), the show marked watching, the Library with badges and progress, a search,
#   Settings, and the no-token page state.
# The token comes from the environment and only goes into the run's throwaway config:
#   TMDB_TOKEN=... scripts/probe/plugin_watchlist.sh [PLUGIN.so] [Watchlist.swapp]
# Without TMDB_TOKEN only the no-token page and Settings are shot. Screenshots and answers in
# /tmp/msc-plugin-watchlist/.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
image="${2:-$root/../watchlist-app/out/Watchlist.swapp}"
app="$root/build/tools/app-host/stillwater-app"
for f in "$app" "$image" "$plugin"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg/stillwater/plugins"
if [ -n "${TMDB_TOKEN:-}" ]; then
    python3 -c 'import json,os,sys; json.dump({"tmdb_token": os.environ["TMDB_TOKEN"], "region": "US"}, open(sys.argv[1], "w"))' \
        "$seed/cfg/stillwater/plugins/dev.stillwater.watchlist.json"
fi
token=$([ -n "${TMDB_TOKEN:-}" ] && echo yes || echo no)

mkdir -p "$seed/bin" && ln -s "$app" "$seed/bin/stillwater-app"
cat >"$seed/drive.sh" <<EOS
set -u
export PATH="$seed/bin:\$PATH"
run=/tmp/msc-plugin-watchlist
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5 >/dev/null; sleep 0.1; m pointer 6 6 >/dev/null; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
move() { m pointer \$1 \$2 >/dev/null; sleep 0.1; m pointer \$((\$1 + 1)) \$2 >/dev/null; sleep 0.6; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 1; }
key() { m testkey \$1 >/dev/null; sleep 0.4; }
win() { m plugin windows | python3 -c 'import json,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(sys.argv[1]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])' "\$1"; }
cfg="\${XDG_CONFIG_HOME:-\$HOME/.config}"
mkdir -p "\$HOME/Downloads"
cp "$image" "\$HOME/Downloads/Watchlist.swapp"
echo '{"enabled": {}}' >"\$cfg/stillwater/plugins.json"
export STILLWATER_STORAGE_DIR="\$HOME/.app-storage-dev"
sleep 12
: >\$run/app.log
{
echo "--- the installer"
"$app" --install "\$HOME/Downloads/Watchlist.swapp" --move >>\$run/app.log 2>&1 &
sleep 4
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
echo "installer window: \$ix \$iy \$iw \$ih"
[ "\$ix" != none ] && click \$((ix + iw - 60)) \$((iy + ih - 38))   # Install
sleep 2
read -r ix iy iw ih < <(win myshell-dialog:stillwater-installer)
[ "\$ix" != none ] && key 1
python3 -c 'import json,sys; print("turned on:", json.load(open(sys.argv[1]))["enabled"].get("dev.stillwater.watchlist"))' "\$cfg/stillwater/plugins.json"
echo "--- start it (token: $token)"
stillwater-app dev.stillwater.watchlist watchlist >>\$run/app.log 2>&1 &
sleep 10
read -r wx wy ww wh < <(win sw.dev.stillwater.watchlist)
echo "window: \$wx \$wy \$ww \$wh"
[ "\$wx" = none ] && { echo "no window"; tail -20 \$run/app.log; exit 0; }
} >>\$run/answers.txt 2>&1
# The window is 1216 x 790: places below are offsets in it. The content starts right of the
# 220 px side pane, under the 52 px header.
cx=\$((wx + 220)); cy=\$((wy + 52))
at() { echo \$((wx + \$1)) \$((wy + \$2)); }
# A click on the scroll bar's track (the content's right edge) jumps there: track PERCENT.
track() { click \$((wx + ww - 6)) \$((cy + 4 + (wh - 64) * \$1 / 100)); }
nudge
shot 01-home
if [ "$token" = no ]; then
    click \$((cx + (ww - 220) / 2)) \$((wy + 495))   # "Open settings"
    shot 02-settings
    exit 0
fi
# The first tile under the hero: hovered, its cell lights and its menu button shows.
move \$(at 323 610)
shot 02-tile-hover
click \$(at 376 520)                         # its menu button
shot 03-tile-menu
key 1
track 45
shot 04-home-scrolled
track 0
echo "--- a movie: Fight Club, marked watched" >>\$run/answers.txt
stillwater-app dev.stillwater.watchlist watchlist --open movie:550 >>\$run/app.log 2>&1
sleep 6
click \$(at 813 384)                         # Watched
shot 05-movie-watched
track 70
shot 06-movie-cast
echo "--- a show: Breaking Bad, marked watching (its season opens)" >>\$run/answers.txt
stillwater-app dev.stillwater.watchlist watchlist --open tv:1396 >>\$run/app.log 2>&1
sleep 6
click \$(at 679 384)                         # Watching
sleep 3
shot 07-show-watching
track 22
sleep 2
shot 08-show-episodes
echo "--- a search typed in the header" >>\$run/answers.txt
click \$(at 715 26)
for k in 32 22 49 18; do key \$k; done; key 28   # d u n e, Enter
sleep 4
shot 09-search
stillwater-app dev.stillwater.watchlist watchlist --page library >>\$run/app.log 2>&1
sleep 3
shot 10-library
stillwater-app dev.stillwater.watchlist watchlist --page home >>\$run/app.log 2>&1
sleep 3
shot 11-home-continue
stillwater-app dev.stillwater.watchlist watchlist --page settings >>\$run/app.log 2>&1
sleep 2
shot 12-settings
{
echo "--- app log (warnings)"
grep -a -i -E "warn|error|panic|trap" \$run/app.log | grep -v "took [0-9]* ms" | tail -15
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-plugin-watchlist
STILLWATER_APP_BIN="$app" MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-plugin-watchlist/shots \
    "$root/scripts/headless-shell.sh" -t 150 -s true -p "$plugin" -n plugin-watchlist -C "$seed/cfg" -- "mkdir -p /tmp/msc-plugin-watchlist/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-plugin-watchlist/answers.txt"
