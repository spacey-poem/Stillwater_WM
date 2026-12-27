# Sourced first by a probe that drives a session from inside it: started by hand, it runs itself in a
# headless one and prints that run's PASS/FAIL lines (the rest of what it said is in /tmp/msc-NAME/extra.log,
# its pictures beside it).
#   . "$here/scripts/probe/in_session.sh" NAME SECONDS SHELL "$@"      $1 of the probe: PLUGIN.so
if [ -z "${MSC_BIN:-}" ]; then
    name=$1 secs=$2 shell=$3; shift 3
    plugin="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
    "$here/scripts/headless-shell.sh" -s "$shell" -n "$name" -t "$secs" -p "$plugin" -- "$(realpath "$0")" >/dev/null 2>&1
    out="/tmp/msc-$name/extra.log"
    grep -E '^(PASS|FAIL)' "$out"
    grep -qx finished "$out" || { echo "FAIL the run was cut off: $out"; exit 1; }
    ! grep -q '^FAIL' "$out"; exit
fi
core="$MSC_BIN"
# has WHAT PATTERN TEXT
has() { if grep -qE -- "$2" <<<"$3"; then echo "PASS $1"; else echo "FAIL $1: no '$2' in: $(head -c 400 <<<"$3" | tr '\n' '|')"; fi; }
hasnt() { if grep -qE -- "$2" <<<"$3"; then echo "FAIL $1: '$2' in: $(head -c 400 <<<"$3" | tr '\n' '|')"; else echo "PASS $1"; fi; }
now() { "$core" msg plugin palette status; }  # what the palette shows
