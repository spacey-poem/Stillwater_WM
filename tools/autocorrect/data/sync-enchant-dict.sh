#!/bin/sh
# Makes Enchant-based spell checkers (GNOME Text Editor and other GTK apps,
# via libspelling) accept the same extra vocabulary myshell-autocorrect
# does: the word lists in ~/.local/share/MyShell/autocorrect/dicts/.
#
# Enchant can't layer an extra dictionary on top of en_US, but it prefers a
# user-level ~/.config/enchant/hunspell/en_US.{aff,dic} over the system one.
# So this writes that override as system en_US + every dicts/*.dic (they use
# en_US's affix flags), or removes it when dicts/ is empty. A marker file
# records that the override is ours; one without it is never touched.
#
# Cheap to call when nothing changed (it compares timestamps first), so
# myshell-autostart.sh runs it every session — that's what picks up a
# hunspell-en-US package update, which the override would otherwise hide.
#
#   sync-enchant-dict.sh [--force]
set -eu

SYSTEM_BASE=/usr/share/hunspell/en_US
DICTS="${XDG_DATA_HOME:-$HOME/.local/share}/MyShell/autocorrect/dicts"
ENCHANT_DIR="${ENCHANT_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/enchant}"
OUT="$ENCHANT_DIR/hunspell"
MARKER="$OUT/.myshell-merged"

[ -f "$SYSTEM_BASE.dic" ] || exit 0

have_dicts=false
for d in "$DICTS"/*.dic; do
    [ -f "$d" ] && have_dicts=true && break
done

if ! $have_dicts; then
    if [ -f "$MARKER" ]; then
        rm -f "$OUT/en_US.dic" "$OUT/en_US.aff" "$MARKER"
        echo "Removed merged Enchant dictionary (no extra word lists)"
    fi
    exit 0
fi

if [ -e "$OUT/en_US.dic" ] && [ ! -f "$MARKER" ]; then
    echo "$OUT/en_US.dic exists and wasn't created by MyShell — leaving it alone" >&2
    exit 0
fi

# Up to date if the merged file is newer than the system dictionary, the
# dicts/ directory (files added/removed) and every file in it.
if [ "${1:-}" != "--force" ] && [ -f "$OUT/en_US.dic" ]; then
    stale=false
    for src in "$SYSTEM_BASE.dic" "$SYSTEM_BASE.aff" "$DICTS" "$DICTS"/*.dic; do
        [ "$src" -nt "$OUT/en_US.dic" ] && stale=true
    done
    $stale || exit 0
fi

mkdir -p "$OUT"
tmp="$OUT/en_US.dic.tmp"
# Each .dic starts with an entry count; lines beginning with whitespace
# are comments. Words only, then a fresh count on top.
for src in "$SYSTEM_BASE.dic" "$DICTS"/*.dic; do
    tail -n +2 "$src" | grep -v '^[[:space:]]' | grep -v '^$' || true
done > "$tmp.body"
{ wc -l < "$tmp.body" | tr -d ' '; cat "$tmp.body"; } > "$tmp"
rm -f "$tmp.body"
cp "$SYSTEM_BASE.aff" "$OUT/en_US.aff"
mv "$tmp" "$OUT/en_US.dic"
touch "$MARKER"
echo "Merged Enchant dictionary written to $OUT/en_US.dic ($(head -1 "$OUT/en_US.dic") words)"
