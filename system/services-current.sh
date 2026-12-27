#!/usr/bin/env bash
# Brings this machine's root services up to what is in this checkout; ./install.sh runs it every time, so that the programs
# it installs and the services they talk to are always of the same version.
#   system/services-current.sh [PREFIX] [--list]      --list: only says which ones it would install
# Always: userswitch, storage and net (the session, the lock and every app need them); netmon where libbpf is. Any other only if
# it is installed here already. Staged as you, compared file by file; root only for one that changed.
set -euo pipefail
here=$(dirname "$(readlink -f "$0")")
prefix=/usr/local list=""
for a; do if [[ $a == --list ]]; then list=1; else prefix=$a; fi; done
manifests=$prefix/share/stillwater-core/manifest.d
stage=$(mktemp -d); trap 'rm -rf "$stage"' EXIT

wanted=(userswitch storage net)
if pkg-config --exists libbpf 2>/dev/null; then wanted+=(netmon); fi
for m in "$manifests"/system-*; do
    s=${m##*/system-}
    [[ -f $m && $s != setup && -x $here/$s/install.sh && " ${wanted[*]} " != *" $s "* ]] && wanted+=("$s")
done

changed() {  # SERVICE: a file of it isn't here, or differs
    local f
    cmp -s "$stage/$1$manifests/system-$1" "$manifests/system-$1" || return 0
    while IFS= read -r f; do
        cmp -s "$stage/$1$f" "$f" && continue
        # One nobody else may read can't be compared from here: its size has to do.
        [[ -e $f && ! -r $f && $(stat -c %s "$f") == "$(stat -c %s "$stage/$1$f")" ]] && continue
        return 0
    done <"$manifests/system-$1"
    # Storage that no sign-in opens is no use to any app (`pam off` says "as chosen": left alone).
    [[ $1 == storage ]] && case $("$prefix/libexec/stillwater/stillwater-system-setup" pam status) in
        "off (debian)" | "off (authselect)") return 0 ;;
    esac
    return 1
}

failed=()
for s in "${wanted[@]}"; do
    if ! DESTDIR=$stage/$s PREFIX=$prefix "$here/$s/install.sh" >"$stage/$s.log" 2>&1; then
        tail -n 15 "$stage/$s.log" >&2; failed+=("$s"); continue
    fi
    changed "$s" || continue
    if [[ -n $list ]]; then echo "$s"; continue; fi
    echo "==> Root service: $s"
    PREFIX=$prefix "$here/$s/install.sh" || failed+=("$s")
done
# The setup command is every service's, and none's: a change of it alone turns nothing on again.
s=$stage/${wanted[0]}
if [[ -z $list && -f $s$manifests/system-setup ]]; then
    for f in $(<"$s$manifests/system-setup") "$manifests/system-setup"; do
        cmp -s "$s$f" "$f" || sudo install -D -m "$(stat -c %a "$s$f")" "$s$f" "$f" || failed+=(setup)
    done
fi
((${#failed[@]} == 0)) || { echo "not up to date: ${failed[*]} (above)" >&2; exit 1; }
