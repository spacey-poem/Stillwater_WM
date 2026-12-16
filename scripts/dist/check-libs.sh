#!/usr/bin/env bash
# Checks that a staged Stillwater tree runs on other distributions, the way auditwheel checks a
# Python wheel. For every ELF file in the tree (programs, libraries, plugins):
#   - each library it needs is either a system library (scripts/dist/system-libs.txt) or
#     carried in the tree and reached through the file's own rpath;
#   - its rpath is relative ($ORIGIN/...) or inside the tree's own prefix, never a path on the
#     build machine;
#   - the glibc, libstdc++ and C++ ABI symbol versions it needs are no newer than the oldest
#     distribution we target (the build container's), or the loader refuses to start it there.
#
#   scripts/dist/check-libs.sh [options] TREE...
#     --glibc V           newest GLIBC_ version allowed      (default 2.34: AlmaLinux 9)
#     --glibcxx V         newest GLIBCXX_ version allowed    (default 3.4.29: GCC 11's libstdc++)
#     --cxxabi V          newest CXXABI_ version allowed     (default 1.3.13)
#     --allow SONAME      take this library from the system too (repeatable)
#     --absolute-rpath    allow absolute rpaths outside the tree too
#     -q                  print only the problems
#
# TREE is a staged install (DESTDIR=build/stage ./install.sh) or an unpacked tarball; a single
# file works too. Exit status 1 when anything would fail to load elsewhere.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
max_glibc=2.34 max_glibcxx=3.4.29 max_cxxabi=1.3.13
abs_rpath="" quiet=""
declare -A system=()
roots=()

while [ $# -gt 0 ]; do
    case "$1" in
        --glibc) max_glibc=$2; shift ;;
        --glibcxx) max_glibcxx=$2; shift ;;
        --cxxabi) max_cxxabi=$2; shift ;;
        --allow) system[$2]=1; shift ;;
        --absolute-rpath) abs_rpath=1 ;;
        -q) quiet=1 ;;
        -h|--help) sed -n '2,/^set -euo/{/^set -euo/d;s/^# \{0,1\}//p}' "$0"; exit 0 ;;
        -*) echo "unknown option: $1" >&2; exit 2 ;;
        *) roots+=("$1") ;;
    esac
    shift
