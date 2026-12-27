#!/usr/bin/bash
# What myshell-userswitchd does for the primary account's programs, in a container: the token a
# password gives and what's refused without it, autologin root's alone, and START's sockets while
# the account being signed in swaps links under them; the lock PINs (who may, how often) and clients
# that connect and say nothing. The real daemon and PAM; systemd's tools are
# stand-ins. No root, nothing of this machine's touched.
#   system/userswitch/tests/daemon.sh          (podman; DAEMON=<binary>: another build)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
root=$(readlink -f "$here/../../..")
if [[ ${1:-} != inside ]]; then
    b=$root/build/system
    [[ -n ${DAEMON:-} ]] || { cmake -S "$root/system" -B "$b" >/dev/null && cmake --build "$b" --target myshell-userswitchd >/dev/null || exit 1; }
    w=$(mktemp -d); chmod 755 "$w"  # (the accounts inside run what is in it)
    trap 'rm -rf "$w"' EXIT
    cp "${DAEMON:-$b/myshell-userswitchd}" "$w/myshell-userswitchd"
    cp "$here/daemon.sh" "$w/"
    gcc -O1 -Wall "$here/ask.c" -o "$w/ask" || exit 1
    img=localhost/stillwater-storage-test  # system/storage/tests/identity.sh's
    podman image exists $img || printf 'FROM registry.fedoraproject.org/fedora:%s\nRUN dnf -y install systemd util-linux && dnf clean all\n' \
        "${FEDORA:-45}" | podman build -q -t $img - >/dev/null || exit 1
    podman run --rm --network=none --security-opt label=disable --cap-add SYS_PTRACE -v "$w:/w:ro" -v /dev/full:/dev/video0 $img bash /w/daemon.sh inside
    exit
fi

fails=0
want() {  # WHAT PATTERN OUTPUT
    if [[ $3 == $2 ]]; then echo "ok    $1 -> $3"; else echo "FAIL  $1 -> $3 (want $2)"; fails=$((fails + 1)); fi
}
ask() { setpriv --reuid=me --regid=me --clear-groups /w/ask "$1" 2>&1; }

useradd me; useradd bob; useradd eve
printf 'bob:right horse\nme:my own pass\n' | chpasswd 2>/dev/null
for u in bob; do install -d -m 700 -o $u -g $u /run/user/$(id -u $u); done
mkdir -p /etc/myshell /etc/gdm
printf 'primary = me\nusers = bob\n' >/etc/myshell/user-switch.conf
printf '[daemon]\n' >/etc/gdm/custom.conf
printf 'auth required pam_unix.so\naccount required pam_unix.so\nsession required pam_permit.so\n' >/etc/pam.d/myshell-switch
mkdir /stub
for t in systemctl systemd-run setfacl; do printf '#!/bin/sh\nexit 0\n' >/stub/$t; chmod 755 /stub/$t; done
MYSHELL_AGAIN_SECONDS=2 PATH=/stub:$PATH /w/myshell-userswitchd 2>/tmp/log & daemon=$!
for _ in $(seq 50); do [[ -S /run/myshell/user-switch.sock ]] && break; sleep 0.1; done

