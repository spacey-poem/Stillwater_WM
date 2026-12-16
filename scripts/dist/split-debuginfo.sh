#!/usr/bin/env bash
# Moves the debug info out of every ELF file in a staged tree, the way distribution packages do
# (Fedora's -debuginfo, Debian's -dbgsym): each binary is stripped in place and keeps a
# .gnu_debuglink to its debug file; gdb, coredumpctl and backtraces find it when it is installed.
#
#   scripts/dist/split-debuginfo.sh TREE [DEBUG_TREE]
#
# TREE is a staged install (DESTDIR=TREE ./install.sh, or a tarball's root). The debug files go to
# DEBUG_TREE (default TREE.debug) at <path>.debug, mirroring TREE: ship DEBUG_TREE as its own
# download, and unpack it under /usr/lib/debug to use it. Files with no debug info are only
# stripped; files already split are left alone, so running it twice is harmless.
set -euo pipefail

tree=${1:?usage: $0 TREE [DEBUG_TREE]}
tree=$(cd "$tree" && pwd)
dbg=${2:-$tree.debug}
mkdir -p "$dbg"
dbg=$(cd "$dbg" && pwd)

before=$(du -sb "$tree" | cut -f1)
n=0
while IFS= read -r -d '' f; do
    # ELF only (executables, shared libraries, plugins); scripts, data and .wasm are skipped.
    [ "$(head -c4 "$f" | od -An -c | tr -d ' ')" = '177ELF' ] || continue
    # Into a variable, not piped to grep -q: with pipefail, readelf's SIGPIPE would read as "no".
    secs=$(readelf -SW "$f" 2>/dev/null || true)
    grep -q '\.gnu_debuglink' <<<"$secs" && continue                        # split already
    grep -qE '\.symtab|\.debug_(info|line)' <<<"$secs" || continue          # stripped already
    rel=${f#"$tree"/}
    out="$dbg/$rel.debug"
    mkdir -p "$(dirname "$out")"
    if grep -qE '\.debug_(info|line)' <<<"$secs"; then
        objcopy --only-keep-debug --compress-debug-sections=zlib "$f" "$out"
        chmod 644 "$out"
        # --strip-unneeded keeps the dynamic symbols (plugins and dlopen need them) and drops the rest.
        objcopy --strip-unneeded --add-gnu-debuglink="$out" "$f" "$f.tmp"
    else
        objcopy --strip-unneeded "$f" "$f.tmp"
    fi
    chmod --reference="$f" "$f.tmp"
    mv -f "$f.tmp" "$f"
    n=$((n + 1))
done < <(find "$tree" -type f -print0)

after=$(du -sb "$tree" | cut -f1)
echo "split $n ELF files: $tree $((before / 1048576)) MB -> $((after / 1048576)) MB; debug info in $dbg ($(du -sm "$dbg" | cut -f1) MB)"
