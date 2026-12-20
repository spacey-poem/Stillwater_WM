#!/usr/bin/env bash
# Settings > Privacy & security > App permissions, headless: seeds the session's portal permission
# store (a refused camera for unsandboxed apps, an allowed one for org.gnome.Snapshot, a refused
# location, a remembered screen share), shows the page, flips the first switch, forgets an answer.
# Answers and screenshots in /tmp/msc-permissions/.
#   scripts/probe/settings_permissions.sh [PLUGIN.so]
# Clicks go to fixed points (1280x800): SW_X/SW_Y (the first row's switch), FORGET_X/FORGET_Y.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
settings="$root/build/tools/settings/stillwater-settings"
[ -x "$settings" ] || { echo "no $settings" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-permissions
m() { "\$MSC_BIN" msg "\$@"; }
nudge() { m pointer 5 5; sleep 0.1; m pointer 6 6; }
shot() { sleep 0.8; nudge; touch \$run/shots/shot; sleep 0.3; nudge; sleep 1.2; mv \$run/shots/*.png "\$run/\$1.png" 2>/dev/null; }
click() { m pointer \$1 \$2; sleep 0.3; m pointer \$1 \$2 press; sleep 0.1; m pointer \$1 \$2 release; sleep 1.2; }
ps() { busctl --user call org.freedesktop.impl.portal.PermissionStore /org/freedesktop/impl/portal/PermissionStore org.freedesktop.impl.portal.PermissionStore "\$@"; }
sleep 14
{
ps SetPermission sbssas devices true camera "" 1 no
ps SetPermission sbssas devices true camera org.gnome.Snapshot 1 yes
ps SetPermission sbssas location true location org.example.Maps 2 NONE 0
ps SetPermission sbssas screencast true screencast org.example.Call 1 restore
echo "--- seeded"; ps Lookup ss devices camera
"$settings" --page permissions >>\$run/settings.log 2>&1 & sp=\$!; sleep 5
} >\$run/answers.txt 2>&1
shot before
{
echo "--- switch on the unsandboxed camera row"
click \${SW_X:-1068} \${SW_Y:-269}
ps Lookup ss devices camera
} >>\$run/answers.txt 2>&1
shot after-switch
{
echo "--- Forget the location answer"
click \${FORGET_X:-1004} \${FORGET_Y:-474}
ps List s location
} >>\$run/answers.txt 2>&1
shot after-forget
kill \$sp 2>/dev/null
EOS
chmod +x "$seed/drive.sh"
MYSHELL_CORE_HEADLESS_SHOTS=/tmp/msc-permissions/shots "$root/scripts/headless-shell.sh" -t 60 -s true -p "$plugin" -n permissions -- "mkdir -p /tmp/msc-permissions/shots; bash $seed/drive.sh" || true
echo "answers: /tmp/msc-permissions/answers.txt"