echo "-- the token"
want "START before any password" "ERR locked" "$(ask 'START bob')"
want "a wrong password" "ERR auth" "$(ask 'UNLOCK bob wrong')"
t=$(ask 'UNLOCK bob right horse')
want "the right one" "OK ????????????????????????????????" "$t"
t=${t#OK }
[[ -n $t && $t != OK ]] || t=none
want "again, the session open: the same" "OK $t" "$(ask 'UNLOCK bob right horse')"
for c in START GRANT USERBUS SETTINGSD; do
    want "$c without it" "ERR token" "$(ask "$c bob")"
    want "$c with a wrong one" "ERR token" "$(ask "$c bob 00000000000000000000000000000000")"
done
want "LAUNCH without it" "ERR token" "$(ask 'LAUNCH bob /usr/bin/id')"
want "LAUNCH with it" "OK" "$(ask "LAUNCH bob $t /usr/bin/id")"
want "START with it" "OK wayland-myshell fds=2" "$(ask "START bob $t")"
want "another account asks" "ERR denied" "$(setpriv --reuid=eve --regid=eve --clear-groups /w/ask "START bob $t")"
want "it isn't logged" "0" "$(grep -c "$t" /tmp/log)"

echo "-- START's sockets"
d=/run/user/$(id -u bob)
want "theirs, for them only" "bob 700" "$(stat -c '%U %a' $d/wayland-myshell)"
echo secret >/root/victim; chmod 600 /root/victim
for s in wayland-myshell myshell-wm.sock; do
    setpriv --reuid=bob --regid=bob --clear-groups /w/ask race $d/$s /root/victim & racers="${racers:-} $!"
done
for _ in $(seq 400); do ask "START bob $t" >/dev/null; done
kill $racers; wait $racers 2>/dev/null
want "a link under them: root's file is as it was" "root 600" "$(stat -c '%U %a' /root/victim)"
rm -f $d/wayland-myshell $d/myshell-wm.sock
want "START again" "OK wayland-myshell fds=2" "$(ask "START bob $t")"

echo "-- autologin"
want "the primary account may ask" "OK off" "$(ask 'AUTOLOGIN ?')"
want "but not change it" "ERR denied" "$(ask 'AUTOLOGIN on')"
/w/myshell-userswitchd --autologin on
want "root's tool does" "OK on" "$(ask 'AUTOLOGIN ?')"
/w/myshell-userswitchd --autologin off
want "and back" "off" "$(/w/myshell-userswitchd --autologin status)"

echo "-- the lock PIN"
want "none yet" "OK 0 3" "$(ask 'PIN me ?')"
want "not without the password" "ERR auth" "$(ask 'PIN me SET 4821 wrong')"
want "too short" "ERR usage" "$(ask 'PIN me SET 48 my own pass')"
want "with it" "OK" "$(ask 'PIN me SET 4821 my own pass')"
want "its length and tries" "OK 4 3" "$(ask 'PIN me ?')"
want "nobody else reads the file" "root 600 root 700" "$(stat -c '%U %a' /var/lib/stillwater-pins/$(id -u me) /var/lib/stillwater-pins | xargs)"
want "right" "OK" "$(ask 'PIN me CHECK 4821')"
want "wrong" "ERR auth" "$(ask 'PIN me CHECK 0000')"
want "right again: from the start" "OK" "$(ask 'PIN me CHECK 4821')"
for p in 0001 0002 0003; do want "guess $p" "ERR auth" "$(ask "PIN me CHECK $p")"; done
want "no more, the right one too" "ERR password" "$(ask 'PIN me CHECK 4821')"
want "a wrong password changes nothing" "ERR auth" "$(ask 'PIN me ALLOW nope')"
want "the right one does" "OK" "$(ask 'PIN me ALLOW my own pass')"
want "and the PIN is back" "OK" "$(ask 'PIN me CHECK 4821')"
want "a switchable account's" "OK 0 3" "$(ask 'PIN bob ?')"
want "nobody else's" "ERR unknown-user" "$(ask 'PIN root ?')"
want "a stranger asks" "ERR denied" "$(setpriv --reuid=eve --regid=eve --clear-groups /w/ask 'PIN me CHECK 4821')"
want "cleared" "OK 0 3" "$(ask 'PIN me CLEAR' >/dev/null; ask 'PIN me ?')"

echo "-- a display of its own account (PERSON)"
sleepers() { local p; for p in /proc/[0-9]*; do [[ $(cat $p/comm 2>/dev/null) == sleep && $(stat -c %U $p 2>/dev/null) == "$1" ]] && echo "${p#/proc/}"; done; }  # (no pgrep here)
as() { setpriv --reuid=$1 --regid=$1 --clear-groups /w/ask "$2" 2>&1; }
useradd -r shown
want "nobody's yet" "ERR denied" "$(as shown LIST)"
printf 'display = shown\n' >>/etc/myshell/user-switch.conf
# loginctl: bob has another desktop while /tmp/desktop exists. The session script says who and where it is.
cat >/stub/loginctl <<'S'
#!/bin/sh
case "$1 $3" in
"show-user --property=Sessions") [ -e /tmp/desktop ] && echo 7; exit 0 ;;
"show-session --property=Type") printf 'Type=wayland\nState=active\nLeader=1\n'; exit 0 ;;
esac
exit 1
S
cat >/usr/local/bin/stillwater-session <<'S'
#!/bin/sh
{ id -un; id -Gn; echo "$1"; pwd; readlink /proc/self/fd/3 | cut -d: -f1; ls /proc/self/fd | tr '\n' ' '; echo; env; } >/tmp/person.$(id -un)
exec sleep 300
S
chmod 755 /stub/loginctl /usr/local/bin/stillwater-session; chmod 1777 /tmp
want "who signs in there: every person" "me bob eve" "$(setpriv --reuid=shown --regid=shown --clear-groups /w/ask LIST-all 2>&1 | sed -n 's/^USER \([a-z]*\) .*/\1/p' | xargs)"
want "before a password" "ERR locked" "$(as shown 'PERSON eve')"
printf 'eve:pass of eve\n' | chpasswd 2>/dev/null
e=$(as shown 'UNLOCK eve pass of eve'); e=${e#OK }
want "without the token" "ERR token" "$(as shown "PERSON eve 00000000000000000000000000000000")"
want "a compositor that is somebody's session may not" "ERR *" "$(ask "PERSON eve $e")"
touch /tmp/desktop
want "a desktop elsewhere" "ERR elsewhere" "$(as shown "PERSON eve $e")"
want "that session is closed again" "ERR locked" "$(as shown "PERSON eve $e")"
rm /tmp/desktop
e=$(as shown 'UNLOCK eve pass of eve'); e=${e#OK }
# Two devices as udev marks them (a plain file, and /dev/full for a camera: no real ones in here), and what is run about them.
mkdir -p /run/udev/tags/stillwater-person /dev/char /dev/snd; : >/dev/snd/pcmC0D0p; : >/dev/video0
ln -sf ../snd/pcmC0D0p /dev/char/116:2; ln -sf ../video0 /dev/char/81:0
touch /run/udev/tags/stillwater-person/{c116:2,c81:0,+sound:card0}
for t in setfacl systemctl; do printf '#!/bin/sh\necho "%s $*" >>/tmp/did\n' $t >/stub/$t; done
did() { sleep 0.4; grep -F "$1" /tmp/did 2>/dev/null | sort -u | sed "s/ --quiet//; s/--machine=//; s/@.host//" | paste -sd'|'; rm -f /tmp/did; }
E=$(id -u eve) B=$(id -u bob); nodes="-- /dev/snd/pcmC0D0p /dev/video0"
want "on screen without a session" "ERR denied" "$(as shown "ONSCREEN eve $e")"
want "with it" "OK fds=1" "$(as shown "PERSON eve $e")"
sleep 0.5
want "runs as them, told so" "eve eve --person" "$(sed -n 1,3p /tmp/person.eve | xargs)"
want "in their home, the socket at 3, nothing else" "/home/eve socket 0 1 2 3 *" "$(sed -n 4,6p /tmp/person.eve | xargs)"
want "their environment, none of the daemon's" "HOME=/home/eve USER=eve" "$(grep -E '^(HOME|USER|LISTEN_.*|INVOCATION_ID)=' /tmp/person.eve | sort | xargs)"
want "on screen" "eve" "$(cat /run/myshell/on-screen)"
one=$(sleepers eve)
want "again: the one before ends" "OK fds=1" "$(as shown "PERSON eve $e")"
sleep 0.3
want "one is left, another" "1 different" "$(sleepers eve | wc -l) $([[ $(sleepers eve) != "$one" ]] && echo different)"

echo "-- whose the devices are"
want "sound and camera are hers" "$E" "$(cat /run/myshell/devices)"
want "by access list" "setfacl -m u:$E:rw $nodes" "$(did setfacl)"
b=$(as shown 'UNLOCK bob right horse'); b=${b#OK }
as shown "PERSON bob $b" >/dev/null
want "the next one signs in: his, no longer hers" "setfacl -x u:$E -m u:$B:rw $nodes" "$(grep -F setfacl /tmp/did | head -1)"
sleep 0.3
want "her WirePlumber stops, his starts" "systemctl --user eve --runtime --now mask wireplumber.service|systemctl --user bob --runtime restart wireplumber.service|systemctl --user bob --runtime unmask wireplumber.service" "$(did wireplumber | tr '|' '\n' | sort -k3,3r -k5 | paste -sd'|')"
want "his may have Bluetooth: no seat asked for" $'bob\nEnvironment=XDG_CONFIG_DIRS=/usr/local/share/stillwater-core/person:/etc/xdg' "$(cd /run/user/$B/systemd/user/wireplumber.service.d && stat -c %U 50-stillwater-person.conf && grep Env 50-stillwater-person.conf)"
want "to the login screen: nothing moves" "OK $B" "$(as shown 'ONSCREEN -') $(cat /run/myshell/devices)"
want "nobody for polkit" "" "$(cat /run/myshell/on-screen)"; did x >/dev/null
want "without the token" "ERR token" "$(as shown "ONSCREEN eve $b")"
setpriv --reuid=bob --regid=bob --clear-groups sleep 305 3</dev/video0 & films=$!
setpriv --reuid=bob --regid=bob --clear-groups sleep 305 & other=$!
want "back to her" "OK $E eve" "$(as shown "ONSCREEN eve $e") $(cat /run/myshell/devices /run/myshell/on-screen | xargs)"
want "hers again" "setfacl -x u:$B -m u:$E:rw $nodes" "$(did setfacl)"
gone() { local i; for i in $(seq "$2"); do [[ $(cat /proc/$1/comm 2>/dev/null) == sleep ]] || { echo gone; return; }; sleep 0.1; done; echo runs; }
want "his program that films on: a moment to let go" "runs" "$(gone $films 10)"
want "then it is ended" "gone" "$(gone $films 30)"
want "his others aren't" "runs" "$(gone $other 1)"
want "and the log says so" "1" "$(grep -c 'ending sleep .* /dev/video0' /tmp/log)"
kill $other
want "not by who is no display" "ERR *" "$(ask "ONSCREEN eve $e")"
PATH=/stub:$PATH /w/myshell-userswitchd --device /dev/video0
want "one plugged in" "setfacl -m u:$E:rw -- /dev/video0" "$(did setfacl)"
want "he signs out" "OK $E" "$(as shown "LOGOUT bob") $(cat /run/myshell/devices)"; did x >/dev/null
want "their own lock may ask for its PIN" "OK 0 3" "$(as eve 'PIN eve ?')"
want "not for another's" "ERR unknown-user" "$(as eve 'PIN bob ?')"
want "nor anything else" "ERR denied" "$(as eve "UNLOCK bob right horse")"
want "nor for a token's worth" "ERR denied" "$(as eve "PERSON eve $e")"
want "signed out" "OK" "$(as shown 'LOGOUT eve')"
want "their process went" "0" "$(sleepers eve | wc -l)"
want "the devices are nobody's" "setfacl -x u:$E $nodes |" "$(did setfacl) |$(cat /run/myshell/devices)"
PATH=/stub:$PATH /w/myshell-userswitchd --device /dev/video0
want "nor is one plugged in" "" "$(did setfacl)"
want "nobody on screen" "" "$(cat /run/myshell/on-screen)"
want "the token isn't logged" "0" "$(grep -c "$e" /tmp/log)"
want "the other compositor's people are as they were" "bob" "$(/w/ask LIST-all 2>&1 >/dev/null; setpriv --reuid=me --regid=me --clear-groups /w/ask LIST-all | sed -n 's/^USER \([a-z]*\) .*/\1/p' | xargs)"

echo "-- a core that goes, and the next (AGAIN)"
printf '#!/bin/sh\nexec /w/ask person /srv/again.$(id -un)\n' >/usr/local/bin/stillwater-session
printf 'eve:pass of eve\n' | chpasswd 2>/dev/null
persons() { local p; for p in /proc/[0-9]*; do [[ $(tr '\0' ' ' <$p/cmdline 2>/dev/null) == "/w/ask person /srv/again.$1 " ]] && echo "${p#/proc/}"; done; }
core() { setpriv --reuid=shown --regid=shown --clear-groups /w/ask stay "$1" >/tmp/core & core=$!; sleep 0.4; }
again() { : >/srv/again.$1; chmod 666 /srv/again.$1; kill -USR1 "$(persons $1)"; sleep "${2:-0.5}"; paste -sd' ' /srv/again.$1; }
for u in eve bob; do : >/srv/again.$u; chmod 666 /srv/again.$u; done
e=$(as shown 'UNLOCK eve pass of eve'); e=${e#OK }; b=$(as shown 'UNLOCK bob right horse'); b=${b#OK }
as shown "PERSON eve $e" >/dev/null
core "PERSON bob $b"
want "two are in" "OK fds=1" "$(cat /tmp/core)"
hers=$(persons eve)
want "the core lives: no" "ERR core" "$(again eve 2.6)"
want "nobody else of theirs may ask" "ERR denied" "$(as eve AGAIN)"
want "nor of another account" "ERR denied" "$(as shown AGAIN)"
kill -9 $core; wait $core 2>/dev/null; sleep 0.2
want "it went: hers waits" "OK fds=1" "$(again eve)"
want "his too: it is one core" "OK fds=1" "$(again bob)"
want "nobody is on screen" "" "$(cat /run/myshell/on-screen)"
want "the next core, without her token" "ERR token" "$(as shown 'PERSON eve 00000000000000000000000000000000')"
core "PERSON eve $e"
want "with it: what waited" "OK fds=1" "$(cat /tmp/core)"
want "the same process" "$hers" "$(persons eve)"
want "she is on screen" "eve" "$(cat /run/myshell/on-screen)"
want "restarted on purpose: root alone says so" "ERR denied" "$(as shown RESTARTING)"
for n in 1 2 3; do
    /w/myshell-userswitchd --restarting; rc=$?
    kill -9 $core; wait $core 2>/dev/null; sleep 0.2
    want "restarted ($n): that doesn't count" "0 OK fds=1" "$rc $(again eve)"
    want "she is signed in, says the list" "1" "$(as shown LIST-all | sed -n 's/^USER eve [0-9]* \([01]\).*/\1/p')"
    core "PERSON eve $e"
done
sleep 3
want "his waits on while a core lives" "OK fds=1" "$(paste -sd' ' /srv/again.bob)"
kill -9 $core; wait $core 2>/dev/null; sleep 0.2
want "that one went too: hers isn't kept" "ERR enough" "$(again eve)"
sleep 7.5
want "and no core comes for his" "OK fds=1 closed" "$(paste -sd' ' /srv/again.bob)"
want "nor is it asked for again" "ERR enough" "$(again bob)"
as shown 'LOGOUT eve' >/dev/null; as shown 'LOGOUT bob' >/dev/null
want "both signed out" "" "$(persons eve; persons bob)"

echo "-- clients that say nothing"
quick() { local t0=${EPOCHREALTIME/./}; ask 'AUTOLOGIN ?' >/dev/null; (((${EPOCHREALTIME/./} - t0) < 1000000)) && echo quick || echo slow; }
setpriv --reuid=eve --regid=eve --clear-groups /w/ask hold 40 /run/myshell/user-switch.sock & holders=$!
setpriv --reuid=me --regid=me --clear-groups /w/ask hold 40 /run/myshell/user-switch.sock & holders="$holders $!"
sleep 0.5
want "40 of a stranger's and 40 of its own: still answers" "quick" "$(quick)"
kill $holders; wait $holders 2>/dev/null

echo "-- signed out"
want "LOGOUT" "OK" "$(ask 'LOGOUT bob')"
want "its token is dead" "ERR locked" "$(ask "START bob $t")"
want "the next one is another" "different" "$([[ $(ask 'UNLOCK bob right horse') != "OK $t" ]] && echo different)"
kill $daemon
echo "$fails failed"; exit $((fails > 0))
