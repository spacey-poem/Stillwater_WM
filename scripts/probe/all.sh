#!/bin/bash
# Every probe, a few at a time, and a table of how each went. One that fails is run again by itself before it
# counts as failed (some are timed). The outputs are in build/probe/all/<name>.log.
#   [JOBS=3] [OUT=DIR] scripts/probe/all.sh [PROBE ...]      e.g. all.sh tile_lanes osd
# A probe passes when it leaves with 0 and no line of it starts with FAIL (a "[part] FAIL" too).
set -uo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
out="${OUT:-$root/build/probe/all}"; mkdir -p "$out"
jobs="${JOBS:-3}"
limit="${LIMIT:-600}"  # seconds one may take
# Not tests, or not by themselves: they need root, podman, a staged install, a token, or run the others.
skip=" all in_session build plugin_pkg scenario first_start split_session split_count plugin_watchlist web_agent_live "
# Several sessions of their own at once: one after another, at the end.
alone=" display palette_controls scroll_capture scroll_capture_ui plugin_maclike_menus app_menu plugin_tidebar_desk
 plugin_tidebar_motion plugin_tidebar_place plugin_tidebar_popouts plugin_tidebar_pour split_drawing "
# Those that start a session for each of their parts: by themselves, a few parts at a time ("name:parts" is one entry).
declare -A parts=(
    [lock_screen]="look backlit power|switch two faults|settings superl corner"
    [plugin_maclike]="look act cover host|float summon carry settings|media dock hide|flight redraw"
    [plugin_maclike_popouts]="control panels launcher|menus notes motion"
    [video_player]="window full|small life mpris"
    [split]="crash hang reload lock|bar plugbar barpart|drag float swipe flight|values bytes flood|big")

many=(); single=()
if [ $# -gt 0 ]; then names=("$@"); else names=($(cd "$root/scripts/probe" && ls *.sh | sed 's/\.sh$//')); fi
for n in "${names[@]}"; do
    [ $# -eq 0 ] && [[ $skip == *" $n "* ]] && continue
    if [ -n "${parts[$n]:-}" ]; then
        IFS='|' read -ra some <<<"${parts[$n]}"; for p in "${some[@]}"; do single+=("$n:$p"); done
    elif [[ $n == *:* || " ${alone//$'\n'/ } " == *" $n "* ]]; then single+=("$n")
    else many+=("$n"); fi
done

failed() { [ "$(cat "$out/$1.rc")" != 0 ] || grep -qE '^(\[[^]]*\] *)?FAIL' "$out/$1.log"; }
one() {
    # A session takes half a GB and more: not into a full machine.
    for _ in $(seq 60); do [ "$(awk '/MemAvailable/ {print int($2 / 1024)}' /proc/meminfo)" -gt 4500 ] && break; sleep 2; done
    local t=$SECONDS
    [[ $1 != *:* ]] || local -x ONLY="${1#*:}"
    timeout "$limit" bash "$root/scripts/probe/${1%%:*}.sh" >"$out/$1.log" 2>&1 </dev/null
    echo $? >"$out/$1.rc"; echo $((SECONDS - t)) >"$out/$1.secs"
}
say() {
    printf '%-6s %-28s %4ss  %s passed' "$2" "$1" "$(cat "$out/$1.secs")" "$(grep -cE '^(\[[^]]*\] *)?PASS' "$out/$1.log")"
    [ "$2" = ok ] || printf ', rc %s: %s' "$(cat "$out/$1.rc")" "$(grep -E '^(\[[^]]*\] *)?FAIL' "$out/$1.log" | head -2 | cut -c1-140 | tr '\n' '|')"
    echo
}
t0=$SECONDS
running=0
for n in ${many[@]+"${many[@]}"}; do
    if [ "$running" -ge "$jobs" ]; then wait -n; running=$((running - 1)); fi
    { one "$n"; failed "$n" || say "$n" ok; } &
    running=$((running + 1))
done
wait
for n in ${single[@]+"${single[@]}"}; do one "$n"; failed "$n" || say "$n" ok; done
bad=0
for n in ${many[@]+"${many[@]}"} ${single[@]+"${single[@]}"}; do
    failed "$n" || continue
    cp "$out/$n.log" "$out/$n.first.log"
    one "$n"
    if failed "$n"; then say "$n" FAILED; bad=$((bad + 1)); else say "$n" "2nd"; fi
done
echo "$((${#many[@]} + ${#single[@]})) probes, $bad failed, $((SECONDS - t0)) s"
[ "$bad" = 0 ]
