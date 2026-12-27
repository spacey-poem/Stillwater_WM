#!/usr/bin/bash
# `stillwater-system-setup display try|on|off` in a container, systemd's tools stand-ins that log: what each leaves behind, and
# that `off` puts everything back. No root, nothing of this machine's touched.
#   system/display/tests/setup.sh        (podman)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
if [[ ${1:-} != inside ]]; then
    w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
    DESTDIR=$w/stage "$here/../install.sh" >/dev/null && cp "$here/setup.sh" "$w/" || exit 1
    img=localhost/stillwater-storage-test  # system/storage/tests/identity.sh's
    podman image exists $img || { echo "no $img: run system/userswitch/tests/daemon.sh first" >&2; exit 1; }
    podman run --rm --network=none --security-opt label=disable -v "$w:/w:ro" $img bash /w/setup.sh inside
    exit
fi
fails=0
want() { if [[ $3 == $2 ]]; then echo "ok    $1"; else echo "FAIL  $1 -> $3 (want $2)"; fails=$((fails + 1)); fi; }
cp -r /w/stage/usr/local/. /usr/local/
setup=/usr/local/libexec/stillwater/stillwater-system-setup
mkdir -p /usr/local/{bin,sbin,lib/stillwater,libexec/myshell} /etc/{myshell,pam.d,systemd/system}
mkdir -p /etc/gdm3; touch /tmp/calls; chmod 666 /tmp/calls; for t in systemctl udevadm journalctl fgconsole chvt relabel pgrep pkill; do
    printf '#!/bin/sh\necho "%s $*" >>/tmp/calls\n' $t >/usr/local/sbin/$t
