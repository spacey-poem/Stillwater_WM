# system/lib.sh: sourced by every system/*/install.sh. Each script builds what it needs (as you,
# before sudo), puts its files in place with sw_put/sw_subst, and ends with sw_done, which writes
# its manifest and, on this machine, has stillwater-system-setup turn it on.
#
#   PREFIX=/usr/local (default)   where the files go (units etc.: see setup.sh's sw_paths)
#   DESTDIR=DIR                   stage into DIR instead (packages, releases): no root, nothing
#                                 turned on; a release's install.sh --system does that part later
#   STILLWATER_SYSTEM_BUILD=DIR   the CMake build of system/ (default build/system)

SYSTEM_SRC=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO=$(dirname "$SYSTEM_SRC")
DESTDIR=${DESTDIR:-}
# shellcheck source=setup.sh
. "$SYSTEM_SRC/setup.sh"
sw_paths "${PREFIX:-/usr/local}"
SYSTEM_BUILD=${STILLWATER_SYSTEM_BUILD:-$REPO/build/system}
_sw_files=()

sw_live() { [[ -z $DESTDIR ]]; }

# Builds TARGET... (cmake, build/system) as the person, or as anyone when staging. As root on
# this machine it only checks they're built: sw_root re-runs the script after the build.
sw_build() {
    if [[ $EUID -ne 0 || -n $DESTDIR ]]; then
        cmake -S "$SYSTEM_SRC" -B "$SYSTEM_BUILD" -DSTILLWATER_PREFIX="$PREFIX" >/dev/null || return 1
        cmake --build "$SYSTEM_BUILD" --target "$@" || return 1
    fi
    local t
    for t; do
        [[ -e $SYSTEM_BUILD/$t || -e $SYSTEM_BUILD/$t.so ]] || { echo "$SYSTEM_BUILD/$t isn't built (cmake -S system -B build/system && cmake --build build/system)" >&2; return 1; }
    done
}

# Re-runs the script as root when it installs onto this machine.
sw_root() {
    [[ $EUID -eq 0 || -n $DESTDIR ]] && return 0
    exec sudo env PREFIX="$PREFIX" STILLWATER_SYSTEM_BUILD="$SYSTEM_BUILD" "$0" "$@"
}

# MODE SRC DEST: DEST (an absolute path) under $DESTDIR, by rename, only when it changed.
_sw_install() {
    local mode=$1 src=$2 to=$DESTDIR$3 dir
    dir=$(dirname "$to")
    install -d "$dir"
    [[ -f $to && $(stat -c %a "$to" | tail -c 4) == "$mode" ]] && cmp -s "$src" "$to" && return 0
    install -m "$mode" "$src" "$dir/.$(basename "$to").new"
    mv -f "$dir/.$(basename "$to").new" "$to"
}
sw_put() { _sw_install "$@" && _sw_files+=("$3"); }

# The same, with @PREFIX@ @BINDIR@ @LIBEXECDIR@ @DATADIR@ filled in.
sw_subst() {
    local tmp
    tmp=$(mktemp)
    sed -e "s|@PREFIX@|$PREFIX|g; s|@BINDIR@|$BINDIR|g; s|@LIBEXECDIR@|$LIBEXECDIR|g; s|@DATADIR@|$DATADIR|g" "$2" >"$tmp"
    sw_put "$1" "$tmp" "$3"
    rm -f "$tmp"
}

# SERVICE [ARGS]: the service's manifest (what `stillwater-system-setup remove` deletes), the
# setup script itself, and on this machine: turned on, with ARGS.
sw_done() {
    local svc=$1 tmp
    shift
    tmp=$(mktemp)
    printf '%s\n' "${_sw_files[@]}" | sort -u >"$tmp"
    _sw_install 644 "$tmp" "$MANIFEST_DIR/system-$svc"
    _sw_install 755 "$SYSTEM_SRC/setup.sh" "$SETUP"
    # The command by its name: that folder is on nobody's PATH.
    printf '#!/usr/bin/bash\nexec %q "$@"\n' "$SETUP" >"$tmp"
    _sw_install 755 "$tmp" "$BINDIR/stillwater-system-setup"
    printf '%s\n' "$SETUP" "$BINDIR/stillwater-system-setup" >"$tmp"
    _sw_install 644 "$tmp" "$MANIFEST_DIR/system-setup"
    rm -f "$tmp"
    if sw_live; then
        "$SETUP" activate "$svc" "$@"
    else
        echo "  $svc: staged in $DESTDIR (turned on by: stillwater-system-setup activate $svc)"
    fi
}
