#!/usr/bin/env bash
# No root, nothing on the machine changes: stages system/input, asks udevadm what the rules would do
# to this machine's devices beside the rules of its packages, and runs `keyboards on|off` in a
# namespace of its own over an empty /etc/udev/rules.d.
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
bad=0
check() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1"; bad=1; fi; }
DESTDIR=$t/stage PREFIX=/usr/local "$here/install.sh" >/dev/null
rules=$t/stage/usr/local/lib/udev/rules.d data=$t/stage/usr/local/share/stillwater/system
mkdir "$t/on"; cp "$rules"/*.rules "$data/72-stillwater-keyboards.rules" "$t/on"
check staged '[[ -f $rules/72-stillwater-input.rules && ! -e $rules/72-stillwater-keyboards.rules ]]'
check syntax 'udevadm verify "$t"/on/*.rules >/dev/null 2>&1'
node() { # RULES-DIR SYSPATH: "group mode uaccess?"
    udevadm test --action=add --json=short -D "$1" "$2" 2>/dev/null | tail -n 1 | python3 -c '
import json, sys
j = json.load(sys.stdin); n = j.get("node", {})
print(n.get("owner", {}).get("groupName", "root"), n.get("mode", "-"), "uaccess" if "uaccess" in j.get("currentTags", []) else "-")'
}
[[ -d /sys/class/misc/uhid ]] && check uhid '[[ $(node "$rules" /sys/class/misc/uhid) == "root 0600 -" ]]'
mkdir "$t/none"
for e in /sys/class/input/event*; do
    p=$(udevadm info -q property "$e")
    if grep -q '^ID_INPUT_KEYBOARD=1' <<<"$p"; then
        check "keyboard-$(basename "$e")" '[[ $(node "$t/on" $e) == "input 0660 -" ]]'
    else
        check "untouched-$(basename "$e")" '[[ $(node "$t/on" $e) == $(node "$t/none" $e) ]]'
    fi
done
for u in /sys/bus/usb/devices/*; do
    [[ $u == *:* ]] && continue
    if udevadm info -q property "$u" | grep -q '^ID_USB_INTERFACES=.*:030101:'; then
        check "usb-$(basename "$u")" '[[ $(node "$t/on" $u) == "root 0644 -" ]]'
        echo "ATTRS{idVendor}==\"$(<"$u/idVendor")\", ATTRS{idProduct}==\"$(<"$u/idProduct")\", ENV{STILLWATER_KEYBOARD_OPEN}=\"1\"" >"$t/on/71-open.rules"
        check "exception-$(basename "$u")" '[[ $(node "$t/on" $u) == $(node "$t/none" $u) ]]'
        rm "$t/on/71-open.rules"
    fi
done
mkdir "$t/etc"
setup() { unshare -rm bash -c 'mount --bind "$1" /etc/udev/rules.d && exec "$2" keyboards "$3"' _ "$t/etc" "$t/stage/usr/local/libexec/stillwater/stillwater-system-setup" "$1"; }
if unshare -rm true 2>/dev/null; then
    check default-off 'setup status | grep -q "as their vendors"'
    check on 'setup on | grep -q "kept from" && cmp -s "$t/etc/72-stillwater-keyboards.rules" "$data/72-stillwater-keyboards.rules"'
    check off 'setup off | grep -q "as their vendors" && [[ -z $(ls -A "$t/etc") ]]'
else
    echo "SKIP keyboards on|off (no user namespaces here)"
fi
exit $bad
