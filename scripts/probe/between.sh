#!/usr/bin/env bash
# The go-between in ordinary use (crates/between), headless: copying and pasting through it both ways, a long text, the primary
# selection; what it doesn't offer a program; a program that isn't there; nothing of it left after its program. What it is for, a new
# core, is core_again.py's (BETWEEN=1) and display.sh's (ONLY=again).   scripts/probe/between.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
[ -n "${MSC_BIN:-}" ] || "$here/scripts/probe/build.sh" >/dev/null
. "$here/scripts/probe/in_session.sh" between 45 true "$@"
B="$here/target/release/stillwater-between"
is() { [ "$2" = "$3" ] && echo "PASS $1" || echo "FAIL $1: '$2', not '$3'"; }
"$B" wl-copy "from behind"; sleep 0.5
is "copied behind it, pasted outside" "$(timeout 5 wl-paste -n)" "from behind"
wl-copy "from outside"; sleep 0.5
is "copied outside, pasted behind it" "$(timeout 5 "$B" wl-paste -n)" "from outside"
"$B" wl-copy --primary prim; sleep 0.5
is "the primary selection" "$(timeout 5 wl-paste -n --primary)" prim
head -c 3000000 /dev/zero | tr '\0' a | "$B" wl-copy; sleep 0.8
is "three megabytes, both behind it" "$(timeout 8 "$B" wl-paste -n | wc -c)" 3000000
wl-copy x; wl-copy --primary x; sleep 0.3  # (those behind it are done with)
# An app that runs wl-copy, with no terminal (Files, Settings): the clipboard, and no window of its own for it.
setsid -w "$B" sh -c 'printf %s "by an app" | wl-copy; sleep 1.5' </dev/null
is "copied by an app behind it, with no terminal" "$(timeout 5 wl-paste -n)" "by an app"
is "and pasted by one" "$(timeout 5 setsid -w "$B" sh -c 'wl-paste -n; exit' </dev/null)" "by an app"
wl-copy x
seen="$(WAYLAND_DEBUG=1 timeout 5 "$B" "$here/build/probe/key_probe" 1 2>&1 | grep -oE 'global\([0-9]+, "[a-z0-9_]+"' | cut -d'"' -f2)"
has "windows and input are offered" '^xdg_wm_base$' "$seen"
hasnt "nothing privileged" 'zwlr_|zmyshell|data_control|image_copy|session_lock|virtual_keyboard|input_method' "$seen"
# What a terminal behind it is for: tools that work on the clipboard with no window of theirs. (script gives them a terminal.)
tty_() { timeout 8 "$B" script -qec "$1" /dev/null </dev/null | tr -d '\r'; }
globals() { WAYLAND_DEBUG=1 tty_ "$1 2>&1" | sed 's/\x1b\[[0-9;]*m//g' | grep -oE 'global\([0-9]+, "[a-z0-9_]+"' | cut -d'"' -f2; }
seen="$(globals "timeout 5 $here/build/probe/key_probe 1")"
has "a tool typed into a terminal has the clipboard" '^(zwlr|ext)_data_control_manager_v1$' "$seen"
hasnt "nothing more" 'zmyshell|image_copy|screencopy|session_lock|virtual_keyboard|input_method' "$seen"
if command -v bwrap >/dev/null; then
    seen="$(globals "bwrap --dev-bind / / timeout 5 $here/build/probe/key_probe 1")"
    has "one in a sandbox can ask for its own socket" '^wp_security_context_manager_v1$' "$seen"
    hasnt "and has nothing of a tool's" 'data_control|layer_shell' "$seen"
fi
tty_ "wl-copy 'from a terminal'"; sleep 0.5
is "copied in a terminal behind it" "$(timeout 5 wl-paste -n)" "from a terminal"
is "and pasted there" "$(tty_ 'timeout 5 wl-paste -n')" "from a terminal"
wl-copy x  # (the one from the terminal is done with)
"$B" /nonexistent/program 2>/dev/null; is "a program that isn't there" $? 127
"$B" sh -c 'exit 3'; is "its exit code is the program's" $? 3
sleep 7; is "nothing of it is left" "$(find "$XDG_RUNTIME_DIR" -maxdepth 1 -name 'wayland-between-*' | wc -l)" 0
echo finished
