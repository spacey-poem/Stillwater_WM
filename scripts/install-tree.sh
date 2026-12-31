#!/usr/bin/env bash
# Installs a staged Stillwater tree onto this machine: install.sh's stage (build/install-tree),
# or a prebuilt release, where this script is the top-level install.sh and the tree is tree/.
# Needs nothing from the source.
#
#   install.sh [TREE] [--system]    install (TREE: default the tree/ beside this script)
#                                   --system: also turn on the root services the tree carries
#                                   (stillwater-system-setup activate: sign-in to other accounts,
#                                   app storage, network counters)
#   install.sh --uninstall          remove what the last install put in place (its manifests),
#                                   the root services first (stillwater-system-setup remove)
#   --root DIR                      onto another root (an image, a test) instead of /
#
# The tree lists its files in $PREFIX/share/stillwater-core/manifest.d/: core (install.sh's) and
# system-* (system/install.sh's, one per service). Every file goes to its place by rename, and
# only when it changed: a running program keeps the file it has, and the running session's core
# reloads the interface layer in place (hot reload), which goes last, after everything it reads.
# A file the previous install put in place that the tree no longer has is removed.
set -euo pipefail

here=$(dirname "$(readlink -f "$0")")
tree="" root="" system="" uninstall=""
while (($#)); do
    case $1 in
        --system) system=1 ;;
        --uninstall) uninstall=1 ;;
        --root) root=${2:?--root DIR}; shift ;;
        -h | --help) sed -n '2,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//p}' "$0"; exit 0 ;;
        -*) echo "unknown option: $1 (--help)" >&2; exit 2 ;;
        *) tree=$(readlink -f "$1") ;;
    esac
    shift
done
[[ -n $tree || -n $uninstall ]] || tree=$here/tree
root=${root%/}

if [[ $EUID -ne 0 && -z $root ]]; then
    exec sudo env STILLWATER_STATE_DIR="${STILLWATER_STATE_DIR:-}" MYSHELL_DISPLAY_ACCOUNT="${MYSHELL_DISPLAY_ACCOUNT:-}" \
        "$(readlink -f "$0")" ${tree:+"$tree"} ${system:+--system} ${uninstall:+--uninstall}
fi

# ---- the tree ---------------------------------------------------------------------------------

find_manifests() {  # BASE: prints the manifest.d folder under BASE ("" if none)
    find "$1" -maxdepth 6 -type d -path '*/share/stillwater-core/manifest.d' -print -quit 2>/dev/null
}

