#!/usr/bin/env bash
# Files' Vault, headless: a folder vault (made and unlocked by myshell-vault, uploads followed as
# Google Drive reports them: MYSHELL_VAULT_PLACE=drive and user.myshell.drive.pending on its objects),
# a second one whose folder isn't there, Files on the vault with the details pane, then Settings.
#
#   scripts/probe/files_vault.sh [<interface .so>]     answers + shots in /tmp/msc-files-vault/
#
# SELECT=PATH ('$HOME/other/Vault': a vault not listed yet) opens Files with that selected.
# CLICKS="x,y,name ..." (window-relative) clicks more and shoots each; "k:CODE.CODE,name" types evdev
# codes (S, C before one: with Shift, Ctrl held).
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
files="$root/build/tools/files-neo/stillwater-files-neo"
vault="$root/build/tools/files-neo/myshell-vault"
for f in "$plugin" "$files" "$vault"; do [ -e "$f" ] || { echo "no $f" >&2; exit 1; }; done
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/cfg"

cat >"$seed/drive.sh" <<EOS
set -u
run=/tmp/msc-files-vault
m() { "\$MSC_BIN" msg "\$@"; }
shot() { sleep 0.8; touch \$run/shots/shot; sleep 1.5; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2 >/dev/null; sleep 0.3; m pointer \$1 \$2 press >/dev/null; sleep 0.1; m pointer \$1 \$2 release >/dev/null; sleep 0.8; }
win() { m plugin windows | APPID="\$1" python3 -c 'import json,os,sys
def walk(o):
    if isinstance(o, dict):
        if str(o.get("app_id", "")).startswith(os.environ["APPID"]): yield o
        for v in o.values(): yield from walk(v)
    elif isinstance(o, list):
        for v in o: yield from walk(v)
w = next(walk(json.load(sys.stdin)), None)
print(*(w[k] for k in ("x", "y", "width", "height")) if w else ["none"])'; }
export PATH="$(dirname "$vault"):\$PATH"
export MYSHELL_VAULT_PLACE=drive
{
key=share-abc123
src="\$HOME/share/Vault"
mp="\$XDG_RUNTIME_DIR/myshell-vault/\$key"
state="\$HOME/.local/share/myshell/vault/state/\$key"
mkdir -p "\$HOME/share" "\$HOME/.config/myshell/vault" "\$HOME/Projects"
cat >"\$HOME/.config/myshell/vault/locations.json" <<J
{"vaults": [{"key": "\$key", "source": "\$src", "label": "share"},
            {"key": "Old-NAS-0a0b0c", "source": "/mnt/old-nas/Vault", "label": "Old NAS"}]}
J
echo "--- make and unlock the vault"
echo "correct horse battery" | myshell-vault --source "\$src" --mountpoint "\$mp" --state-dir "\$state" --name "Vault (share)" --create
mkdir -p "\$mp/Taxes"
echo "notes" >"\$mp/notes.txt"
head -c 300000 /dev/urandom >"\$mp/Taxes/2025.pdf"
sleep 1
# One file on its way: Drive says 1.5 MB of 2 MB still to go
exec 7>"\$mp/scan.pdf"
head -c 2000000 /dev/urandom >&7
newest=\$(ls -t "\$src"/f/*/file_* | head -1)
python3 -c "import os,sys; os.setxattr(sys.argv[1], 'user.myshell.drive.pending', b'1500000')" "\$newest"
exec 7>&-
sleep 3
# Another vault, not in the list (made elsewhere): its folder's menu offers to open it
echo "another one" | myshell-vault --source "\$HOME/other/Vault" --mountpoint "\$XDG_RUNTIME_DIR/other-mnt" --state-dir "\$HOME/other-state" --create
fusermount3 -u "\$XDG_RUNTIME_DIR/other-mnt"
echo "--- status.json"; cat "\$state/status.json"; echo
sel="${SELECT:-\$mp/notes.txt}"
echo "--- Files with \$sel selected, details open"
"$files" --select "\$sel" --details >>\$run/files.log 2>&1 &
sleep 7
read -r wx wy ww wh < <(win stillwater-files-neo)
echo "files window: \$wx \$wy \$ww \$wh"
} >>\$run/answers.txt 2>&1
shot 01-vault
if [ -z "${SELECT:-}" ]; then
    { echo "--- Settings"; click \$((wx + 60)) \$((wy + wh - 28)); sleep 1; } >>\$run/answers.txt 2>&1
    shot 02-settings
fi
for c in ${CLICKS:-}; do
    {
    if [ "\${c#k:}" != "\$c" ]; then
        # k:CODE.CODE...,name: evdev key codes typed in order (S, C: Shift, Ctrl held over the next one)
        IFS=, read -r codes name <<<"\${c#k:}"
        echo "--- keys \$name"
        mods=""
        for k in \${codes//./ }; do
            if [ "\$k" = S ]; then mods="\$mods 42"; continue; fi
            if [ "\$k" = C ]; then mods="\$mods 29"; continue; fi
            for mk in \$mods; do m testkey \$mk press >/dev/null; done
            m testkey \$k >/dev/null
            for mk in \$mods; do m testkey \$mk release >/dev/null; done
            mods=""
            sleep 0.08
        done
        sleep 1
    else
        IFS=, read -r cx cy name <<<"\$c"; echo "--- click \$name at \$cx,\$cy"; click \$((wx + cx)) \$((wy + cy))
    fi
    } >>\$run/answers.txt 2>&1
    shot "click-\${c##*,}"
done
{ echo "--- vaults listed"; cat "\$HOME/.config/myshell/vault/locations.json"; echo; grep -h "fuse.myshell-vault" /proc/self/mounts; } >>\$run/answers.txt 2>&1
{
echo "--- the upload finishes"
python3 -c "import os,sys; os.removexattr(sys.argv[1], 'user.myshell.drive.pending')" "\$newest"
sleep 3
cat "\$state/status.json"; echo
} >>\$run/answers.txt 2>&1
shot 03-done
{
echo "--- lock"
fusermount3 -u "\$mp"; sleep 2
# (and any other made during the run)
for o in "\$XDG_RUNTIME_DIR"/myshell-vault/*; do mountpoint -q "\$o" && fusermount3 -u "\$o"; done
cat "\$state/status.json"; echo
echo "--- warnings"
grep -a -i -E "error|warn|abort|segv" \$run/files.log | tail -5
tail -5 "\$state/vault.log"
} >>\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"

rm -rf /tmp/msc-files-vault
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-files-vault/shots \
    "$root/scripts/headless-shell.sh" -t ${SECONDS_RUN:-60} -s true -p "$plugin" -n files-vault -C "$seed/cfg" -- "mkdir -p /tmp/msc-files-vault/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-files-vault/answers.txt"
cat /tmp/msc-files-vault/answers.txt 2>/dev/null
