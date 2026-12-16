#!/bin/sh
# Adds medical vocabulary to the current user's autocorrect dictionary
# directory, so clinical terms count as real words (and as correction
# targets) instead of being "corrected" into everyday ones:
#
#   en_med_glut.dic   ~90k medical terms (hunspell-en-med-glut, GPL-3.0 —
#                     downloaded here, not shipped in this repo)
#   biomedical.dic    newer research vocabulary from PubMed, see
#                     gen-biomedical-dic.py
#
# then rebuilds the merged Enchant dictionary (sync-enchant-dict.sh) so
# GNOME Text Editor and other GTK apps stop underlining the same terms.
#
# Run as the user (no sudo). A running myshell-autocorrect picks the files
# up within a few seconds; GTK apps may need restarting.
#
#   install-medical-dict.sh            install
#   install-medical-dict.sh --remove   uninstall
set -eu
DEST="${XDG_DATA_HOME:-$HOME/.local/share}/MyShell/autocorrect/dicts"
HERE="$(cd "$(dirname "$0")" && pwd)"

if [ "${1:-}" = "--remove" ]; then
    rm -f "$DEST/en_med_glut.dic" "$DEST/biomedical.dic"
    "$HERE/sync-enchant-dict.sh"
    echo "Removed medical dictionaries from $DEST"
    exit 0
fi

mkdir -p "$DEST"
curl -fsSL --max-time 120 -o "$DEST/en_med_glut.dic.tmp" \
    https://raw.githubusercontent.com/glutanimate/hunspell-en-med-glut/master/en_med_glut.dic
mv "$DEST/en_med_glut.dic.tmp" "$DEST/en_med_glut.dic"
cp "$HERE/dicts/biomedical.dic" "$DEST/biomedical.dic"
"$HERE/sync-enchant-dict.sh"
echo "Installed medical dictionaries into $DEST"
