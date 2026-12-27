#!/bin/bash
# The key rules (the core's key_rules.rs, the plugin's policy/key_rules.cpp): the interface says ahead which
# keys it may want, and the core waits for it about no key. Three sessions at once:
#   check   every key is asked about (STILLWATER_KEY_CHECK): none is taken that no rule names, in any of the
#           states that change the rules
#   late    each answer comes 200 ms late (STILLWATER_KEY_LATE): what is typed right after a shortcut goes
#           where the shortcut led, in order; keys no rule names don't wait
#   plain   the same typing with answers at once
#   scripts/probe/key_rules.sh [PLUGIN.so]        PASS/FAIL lines; /tmp/msc-keys-{check,late,plain}/extra.log
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ] && [ -z "${KEYS_MODE:-}" ]; then
    [ -x "$here/build/probe/key_probe" ] || { echo "no build/probe/key_probe (scripts/probe/build.sh)" >&2; exit 1; }
    t="$(mktemp -d)"; trap 'rm -rf "$t"' EXIT
    KEYS_MODE=check STILLWATER_KEY_CHECK=1 "$0" "$@" >"$t/check" & a=$!
    KEYS_MODE=late STILLWATER_KEY_LATE=200 "$0" "$@" >"$t/late" & b=$!
    KEYS_MODE=plain "$0" "$@" >"$t/plain" & c=$!
    rc=0; wait $a || rc=1; wait $b || rc=1; wait $c || rc=1
    for m in check late plain; do sed -E "s/^/[$m] /" "$t/$m"; done
    exit $rc
fi
. "$here/scripts/probe/in_session.sh" "keys-$KEYS_MODE" 60 true "$@"
log="$XDG_RUNTIME_DIR/client.log"
k() { "$core" msg realkey "$@" >/dev/null; }
combo() { local c=$1; shift; for m in "$@"; do k "$m" press; done; k "$c"; for m in "$@"; do k "$m" release; done; }
downs() { sed -n 's/^key \([0-9]*\) down.*/\1/p' "$log" | tail -n +$((${1:-0} + 1)) | xargs; }
count() { grep -c '^key [0-9]* down' "$log"; }
Super=125 Ctrl=29 Alt=56 Shift=42 Esc=1
mkdir -p "$XDG_CONFIG_HOME/myshell" "$XDG_CONFIG_HOME/stillwater"
for d in myshell stillwater; do echo "super+ctrl 0x70 launcher" >"$XDG_CONFIG_HOME/$d/shortcuts.conf"; done  # Super+Ctrl+P
python3 "$here/scripts/probe/sock.py" 0.4 RELOAD_SHORTCUTS
"$here/build/probe/key_probe" 90 >"$log" 2>&1 &
sleep 2
k 30; sleep 0.6; has "a client has the keyboard" '^30$' "$(downs)"