done
cat >>/usr/local/sbin/systemctl <<'S'
case "$*" in
--version) echo "systemd 261 (test)" ;;
"is-active --quiet stillwater-display.service") [ -e /tmp/runs ]; exit ;;
"is-active --quiet"*) exit 0 ;;
is-active*) [ -e /tmp/runs ] && echo active || { echo inactive; exit 3; } ;;
"show -p MainPID"*) echo 1 ;;
"start stillwater-display.service") [ -e /tmp/broken ] && exit 1; [ -e /tmp/dies ] || touch /tmp/runs; echo 8 >/tmp/vt ;;
"stop stillwater-display.service") rm -f /tmp/runs ;;
esac
S
echo 'case "$*" in *stillwater-core*) [ -e /tmp/boot ]; exit ;; esac' >>/usr/local/sbin/pgrep
echo 'cat /tmp/vt 2>/dev/null || echo 2' >>/usr/local/sbin/fgconsole; echo 'echo $1 >/tmp/vt' >>/usr/local/sbin/chvt
chmod 755 /usr/local/sbin/*
state() { (cd /etc && find myshell pam.d stillwater gdm3 sddm.conf systemd/system 2>/dev/null | sort | while read -r f; do if [[ -L $f ]]; then echo "$f -> $(readlink "$f")"; elif [[ -f $f ]]; then md5sum "$f"; fi; done); }
printf 'primary = me\nusers =\n' >/etc/myshell/user-switch.conf
touch /etc/pam.d/myshell-switch
ln -s /lib/systemd/system/gdm3.service /etc/systemd/system/display-manager.service

out=$($setup display try 2>&1); want "nothing installed: refused, and why" "1 *missing: /usr/local/bin/stillwater-core*install.sh*" "$? $out"
want "no account made for it" "" "$(getent passwd stillwater)"
# As install.sh leaves them: root's, and the interface closed to readers.
mkdir -p /usr/local/lib/stillwater-core/bin
touch /usr/local/bin/stillwater-{core,person,interface} /usr/local/lib/stillwater-core/bin/stillwater-lock /usr/local/lib/stillwater/libstillwater-{relay,interface}.so
chmod 755 /usr/local/bin/stillwater-{core,person} /usr/local/lib/stillwater-core/bin/stillwater-lock; chmod 711 /usr/local/bin/stillwater-interface
echo old >/usr/local/libexec/myshell/myshell-userswitchd
out=$($setup display try 2>&1); want "an older helper: refused" "1 *older*" "$? $out"
echo 'PERSON %s: x' >/usr/local/libexec/myshell/myshell-userswitchd
before=$(state)
out=$($setup display try 2>&1); want "try" "0 *virtual terminal 8*F2 goes back*" "$? $out"
want "its account, a folder nobody else reads" "/bin/bash stillwater 700" "$(getent passwd stillwater | cut -d: -f7) $(stat -c '%U %a' /var/lib/stillwater-display)"
want "the helper knows it" "display = stillwater" "$(grep ^display /etc/myshell/user-switch.conf)"
want "the others' lines as they were" "primary = me users =" "$(grep -E '^(primary|users)' /etc/myshell/user-switch.conf | xargs)"
want "GDM stays the machine's" "*gdm3.service" "$(readlink /etc/systemd/system/display-manager.service)"
want "GDM isn't touched" "0" "$(grep -c gdm /tmp/calls)"
want "the helper started again" "1" "$(grep -c 'restart myshell-userswitch.service' /tmp/calls)"
$setup display try >/dev/null 2>&1; want "again: once in the config" "1" "$(grep -c ^display /etc/myshell/user-switch.conf)"
$setup display off >/dev/null 2>&1
rm -f /etc/pam.d/stillwater-display
want "off: all as before" "$before" "$(state)"
want "and stopped" "1" "$(grep -c 'stop stillwater-display.service' /tmp/calls)"

# At the start: the login manager signs its account in.
gdm=/etc/gdm3/custom.conf
printf '# GDM\n\n[daemon]\n#WaylandEnable=false\nAutomaticLogin = me\nAutomaticLoginEnable=True\nTimedLogin=me\n\n[security]\nAutomaticLogin=kept\n' >$gdm
before=$(state)
key() { awk -v s="[$2]" -v k="$3" '/^\[/{i=$0==s} i&&/^[^#]*=/{split($0,a,/ *= */); if(a[1]==k)v=a[2]} END{print v}' "$1"; }  # the last one counts, as for GDM
out=$($setup display on 2>&1); want "on, with GDM" "0 *at the next start: gdm starts Stillwater*display off*" "$? $out"
want "GDM signs its account in" "true stillwater" "$(key $gdm daemon AutomaticLoginEnable) $(key $gdm daemon AutomaticLogin)"
want "the rest of its file as it was" "me kept" "$(key $gdm daemon TimedLogin) $(key $gdm security AutomaticLogin)"
want "with its own session" "*stillwater-display --session" "$(grep ^Exec= /usr/share/wayland-sessions/stillwater-display.desktop)"
want "which GDM knows" "Session=stillwater-display" "$(grep ^Session /var/lib/AccountsService/users/stillwater)"
want "GDM stays the machine's" "*gdm3.service" "$(readlink /etc/systemd/system/display-manager.service)"
want "nobody can sign in as it" "!*" "$(getent shadow stillwater | cut -d: -f2)"
want "no sound server for it" "/dev/null" "$(readlink /var/lib/stillwater-display/.config/systemd/user/pipewire.socket)"
want "for Settings" "manager=gdm missing= running=no boots=yes" "$($setup display state | xargs)"
want "for Settings, no root" "manager=gdm*boots=yes" "$(runuser -u nobody -- $setup display state | xargs)"
out=$($setup autologin on 2>&1); want "the old automatic sign-in: not beside it" "1 *display off first*" "$? $out"
one=$(state); $setup display on >/dev/null 2>&1; want "on twice is on once" "$one" "$(state)"
echo '# mine' >>$gdm
$setup display off >/dev/null 2>&1
want "off keeps what was changed since" "# mine" "$(tail -1 $gdm)"
sed -i '$d' $gdm; rm -f /etc/pam.d/stillwater-display
want "off: all as before" "$before" "$(state)"
want "off: no session, no account file" "0" "$(ls /usr/share/wayland-sessions/stillwater-display.desktop /var/lib/AccountsService/users/stillwater 2>/dev/null | wc -l)"
touch /tmp/boot; $setup display on >/dev/null 2>&1; out=$($setup display off 2>&1)
want "off while it runs: until the restart" "*goes on until you restart*" "$out"
want "and people can still sign in there" "1" "$(grep -c '^display = stillwater' /etc/myshell/user-switch.conf)"
rm /tmp/boot; $setup display off >/dev/null 2>&1; rm -f /etc/pam.d/stillwater-display
want "off again: all as before" "$before" "$(state)"
rm $gdm; printf '[daemon]\nWaylandEnable=false\n' >$gdm; one=$(state)
out=$($setup display on 2>&1); want "GDM without Wayland: refused" "1 *WaylandEnable*" "$? $out"
want "and nothing changed" "$one" "$(state)"
ln -sfn /lib/systemd/system/sddm.service /etc/systemd/system/display-manager.service; one=$(state)
$setup display on >/dev/null 2>&1; want "on, with SDDM (no file yet)" "stillwater stillwater-display" "$(key /etc/sddm.conf Autologin User) $(key /etc/sddm.conf Autologin Session)"
$setup display off >/dev/null 2>&1; rm -f /etc/pam.d/stillwater-display
want "off: its file gone again" "$one" "$(state)"
printf '[Autologin]\nUser=me\nSession=plasma\n[Theme]\nCurrent=x\n' >/etc/sddm.conf; one=$(state)
$setup display on >/dev/null 2>&1; want "on, with SDDM (its own autologin set aside)" "stillwater x" "$(key /etc/sddm.conf Autologin User) $(key /etc/sddm.conf Theme Current)"
$setup display off >/dev/null 2>&1; rm -f /etc/pam.d/stillwater-display
want "off: as before" "$one" "$(state)"
ln -sfn /lib/systemd/system/lightdm.service /etc/systemd/system/display-manager.service; one=$(state)
out=$($setup display on 2>&1); want "another login manager: refused" "1 *lightdm*Nothing was changed*" "$? $out"
want "and nothing was" "$one" "$(state)"
ln -sfn /lib/systemd/system/gdm3.service /etc/systemd/system/display-manager.service; rm $gdm /etc/sddm.conf