done
[ ${#roots[@]} -gt 0 ] || { echo "usage: $0 [options] TREE... (--help)" >&2; exit 2; }

while read -r line; do
    line=${line%%#*}
    line=${line//[[:space:]]/}
    [ -n "$line" ] && system[$line]=1
done < "$here/system-libs.txt"

# newer A B: true when version A is newer than B.
newer() { [ "$1" != "$2" ] && [ "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -n1)" = "$1" ]; }

is_elf() { [ "$(head -c4 "$1" 2>/dev/null | od -An -c | tr -d ' ')" = '177ELF' ]; }

files=0 bad_files=0 problems=0
declare -A seen_needed=()

check_file() {  # ROOT FILE
    local root=$1 f=$2 rel dyn dir needed rpaths=() out=() entry lib found where v
    rel=${f#"$root"/}
    dyn=$(readelf -dW "$f" 2>/dev/null) || return 0
    grep -q '(NEEDED)' <<<"$dyn" || return 0   # static, or a debug file: nothing to load
    files=$((files + 1))
    dir=$(dirname "$f")

    # The rpath: RUNPATH, else RPATH; colon-separated.
    local rp
    rp=$(sed -n 's/.*(\(RUNPATH\|RPATH\)).*\[\(.*\)\]/\2/p' <<<"$dyn" | head -n1)
    IFS=: read -r -a rpaths <<<"$rp"
    # An absolute entry is fine when the tree itself has it (a fixed install prefix: the
    # interface layer's, which the core loads from a copy); anything else is the build machine's.
    for entry in "${rpaths[@]}"; do
        case "$entry" in
            '$ORIGIN'*|'${ORIGIN}'*|'') ;;
            *) [ -n "$abs_rpath" ] || [ -d "$root$entry" ] ||
                out+=("absolute rpath $entry, not in the tree (a path on the build machine: use \$ORIGIN/...)") ;;
        esac
    done

    # Each needed library: the system's, or the tree's through this file's rpath.
    while read -r lib; do
        [ -n "$lib" ] || continue
        if [ -n "${system[$lib]:-}" ]; then
            seen_needed[$lib]=system
            continue
        fi
        found=""
        for entry in "${rpaths[@]}"; do
            [ -n "$entry" ] || continue
            case "$entry" in
                *ORIGIN*) entry=${entry//'${ORIGIN}'/$dir}; entry=${entry//'$ORIGIN'/$dir} ;;
                *) entry=$root$entry ;;   # a fixed prefix, staged under the tree
            esac
            if [ -e "$entry/$lib" ]; then
                case "$(readlink -f "$entry/$lib")" in
                    "$root"/*) found=1; break ;;
                esac
            fi
        done
        # A sibling (Skia's libraries need each other): the loader has it already, loaded by
        # whoever needed it first through their rpath.
        [ -z "$found" ] && [ -e "$dir/$lib" ] && found=1
        if [ -n "$found" ]; then
            seen_needed[$lib]=bundled
            continue
        fi
        where=$(find "$root" -name "$lib" -print -quit 2>/dev/null)
        if [ -n "$where" ]; then
            out+=("needs $lib: carried at ${where#"$root"/}, but this file's rpath doesn't reach it")
        else
            out+=("needs $lib: not a system library (system-libs.txt) and not in the tree")
        fi
        seen_needed[$lib]=missing
    done < <(sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' <<<"$dyn")

    # The newest symbol version needed from glibc, libstdc++ and the C++ ABI.
    local vers newest
    vers=$(objdump -p "$f" 2>/dev/null | sed -n '/^Version References:/,/^$/p' | grep -oE '(GLIBC|GLIBCXX|CXXABI)_[0-9.]+' | sort -u || true)
    for kind in GLIBC GLIBCXX CXXABI; do
        newest=$(grep -E "^${kind}_[0-9.]+$" <<<"$vers" | sed "s/^${kind}_//" | sort -V | tail -n1 || true)
        [ -n "$newest" ] || continue
        case $kind in GLIBC) v=$max_glibc ;; GLIBCXX) v=$max_glibcxx ;; CXXABI) v=$max_cxxabi ;; esac
        if newer "$newest" "$v"; then
            local syms
            syms=$(objdump -T "$f" 2>/dev/null | awk -v k="${kind}_" -v max="$v" '
                { for (i = 1; i <= NF; i++) if (index($i, k) == 1 || index($i, "(" k) == 1) { ver = $i; gsub(/[()]/, "", ver); print ver, $NF } }' |
                while read -r sv name; do newer "${sv#"${kind}_"}" "$v" && echo "$name@$sv"; done | sort -u | head -n4 | tr '\n' ' ' || true)
            out+=("needs ${kind}_$newest (allowed: $v): ${syms}")
        fi
    done

    if [ ${#out[@]} -gt 0 ]; then
        bad_files=$((bad_files + 1))
        problems=$((problems + ${#out[@]}))
        echo "FAIL $rel"
        printf '       %s\n' "${out[@]}"
    elif [ -z "$quiet" ]; then
        echo "ok   $rel"
    fi
}

for r in "${roots[@]}"; do
    if [ -d "$r" ]; then
        root=$(cd "$r" && pwd)
        while IFS= read -r -d '' f; do
            is_elf "$f" && check_file "$root" "$f"
        done < <(find "$root" -type f -not -name '*.debug' -print0 | sort -z)
    elif [ -f "$r" ]; then
        f=$(cd "$(dirname "$r")" && pwd)/$(basename "$r")
        is_elf "$f" && check_file "$(dirname "$f")" "$f"
    else
        echo "no such file or directory: $r" >&2; exit 2
    fi
done

echo
echo "checked $files ELF files (glibc <= $max_glibc, libstdc++ <= $max_glibcxx, C++ ABI <= $max_cxxabi)"
missing=()
for lib in "${!seen_needed[@]}"; do [ "${seen_needed[$lib]}" = missing ] && missing+=("$lib"); done
if [ ${#missing[@]} -gt 0 ]; then
    echo "libraries to bundle, link statically or dlopen: $(printf '%s\n' "${missing[@]}" | sort | tr '\n' ' ')"
fi
if [ "$bad_files" -gt 0 ]; then
    echo "$problems problems in $bad_files files"
    exit 1
fi
echo "all portable"
