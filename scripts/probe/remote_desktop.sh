#!/usr/bin/env bash
# Remote control by apps, headless: the RemoteDesktop portal end to end. The machine's own
# xdg-desktop-portal runs on the run's private bus with our backend (tools/remote-desktop);
# remote_desktop.py is the app. With xdg-desktop-portal-wlr and PipeWire there, the screen too.
#   a  the portal offers a keyboard and a pointer
#   b  Start shows the card (card.png); no input before the answer; Enter denies
#   c  allowed: motion, clicks, keys, keysyms (Shift added), the wheel and scrolls reach a window
#   d  a session can't answer a card, with the pointer on Allow or with keys
#   e  its held keys are let go when it ends
#   f  a keyboard-only session has no pointer; Stop sharing ends it
#   g  another program can't ask over myshell-wm.sock or the backend's own interface
#   h  a withdrawn request takes its card along
#   i  with the screen: the share picker, the card, streams, absolute motion
#   j  a plugin reload ends the session and lets its keys go
# Answers in /tmp/msc-remote-desktop/answers.txt (PASS/FAIL).
#   scripts/probe/remote_desktop.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
backend="$root/build/tools/remote-desktop/stillwater-remote-desktop"
picker="$root/build/tools/cast-picker/stillwater-cast-picker"
app="$root/build/probe/key_probe"
for b in "$backend" "$picker" "$app"; do [ -x "$b" ] || { echo "no $b (scripts/probe/build.sh, cmake --build build)" >&2; exit 1; }; done
first() { for p in "$@"; do [ -x "$p" ] && { echo "$p"; return; }; done; }
portal="$(first /usr/libexec/xdg-desktop-portal /usr/lib/xdg-desktop-portal)"
xdpw="$(first /usr/libexec/xdg-desktop-portal-wlr /usr/lib/xdg-desktop-portal-wlr)"
[ -n "$portal" ] || { echo "no xdg-desktop-portal here" >&2; exit 1; }
cast=0
[ -n "$xdpw" ] && command -v pipewire >/dev/null && command -v wireplumber >/dev/null && cast=1

run=/tmp/msc-remote-desktop
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/portals"
cp "$root/tools/remote-desktop/data/stillwater.portal" "$seed/portals/"
[ "$cast" = 1 ] && cp /usr/share/xdg-desktop-portal/portals/wlr.portal "$seed/portals/"
grep -E '^\[|RemoteDesktop|ScreenCast' "$root/tools/files-neo/data/myshellcore-portals.conf" >"$seed/portals/myshellcore-portals.conf"  # XDG_DESKTOP_PORTAL_DIR: read from there alone
sed "s#@BINDIR@/stillwater-cast-picker#$picker#" "$root/data/xdpw.conf" >"$seed/xdpw.conf"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
mkdir -p $run/shots
sleep 10
PROBE_POINTER=1 "$app" 200 >$run/app.log 2>&1 &
if [ $cast = 1 ]; then
    pipewire >$run/pipewire.log 2>&1 &
    sleep 1
    wireplumber >$run/wireplumber.log 2>&1 &
    sleep 1
    "$xdpw" -l DEBUG -c $run/config/xdpw.conf >$run/xdpw.log 2>&1 &
fi
"$backend" >$run/backend.log 2>&1 &
sleep 1
XDG_DESKTOP_PORTAL_DIR=$run/config/portals "$portal" -v >$run/portal.log 2>&1 &
sleep 3
CAST=$cast python3 -u "$root/scripts/probe/remote_desktop.py" $run "\$MSC_BIN" >$run/answers.txt 2>&1
EOS

MYSHELL_REMOTE_DESKTOP_EXE="$backend" MYSHELL_CORE_HEADLESS_SHOTS=$run/shots ALLOW_X="${ALLOW_X:-0.5}" DENY_X="${DENY_X:-0.8}" \
    "$root/scripts/headless-shell.sh" -t "${SECONDS_RUN:-110}" -s true -p "$plugin" -n remote-desktop -C "$seed" -- "bash $run/config/drive.sh" || true
echo "answers: $run/answers.txt"
grep -E "^(PASS|FAIL)|Error" "$run/answers.txt" 2>/dev/null || true