if [[ -n $uninstall ]]; then
    for p in /usr/local /usr; do
        [[ -d $root$p/share/stillwater-core/manifest.d ]] && { prefix=$p; break; }
    done
    [[ -n ${prefix:-} ]] || { echo "no Stillwater install found (no share/stillwater-core/manifest.d under /usr/local or /usr)" >&2; exit 1; }
    mdir=$root$prefix/share/stillwater-core/manifest.d
    [[ -f $mdir/core || -f $mdir/system-setup ]] || { echo "no manifests in $mdir: nothing to remove" >&2; exit 1; }
    # The root services first: stopped, disabled and their PAM / polkit changes undone by their
    # own setup script (onto another root there is nothing running: their files just go).
    services=()
    for m in "$mdir"/system-*; do
        [[ -f $m && $m != */system-setup ]] && services+=("${m##*/system-}")
    done
    if ((${#services[@]})) && [[ -z $root && -x $prefix/libexec/stillwater/stillwater-system-setup ]]; then
        "$prefix/libexec/stillwater/stillwater-system-setup" remove "${services[@]}" || true
    fi
    n=0
    for m in "$mdir"/system-* "$mdir"/core; do
        [[ -f $m ]] || continue
        while IFS= read -r f; do
            [[ -n $f ]] || continue
            rm -f "$root$f" && n=$((n + 1))
            d=$(dirname "$root$f")
            while [[ $d == "$root$prefix"/* ]] && rmdir "$d" 2>/dev/null; do d=$(dirname "$d"); done
        done <"$m"
        rm -f "$m"
    done
    rmdir "$mdir" "$root$prefix/share/stillwater-core" 2>/dev/null || true
    [[ -n $root ]] || systemctl daemon-reload 2>/dev/null || true
    echo "Stillwater removed ($n files). Kept: ${STILLWATER_STATE_DIR:-/var/lib/stillwater} (machine settings), /etc/myshell, people's settings in their homes."
    exit 0
fi

[[ -d $tree ]] || { echo "no tree at $tree" >&2; exit 1; }
tmdir=$(find_manifests "$tree")
[[ -n $tmdir ]] || { echo "$tree has no share/stillwater-core/manifest.d: not a staged Stillwater tree" >&2; exit 1; }
prefix=${tmdir#"$tree"}
prefix=${prefix%/share/stillwater-core/manifest.d}
mdir=$root$prefix/share/stillwater-core/manifest.d
plugin=$prefix/lib/stillwater/libstillwater-interface.so
relay=$prefix/lib/stillwater/libstillwater-relay.so  # the core's side, where the plugin runs in a process of its own

# Every file the tree's manifests list (they must all be there).
declare -A want=()
for m in "$tmdir"/*; do
    while IFS= read -r f; do
        [[ -n $f ]] || continue
        [[ -e $tree$f || -L $tree$f ]] || { echo "the tree lacks $f (listed in $(basename "$m"))" >&2; exit 1; }
        want[$f]=1
    done <"$m"
done

# ---- the running session (the person who ran this, through sudo) -------------------------------

as_person() {
    if [[ -n ${SUDO_UID:-} && -z $root ]]; then
        sudo -u "#$SUDO_UID" env XDG_RUNTIME_DIR="/run/user/$SUDO_UID" "$@"
    elif [[ -z $root ]]; then
        "$@"
    else
        return 1
    fi
}
plugin_generation() {
    as_person timeout 2 "$prefix/bin/stillwater-core" msg plugin status 2>/dev/null |
        sed -n 's/.*(generation \([0-9]*\)).*/\1/p; s/^interface: .* start \([0-9]*\).*/start-\1/p' | tr '\n' ' ' | sed 's/ $//' || true
}
gen_before=""
[[ -x $prefix/bin/stillwater-core ]] && gen_before=$(plugin_generation)

# ---- install --------------------------------------------------------------------------------

changed=0 changed_files=()
put() {  # PATH: from the tree to $root, by rename, when it differs
    local f=$1 src=$tree$1 dst=$root$1 dir
    dir=$(dirname "$dst")
    install -d "$dir"
    if [[ -L $src ]]; then
        [[ -L $dst && $(readlink "$src") == "$(readlink "$dst")" ]] && return 0
        cp -P "$src" "$dir/.$(basename "$dst").new"
    else
        local mode
        mode=$(stat -c %a "$src")
        # A set-ID program here got its group and bit from stillwater-system-setup: the new one
        # gets them too, also when the services aren't set up again (no --system).
        local now="" group=""
        if [[ -f $dst && ! -L $dst ]]; then
            now=$(stat -c %a "$dst")
            if ((${#now} == 4)) && [[ ${now: -3} == "$mode" ]]; then mode=$now group=$(stat -c %g "$dst"); fi
        fi
        [[ -n $now && $now == "$mode" ]] && cmp -s "$src" "$dst" && return 0
        install ${group:+-g "$group"} -m "$mode" "$src" "$dir/.$(basename "$dst").new"
    fi
    mv -f "$dir/.$(basename "$dst").new" "$dst"
    changed=$((changed + 1))
    changed_files+=("$f")
}

echo "==> Installing Stillwater ($prefix) from $tree${root:+ onto $root}"
for f in "${!want[@]}"; do
    [[ $f == "$plugin" || $f == "$relay" ]] || put "$f"
done

# What the previous install of each manifest had and this tree no longer does.
for m in "$tmdir"/*; do
    old=$mdir/$(basename "$m")
    [[ -f $old ]] || continue
    while IFS= read -r f; do
        [[ -n $f && -z ${want[$f]:-} && ( -e $root$f || -L $root$f ) ]] || continue
        rm -f "$root$f" && echo "  removed $f (no longer installed)"
        # Its folders too, once empty (an empty package folder would still name a package).
        d=$(dirname "$root$f")
        while [[ $d == "$root$prefix"/* ]] && rmdir "$d" 2>/dev/null; do d=$(dirname "$d"); done
    done <"$old"
done

# The interface layer last: the running core reloads it within a second of this rename, and the
# new version must find everything it reads (Skia, the icon font, the protocol XMLs, the
# programs it starts) already in place. Then the manifests, which say what is installed.
[[ -n ${want[$relay]:-} ]] && put "$relay"
[[ -n ${want[$plugin]:-} ]] && put "$plugin"
# D-Bus-activated helpers stay resident with a (deleted) binary after upgrade unless stopped.
if [[ -z $root ]]; then
    for cf in "${changed_files[@]}"; do
        if [[ $cf == "$prefix/bin/stillwater-remote-desktop" ]]; then
            pkill -x stillwater-remote-desktop 2>/dev/null || true
            break
        fi
    done
fi
install -d "$mdir"
for m in "$tmdir"/*; do
    cmp -s "$m" "$mdir/$(basename "$m")" || install -m 644 "$m" "$mdir/$(basename "$m")"
done

# ---- this machine -------------------------------------------------------------------------------

if [[ -z $root ]]; then
    # The machine settings' folder: the display account's (the greeter writes it), else the person's.
    state=${STILLWATER_STATE_DIR:-/var/lib/stillwater}
    if [[ ! -e $state && -d /var/lib/myshell ]]; then   # one-time copy of the old location
        mkdir -p "$state" && cp -a /var/lib/myshell/. "$state/"
    fi
    acct=${MYSHELL_DISPLAY_ACCOUNT:-myshell}
    if getent passwd "$acct" >/dev/null; then
        install -d -m2775 -o "$acct" -g "$acct" "$state" "$state/machine"
        chown -R "$acct:$acct" "$state"
        chmod 2775 "$state" "$state/machine"
        for f in "$state"/machine/*; do [[ -f $f ]] && chown "$acct:$acct" "$f" && chmod g+rw "$f"; done
        if command -v setfacl >/dev/null; then setfacl -d -m g::rwX "$state" "$state/machine" || true; fi
    elif [[ ! -d $state/machine ]]; then
        owner=${SUDO_USER:-root}
        install -d -m755 -o "$owner" -g "$(id -gn "$owner")" "$state" "$state/machine"
    fi
    if command -v gtk-update-icon-cache >/dev/null; then gtk-update-icon-cache -q "$prefix/share/icons/hicolor" 2>/dev/null || true; fi
    if command -v restorecon >/dev/null; then restorecon -R "$prefix" /usr/share/wayland-sessions 2>/dev/null || true; fi

    if [[ -n $system ]]; then
        echo "==> The root services"
        for m in "$tmdir"/system-*; do
            svc=${m##*/system-}
            [[ $svc == setup ]] || "$prefix/libexec/stillwater/stillwater-system-setup" activate "$svc" || echo "  $svc: not turned on (above)" >&2
        done
    fi
fi
((changed > 20)) || { ((changed == 0)) || printf '  %s\n' "${changed_files[@]}"; }
echo "  $changed file(s) changed"

# ---- libraries this machine lacks (a release on a new machine: name the packages) ---------------

if [[ -z $root ]] && command -v ldd >/dev/null; then
    # The core's files (manifest "core"), then the root services' (system-*: needed only with
    # --system). A library's own folder is searched too: Skia's and FFmpeg's libraries find each
    # other there, loaded by the program before them.
    declare -A missing=() missing_sys=()
    for m in "$tmdir"/*; do
        while IFS= read -r f; do
            [[ -f $f && ! -L $f && ( -x $f || $f == *.so* ) ]] || continue
            [[ $(head -c4 "$f" 2>/dev/null) == $'\x7fELF' ]] || continue
            while read -r lib _; do
                if [[ $m == */core ]]; then missing[$lib]=1; else missing_sys[$lib]=1; fi
            done < <(LD_LIBRARY_PATH=$(dirname "$f") ldd "$f" 2>/dev/null | grep 'not found' || true)
        done <"$m"
    done
    for lib in "${!missing[@]}"; do unset "missing_sys[$lib]"; done
    if ((${#missing_sys[@]})); then
        echo "==> The root services (--system) need: $(printf '%s\n' "${!missing_sys[@]}" | sort | tr '\n' ' ')(see below)"
    fi
    if ((${#missing[@]} + ${#missing_sys[@]})); then
        ((${#missing[@]})) && echo "==> Missing libraries: $(printf '%s\n' "${!missing[@]}" | sort | tr '\n' ' ')"
        pk=""
        for p in "$here/runtime-packages.txt" "$here/dist/runtime-packages.txt"; do [[ -f $p ]] && { pk=$p; break; }; done
        ids=$(. /etc/os-release 2>/dev/null; echo "${ID:-} ${ID_LIKE:-}")
        if [[ -n $pk ]]; then
            for id in $ids; do
                req=$(awk -v id="$id" '!/^#/ && $2 == "required" { n = split($1, a, ","); for (i = 1; i <= n; i++) if (a[i] == id) { $1 = $2 = ""; print; exit } }' "$pk" | xargs)
                rec=$(awk -v id="$id" '!/^#/ && $2 == "recommended" { n = split($1, a, ","); for (i = 1; i <= n; i++) if (a[i] == id) { $1 = $2 = ""; print; exit } }' "$pk" | xargs)
                [[ -n $req ]] || continue
                case $id in
                    debian | ubuntu) cmd="apt-get install" ;;
                    fedora) cmd="dnf install" ;;
                    arch) cmd="pacman -S --needed" ;;
                    *) cmd="install" ;;
                esac
                ((${#missing[@]})) && echo "  install them with: sudo $cmd $req"
                echo "  for every feature (the root services too): sudo $cmd $rec"
                break
            done
        fi
        [[ -n ${req:-} ]] || echo "  your distribution's packages for these libraries (see $pk)"
    fi
fi

# ---- the running session, if any: did the interface layer reload, is the core current? ---------

if [[ -n $gen_before ]]; then
    gen_after=$gen_before
    for _ in 1 2 3 4 5 6 7 8 9 10; do
        sleep 0.5
        gen_after=$(plugin_generation)
        [[ -n $gen_after && $gen_after != "$gen_before" ]] && break
    done
    loaded=$(as_person timeout 2 "$prefix/bin/stillwater-core" msg plugin status 2>/dev/null | sed -n 's/^plugin: //p' || true)
    echo "==> The running session"
    if [[ -n $gen_after && $gen_after != "$gen_before" ]]; then
        echo "  plugin reloaded (generation $gen_before -> $gen_after)"
    elif [[ -n $loaded && $loaded != "$plugin" && $loaded != "$relay" ]]; then
        echo "  the session runs $loaded, not the installed plugin: log out and in once; from then on installs reload in place"
    else
        echo "  plugin unchanged (nothing to reload)"
    fi
    for pid in $(pgrep -u "${SUDO_UID:-$(id -u)}" -x stillwater-core); do
        if [[ $(readlink "/proc/$pid/exe") == *"(deleted)"* ]]; then
            echo "  the core was updated: log out and in for it"
            break
        fi
    done
fi