# The session GDM starts: again after a crash, five times at most; a clean end is an end.
start=/usr/local/libexec/stillwater/stillwater-display
rm -f /tmp/calls; for t in systemd-cat busctl loginctl chrt; do printf '#!/bin/sh\nexit 1\n' >/usr/local/sbin/$t; done
printf '#!/bin/sh\nshift 2; exec "$@"\n' >/usr/local/sbin/systemd-cat; chmod 755 /usr/local/sbin/*
core() { printf '#!/bin/sh\necho "$STILLWATER_DISPLAY $*" >>/tmp/core.log\n%s\n' "$1" >/usr/local/bin/stillwater-core; chmod 755 /usr/local/bin/stillwater-core; rm -f /tmp/core.log; }
as() { runuser -u stillwater -- "$@"; }
core 'exit 3'; as $start --session >/dev/null 2>&1; want "crashing: five times, then GDM's screen" "3 5" "$? $(wc -l </tmp/core.log)"
want "as the display, with the relay" "1 --tty --plugin */libstillwater-relay.so" "$(tail -1 /tmp/core.log)"
core 'exit 0'; as $start --session >/dev/null 2>&1; want "ended: ended" "0 1" "$? $(wc -l </tmp/core.log)"
pids() { for p in /proc/[0-9]*; do [[ $(tr '\0' ' ' <$p/cmdline 2>/dev/null) == $1 ]] && echo "${p#/proc/}"; done; }
core 'exec sleep 30'; as $start --session >/dev/null 2>&1 & sleep 1.5
want "it runs" "1" "$(pids 'sleep 30 ' | wc -l)"
kill -TERM $(pids '/bin/bash */stillwater-display --session '); sleep 0.7
want "told to end: the core goes too" "0 0" "$(pids 'sleep 30 ' | wc -l) $(pids '*stillwater-display --session ' | wc -l)"
core 'exit 0'; $start --session >/dev/null 2>&1; want "for another account: refused" "78" "$?"

helper() { printf '#!/bin/sh\necho "helper $*" >>/tmp/calls\nexit %s\n# PERSON %%s\n' $1 >/usr/local/libexec/myshell/myshell-userswitchd; chmod 755 /usr/local/libexec/myshell/myshell-userswitchd; }
want "by its name, too" "*running*" "$(stillwater-system-setup display state | xargs)"
helper 0; : >/tmp/calls
out=$($setup display restart 2>&1); want "restart: not running, said" "1 *isn't running*" "$? $out"
touch /tmp/boot; out=$($setup display restart 2>&1); want "restart: the helper is told, then the core ends" "0 helper --restarting pkill -KILL -u stillwater -x stillwater-core" "$? $(grep -E '^(helper|pkill)' /tmp/calls | xargs)"
helper 1; : >/tmp/calls; out=$($setup display restart 2>&1); want "restart: an older helper: nothing is ended" "1 *nothing was ended*" "$? $out"
helper 0; chmod 600 /usr/local/bin/stillwater-person; out=$($setup display restart 2>&1); want "restart: what can't start: nothing is ended" "1 *nothing was ended* 0" "$? $out $(grep -c pkill /tmp/calls)"
chmod 755 /usr/local/bin/stillwater-person; rm /tmp/boot

touch /tmp/broken; : >/tmp/calls
$setup display try >/dev/null 2>&1; want "it doesn't start: said" "1" "$?"
want "with its log" "1" "$(grep -c journalctl /tmp/calls)"
rm /tmp/broken; touch /tmp/dies; : >/tmp/calls; echo 2 >/tmp/vt
out=$($setup display try 2>&1); want "it ends at once: said, not \"it is on terminal 8\"" "1 *didn't start*" "$? $out"
want "and back to the terminal it was started from" "2" "$(cat /tmp/vt)"
rm /tmp/dies; $setup display try >/dev/null 2>&1; rm -f /tmp/runs; $setup display back
want "it ends for good later: back too" "2" "$(cat /tmp/vt)"
want "which its unit asks for" "stillwater-display-back.service" "$(sed -n 's/^OnFailure=//p' /usr/local/lib/systemd/system/stillwater-display.service)"
echo 3 >/tmp/vt; $setup display back; want "not away from where the person went since" "3" "$(cat /tmp/vt)"
chmod 750 /usr/local/bin/stillwater-interface; : >/tmp/calls
out=$($setup display try 2>&1); want "a program its account can't run: refused, and which" "1 *can't run*stillwater-interface*nothing was changed on the screen*" "$? $out"
want "before anything is started" "0" "$(grep -c 'start stillwater-display.service' /tmp/calls)"
echo "$fails failed"; exit $((fails > 0))
