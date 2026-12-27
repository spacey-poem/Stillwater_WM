#!/usr/bin/bash
# The polkit rule myshell-polkit-rules writes: what it answers whom, asked in gjs or qjs. No root, nothing of this machine's touched.
#   system/userswitch/tests/polkit.sh
set -uo pipefail
here=$(dirname "$(readlink -f "$0")"); w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
js=$(command -v gjs || command -v qjs) || { echo "SKIP no gjs or qjs"; exit 0; }
sed "s|^\[\[ \$EUID.*||; s|^out=.*|out=$w/rule.js|" "$here/../myshell-polkit-rules" >"$w/make"; bash "$w/make" >/dev/null || exit 1
{
    echo 'var polkit = {Result: {NOT_HANDLED: "-"}, addRule: f => rule = f, spawn: () => screen + "\n"}, rule, screen = "eve", say = typeof print == "function" ? print : console.log;'
    cat "$w/rule.js"
    cat <<'JS'
var U = "org.freedesktop.udisks2.", fails = 0;
function want(what, id, who, answer) {
    var a = rule({id: id}, who);
    if (a !== answer) ++fails;
    say((a === answer ? "ok    " : "FAIL  ") + what + " -> " + a + (a === answer ? "" : " (want " + answer + ")"));
}
var eve = {user: "eve", local: false, active: false}, bob = {user: "bob", local: false, active: false}, seat = {user: "eve", local: true, active: true};
want("on screen: a USB disk", U + "filesystem-mount-other-seat", eve, "yes");
want("on screen: ejecting one", U + "eject-media-other-seat", eve, "yes");
want("on screen: a disk of the machine still asks", U + "filesystem-mount-system", eve, "auth_admin_keep");
want("away: polkit's own answer", U + "filesystem-mount-other-seat", bob, "-");
want("at a seat: polkit's own answer", U + "filesystem-mount-other-seat", seat, "-");
want("an action nobody knows", "org.example.thing-other-seat", eve, "-");
screen = ""; want("nobody on screen", U + "filesystem-mount-other-seat", eve, "-");
say(fails + " failed"); if (fails) throw new Error("failed");
JS
} >"$w/t.js"
"$js" "$w/t.js"
