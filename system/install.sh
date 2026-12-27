#!/usr/bin/bash
# The machine's root services. Each folder's install.sh alone works too.
#   userswitch    sign-in, sessions, the greeter's power menu (myshell-userswitchd)
#   storage       the apps' encrypted storage (stillwater-storaged), unlocked at sign-in
#   wasm-compiler apps' WebAssembly compiled ahead of time, by an account of its own
#   netmon        per-app network counters (eBPF)
#   scaphandre    per-app energy (if scaphandre is installed)
#   ddc           external monitors' brightness over DDC/CI (i2c-dev, a uaccess udev rule)
#   display       Stillwater's own login screen, installed and left off (stillwater-system-setup display try)
#   input         /dev/uhid for root only (made-up keyboards); keyboards on|off: stillwater-system-setup
# This machine's own, not part of a release:
#   charge-limit  a Chromebook EC's battery charge limit (skipped without ectool)
#   fan           a Chromebook EC's fan curve (Settings > Cooling; skipped without ectool)
#   memory        zram, MGLRU, uresourced
#   tuned         the power profiles and the AC refresh-rate rule
#
#   system/install.sh                      all of them, turned on (stillwater-system-setup)
#   system/install.sh userswitch storage   only the ones named
#   DESTDIR=DIR system/install.sh          stage into DIR, nothing turned on: by default the nine
#                                          a release carries (userswitch storage net wasm-compiler netmon
#                                          scaphandre ddc display input)
#   PREFIX=/usr ...                        another prefix (default /usr/local)
#
# Builds the C++ daemons first (build/system), as you; then asks for root.
# Afterwards: stillwater-system-setup --help (turn on, remove, PAM).
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
. "$here/lib.sh"
portable=(userswitch storage net wasm-compiler netmon scaphandre ddc display input)
extras=(charge-limit fan memory tuned)
want=("$@")
if [[ $# -eq 0 ]]; then
    if sw_live; then want=("${portable[@]}" "${extras[@]}"); else want=("${portable[@]}"); fi
fi
for s in "${want[@]}"; do
    [[ -x "$here/$s/install.sh" ]] || { echo "no such service: $s" >&2; exit 1; }
done
if [[ $EUID -ne 0 || -n $DESTDIR ]]; then
    cmake -S "$here" -B "$SYSTEM_BUILD" -DSTILLWATER_PREFIX="$PREFIX" >/dev/null
    cmake --build "$SYSTEM_BUILD"
fi
sw_root "$@"
for s in "${want[@]}"; do
    # userswitch takes its own arguments only when run alone; here it keeps the config.
    "$here/$s/install.sh"
done