if [ "$KEYS_MODE" = check ]; then
    keys() { "$core" msg plugin keys; }
    state() { echo "== $1: $(keys)"; }
    "$here/build/probe/key_probe" 90 >"$log.2" 2>&1 & sleep 1  # two windows for Alt+Tab
    # Keys that end no session: letters, digits, arrows, Enter, Tab, Backspace, Print's left out (it takes a picture).
    sweep() { for c in 16 30 2 3 12 41 14 15 28 57 103 105 106 108 113 114 115 163 $Esc; do k $c; done; }
    state nothing; sweep
    state "with Super"; for c in 2 3 12 41 15 15 103 105 106 108; do combo $c $Super; done
    state "with Alt"; for c in 15 2 1 105; do combo $c $Alt; done
    k $Alt press; k 15; has "Alt+Tab is on" every "$(keys)"; k 106; k 30; k 15; k $Esc; k $Alt release; sleep 0.3
    state "with Super+Ctrl+Alt"; for c in 105 106 38 2 30; do combo $c $Super $Ctrl $Alt; done
    "$core" msg output create 1280x800 1 second >/dev/null; sleep 1
    state "two monitors"; for c in 105 106 38 35; do combo $c $Super $Ctrl $Alt; combo $c $Super $Ctrl $Alt $Shift; done
    "$core" msg output remove second >/dev/null; sleep 1
    "$core" msg plugin overview open >/dev/null; sleep 0.6; state overview; has "the overview is" overview "$(keys)"; for c in 105 106 103 108 30 28; do k $c; done; sleep 0.6
    "$core" msg plugin overview open >/dev/null; sleep 0.6; k $Esc; sleep 0.5
    combo 25 $Super $Ctrl; sleep 0.6; state palette; has "the palette is open" every "$(keys)"; now | head -2; sweep; sleep 0.4; k $Esc; k $Esc; k $Esc
    combo 15 $Super; sleep 0.8; state "start panel"; has "the launcher is open" every "$(keys)"; sweep; sleep 0.4; k $Esc; k $Esc
    # The bar's popouts, by a click on their buttons.
    for p in "control:square:every|escape" "clock:clock:every|escape"; do
        name=${p%%:*} want=${p##*:} target=${p#*:}; target=${target%:*}
        at=$("$core" msg plugin skiabar target "$target" | grep -oE -- '-?[0-9.]+' | head -4 | xargs)
        set -- $at; [ $# = 4 ] || { echo "FAIL no button $target: $at"; continue; }
        x=$(awk "BEGIN {print int($1 + $3 / 2)}") y=$(awk "BEGIN {print int($2 + $4 / 2)}")
        for how in "" press release; do "$core" msg pointer $x $y $how >/dev/null; sleep 0.15; done; sleep 0.8
        has "$name is open" "$want" "$(keys)"; state "$name"; k 105; k 30; k $Esc; sleep 0.5; k $Esc; sleep 0.4
        hasnt "  and Escape closed it" "$want" "$(keys)"
    done
    for p in "notify toggle" "skiabar widgets"; do
        "$core" msg plugin $p >/dev/null; sleep 0.8; has "$p opened it" "every|escape" "$(keys)"; state "$p"; k 105; k 30; k $Esc; sleep 0.5; k $Esc; sleep 0.4
        hasnt "  and Escape closed it" "every|escape" "$(keys)"
    done
    combo 99 $Shift; sleep 0.8; state "screenshot menu"; has "the screenshot menu is open" escape "$(keys)"; k 30; k $Esc; sleep 0.3
    combo 16 $Super; sleep 0.5; state "after Super+Q"; sweep
    combo 38 $Super; sleep 0.5; state "after Super+L"; sweep
    sleep 0.5
    n=$(grep -c 'key rules: taken, and no rule names it' "$XDG_RUNTIME_DIR/core.log")
    grep 'key rules:' "$XDG_RUNTIME_DIR/core.log" | sort | uniq -c | head
    has "no key taken that no rule names" '^0$' "$n"
    echo finished; exit
fi

# Typed straight after the launcher's shortcut: the palette's, all of it, in order; the window gets nothing.
n=$(count)
combo 25 $Super $Ctrl; for c in 31 18 20 20; do k $c; done  # s e t t
sleep 2.2
has "typed after the shortcut: in the palette" '^box "sett"' "$(now)"
has "  the window got none of it" '^(125|29| )*$' "$(downs "$n")"
n=$(count)
k $Esc; k $Esc; k 30; k 48; k 46; sleep 2.4  # it closes, then a b c
hasnt "Escape closed it" 'box "sett"' "$(now)"
has "  what came after is the window's, in order" '30 48 46$' "$(downs "$n")"
# A key the interface takes (volume) among typed ones: they keep their order round it.
n=$(count)
k 30; k 115; k 48; k 115; k 46; sleep 1.6
has "round volume keys: in order, without them" '^30 48 46$' "$(downs "$n")"
ups=$(grep -c '^key [0-9]* up' "$log")
has "every key down went up again" "^$(count)\$" "$ups"
# Keys no rule names don't wait for anybody.
n=$(count); k 30; sleep 0.08
has "a plain key is there at once" '^30$' "$(downs "$n")"
# One behind a key that was asked about does, in the late session: or nothing here was tested.
n=$(count); k 115; k 30; sleep 0.08; d="$(downs "$n")"; sleep 0.6
if [ "$KEYS_MODE" = late ]; then has "behind an asked one: later" '^$' "$d"; else has "behind an asked one: at once too" '^30$' "$d"; fi
has "  and it comes" '^30$' "$(downs "$n")"
# A shortcut that only answers no (Super+Tab over nothing is the launcher's; Alt+Tab with one window): keys after it still come.
n=$(count); combo 15 $Alt; sleep 1; k $Esc; sleep 0.6; k 30; sleep 0.6
has "after Alt+Tab" '30$' "$(downs "$n")"
hasnt "no key was dropped" 'no answer about a key' "$(grep 'key rules' "$XDG_RUNTIME_DIR/core.log")"
echo finished
