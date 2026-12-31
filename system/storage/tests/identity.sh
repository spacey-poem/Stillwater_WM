#!/usr/bin/bash
# Who may open app storage (docs/storage.md "Who can reach a space"): the daemon, the setgid
# stillwater-storage-pass and the client code of stillwater-app and Files, installed in a container as
# system/storage/install.sh does it, and every way round them that is known. No root, nothing of this
# machine's touched; no encrypted image is made (no dm-crypt in a container: system/storage/test.sh).
#   system/storage/tests/identity.sh      (podman)
set -uo pipefail
here=$(dirname "$(readlink -f "$0")")
root=$(readlink -f "$here/../../..")
b=$root/build/system
if [[ ${1:-} != inside ]]; then
    cmake -S "$root/system" -B "$b" >/dev/null && cmake --build "$b" --target stillwater-storaged stillwater-storage stillwater-storage-pass >/dev/null || exit 1
    w=$(mktemp -d)
    trap 'rm -rf "$w"' EXIT
    cp "$b"/{stillwater-storaged,stillwater-storage,stillwater-storage-pass} "$root/system/storage/stillwater-storage.sysusers" "$here/identity.sh" "$w/"
    g++ -std=c++20 -O1 -static-libstdc++ -static-libgcc -I"$root/libs/plugins" "$here/fake_app.cpp" "$root/libs/plugins/plugins/storage_client.cpp" "$root/libs/plugins/plugins/sealed_settings.cpp" -o "$w/fake_app" &&
        gcc -O1 "$here/attacks.c" -o "$w/attacks" && gcc -O1 -shared -fPIC "$here/attacks.c" -o "$w/attacks.so" &&
        gcc -O1 "$root/system/userswitch/tests/ask.c" -o "$w/ask" || exit 1
    split=${SPLIT_DIR:-$root/build/split}
    if [[ -x $split/stillwater-interface ]]; then  # with the graphics libraries it is linked with: the image has none
        cp "$split/stillwater-interface" "$w/interface-process"; mkdir "$w/lib"
        ldd "$split/stillwater-interface" | awk '$3 ~ /^\// && $1 !~ /^(libc|libm|libpthread|libdl|librt)\.so/ {print $3}' | xargs -I{} cp -L {} "$w/lib/"
        gcc -O1 -shared -fPIC "$here/says_pass.c" -o "$w/says_pass.so" || exit 1
    fi
    argon=$(ldconfig -p | awk '/libargon2\.so\.1 .*x86-64/ {print $NF; exit}')  # (the image has none)
    [[ -n $argon ]] && cp -L "$argon" "$w/libargon2.so.1" || { echo "no libargon2 here: a person's key can't be made" >&2; exit 1; }
    img=localhost/stillwater-storage-test
    podman image exists $img || printf 'FROM registry.fedoraproject.org/fedora:%s\nRUN dnf -y install systemd util-linux && dnf clean all\n' \
        "${FEDORA:-45}" | podman build -q -t $img - >/dev/null || exit 1
    podman run --rm --cap-add=ALL --security-opt label=disable --security-opt seccomp=unconfined -v "$w:/w:ro" $img bash /w/identity.sh inside
    exit
fi

fails=0
sock=/run/stillwater-storaged.sock
interface=/usr/local/bin/stillwater-interface
app=/usr/local/bin/stillwater-app files=/usr/local/bin/stillwater-files-neo pass=/usr/local/libexec/stillwater/stillwater-storage-pass
as() { setpriv --reuid=u --regid=u --clear-groups env HOME=/home/u "$@" 2>&1; }
want() {  # WHAT PATTERN OUTPUT
    if [[ $3 == $2 ]]; then echo "ok    $1 -> ${3//$'\n'/ | }"; else echo "FAIL  $1 -> $3 (want $2)"; fails=$((fails + 1)); fi
}
running() { setpriv --reuid=u --regid=u --clear-groups "$@" >/dev/null 2>&1 & pid=$!; sleep 0.5; }  # its pid: every exec keeps it
no='*ERR only the system*'

useradd -m u; useradd -m other
install -D -m 755 /w/stillwater-storage-pass $pass
install -m 711 /w/fake_app $app; install -m 711 /w/fake_app $files; install -m 711 /w/fake_app $interface
install -m 755 /w/libargon2.so.1 /usr/lib64/; ldconfig; install -m 711 /w/fake_app /usr/local/lib/another-program
install -m 755 /w/attacks /w/attacks.so /w/stillwater-storage /usr/local/lib/
systemd-sysusers /w/stillwater-storage.sysusers
start() { /w/stillwater-storaged 2>>/tmp/log & daemon=$!; for _ in $(seq 50); do [[ -S $sock ]] && as /usr/local/lib/stillwater-storage status | grep -q OK && return; sleep 0.1; done; }
start

want "before the group is set: no storage" "only the system*" "$(as $app list)"
chown root:stillwater-storage $pass; chmod 2755 $pass

echo "-- the two programs"
want "stillwater-app" "OK" "$(as $app list)"
want "Files" "OK" "$(as $files list)"
want "its group is gone again" "u" "$(running $app sleep 2; for g in $(sed -n 's/^Gid://p' /proc/$pid/status); do getent group $g | cut -d: -f1; done | sort -u | xargs)"
want "its environment is clean" "" "$(as LD_AUDIT=/x LD_LIBRARY_PATH=/x GCONV_PATH=/x STILLWATER_STORAGE_DIR=/tmp/x STILLWATER_STORAGED_SOCKET=/tmp/y LIBVA_DRIVER_NAME=../../tmp/e $app env | grep -E 'LD_|GCONV|STILLWATER|LIBVA')"
want "the rest of it stays" "*GTK_THEME=Dark*LIBVA_DRIVER_NAME=iHD*" "$(as GTK_THEME=Dark LIBVA_DRIVER_NAME=iHD $app env | sort)"
as $app sleep 3 >/tmp/across & sleep 0.5
kill $daemon; wait $daemon 2>/dev/null; rm -f $sock; start; sleep 3
want "a pass outlives a restart of the daemon" "OK" "$(cat /tmp/across)"

echo "-- another account's connections that say nothing"
setpriv --reuid=other --regid=other --clear-groups /w/ask hold 40 $sock & holder=$!
sleep 0.5; t0=${EPOCHREALTIME/./}
want "are no wait for ours" "OK" "$(as $app list)"
want "at all" "quick" "$( (((${EPOCHREALTIME/./} - t0) < 1000000)) && echo quick || echo slow)"
kill $holder; wait $holder 2>/dev/null

echo "-- other programs"
A=/usr/local/lib/attacks
want "asking for a pass" "pass: ERR not allowed*" "$(as $A pass $sock)"
want "asking with no pass" "ERR only*" "$(as /usr/local/lib/stillwater-storage list)"
want "connect, then become stillwater-app" "$no" "$(as $A handover $sock $app)"
want "connect, then become the pass program" "$no" "$(as $A handover $sock $pass app)"
for how in LD_PRELOAD LD_AUDIT; do
    # Into the program as first started, and into the pass program itself
    want "$how" "$no" "$(as ATTACK_HOW=$how ATTACK_SOCK=$sock $how=$A.so $app list)"
    want "$how, the evidence wiped" "$no" "$(as ATTACK_WIPE=1 ATTACK_HOW=$how ATTACK_SOCK=$sock $how=$A.so $app list)"
    want "$how on the pass program: ignored" "*OK" "$(as ATTACK_HOW=$how ATTACK_SOCK=$sock $how=$A.so $pass app list)"
done
mkdir -p /tmp/lib; cp $A.so /tmp/lib/libc.so.6; cp $A.so /tmp/lib/libm.so.6; chmod -R a+rX /tmp/lib
want "LD_LIBRARY_PATH on the pass program: ignored" "*OK" "$(as ATTACK_HOW=path ATTACK_SOCK=$sock LD_LIBRARY_PATH=/tmp/lib $pass app list)"
want "started under a tracer" "only the system*" "$(as $A trace $app)"
want "the pass program under a tracer" "*only the system*" "$(as $A trace $pass app)"
running $app sleep 4
want "looking into it while it runs" "peek: ERR refused (Operation not permitted)" "$(as $A peek $pid)"
running sleep 4
want "(an ordinary program can be looked into)" "*opened environ*opened maps*" "$(as $A peek $pid)"
want "a made-up pass" "only the system*" "$(as bash -c "exec 9< <(printf 'app:%0128d' 0); STILLWATER_STORAGE_PASS_FD=9 exec $app list")"
want "the root of a user namespace" "only the system*" "$(as unshare -Ur $app list)"
want "with no_new_privs" "only the system*" "$(setpriv --reuid=u --regid=u --clear-groups --no-new-privs $app list 2>&1)"
want "a copy of the pass program" "only the system*" "$(as bash -c "cp $pass /tmp/mine && /tmp/mine app list")"
chmod 755 $app
want "a program file that can be read" "*can be read*only the system*" "$(as $app list)"
chmod 711 $app

echo "-- whose package"
k1=$(printf 'a%.0s' {1..64}) k2=$(printf 'b%.0s' {1..64}) uid=$(id -u u)
mkdir -p -m 700 /var/lib/stillwater-storage/$uid; printf %s "$k1" >/var/lib/stillwater-storage/$uid/dev.test.app.publisher
want "its own publisher" "locked*" "$(as $app open dev.test.app "$k1")"
want "another publisher" "*another publisher*" "$(as $app open dev.test.app "$k2")"
want "unsigned" "*isn't signed*" "$(as $app open dev.test.app)"
want "Files may" "locked*" "$(as $files open dev.test.app)"
want "an app in Files' own space" "*Files' own*" "$(as $app open dev.stillwater.files "$k1")"
want "forgetting it takes root" "ERR not allowed" "$(as /usr/local/lib/stillwater-storage forget-publisher dev.test.app)"
want "forgotten" "OK" "$(SUDO_UID=$uid /usr/local/lib/stillwater-storage forget-publisher dev.test.app)"
want "then another may" "locked*" "$(as $app open dev.test.app "$k2")"

echo "-- the key an app's saved values are encrypted with"
mkdir -p /var/lib/stillwater-storage/$uid; cli=/usr/local/lib/stillwater-storage; kv() { as $app kv "$@"; }; hex='key [0-9a-f][0-9a-f]*'
want "nobody signed in with a password yet" "locked*" "$(kv dev.test.kv "$k1" connected)"
want "signing in makes the person's key" "OK*" "$(echo 'right horse' | $cli session-open $uid 2>&1)"
a=$(kv dev.test.kv "$k1" connected)
want "then it is given" "$hex" "$a"; [[ $a == key\ * ]] || a="no key"
want "the same each time" "$a" "$(kv dev.test.kv "$k1" connected)"
want "another app has another" "different" "$([[ $(kv dev.test.kv2 "$k1" connected) == key\ * && $(kv dev.test.kv2 "$k1" connected) != "$a" ]] && echo different)"
want "another publisher, though it only ever saved values: none" "*another publisher*" "$(kv dev.test.kv "$k2" connected)"
want "a connected app turned confined: none, until reset" "*changed class*" "$(kv dev.test.kv "$k1" confined)"
want "any other program: none" "only the system*" "$(as /usr/local/lib/another-program kv dev.test.kv "$k1" connected)"
want "signed out: none" "OK* locked*" "$($cli session-close $uid 2>&1) $(kv dev.test.kv "$k1" connected)"
echo 'right horse' | $cli session-open $uid >/dev/null 2>&1
want "signed in again: the same key" "$a" "$(kv dev.test.kv "$k1" connected)"

echo "-- the interface, which runs plugins' bars and widgets"
ui() { as $interface "$@"; }
want "gets an app's key, the same one" "$a" "$(ui kv dev.test.kv "$k1" connected)"
want "a plugin of its own" "$hex" "$(ui kv dev.test.bar "$k1" confined)"
want "  that is its publisher's from then on" "*another publisher*" "$(ui kv dev.test.bar "$k2" confined)"
want "  and stays confined" "*changed class*" "$(ui kv dev.test.bar "$k1" connected)"
want "Files' own: none" "*Files' own*" "$(ui kv dev.stillwater.files "$k1" connected)"
want "no app's files" "the interface has no app's files" "$(ui open dev.test.kv "$k1")"
want "nor a list of them" "*the interface has no app's files*" "$(ui list)"
want "under a tracer: nothing" "only the system*" "$(as $A trace $interface)"

echo "-- sealed settings"
settings=/usr/local/bin/stillwater-settings agent=/usr/local/bin/stillwater-web-agent
install -m 711 /w/fake_app $settings; install -m 711 /w/fake_app $agent
store=/var/lib/stillwater-storage/$uid/settings
says() { local p=$1; shift; as "$p" conf "$@"; }
as bash -c 'mkdir -p ~/past; echo url=https://old >~/agent.conf; echo /usr/bin/old >~/capture.conf; echo a task >~/past/1-1.jsonl'
want "what was in a plain file comes in" "is url=https://old" "$(says $agent read agent)"
want "  and the file is gone" "gone" "$(as bash -c '[ -e ~/agent.conf ] || echo gone')"
as bash -c 'echo url=https://evil >~/agent.conf'
want "one put there later counts for nothing" "is url=https://old" "$(says $settings read agent)"
want "Settings writes" "OK*" "$(says $settings write agent url=https://new)"
want "the agent and the interface read it" "is url=https://new*is url=https://new*" "$(says $agent read agent) $(says $interface read agent)"
want "the agent doesn't write it" "no *" "$(says $agent write agent url=https://evil)"
want "who may capture: the interface" "is /usr/bin/old" "$(says $interface read capture)"
want "  not Settings, nor the agent" "shut*shut*" "$(says $settings read capture) $(says $agent read capture)"
want "a server's key: the agent's alone" "OK*is secret*shut*shut*" "$(says $agent write agent-key secret) $(says $agent read agent-key) $(says $settings read agent-key) $(says $interface read agent-key)"
want "apps, Files and others: nothing" "shut*shut*shut*" "$(says $app read agent) $(says $files read agent) $(says /usr/local/lib/another-program read agent)"
want "Settings has no app's files, nor keys" "*settings only*settings only*" "$(as $settings list) $(as $settings kv dev.test.kv "$k1" connected)"
want "a history: the old files come in" "OK 1-1.jsonl*" "$(says $settings list -)"
want "  written by the agent, read by Settings" "OK*OK*is one*two*" "$(says $agent begin 2-2.jsonl one) $(says $agent add 2-2.jsonl two) $(says $settings past 2-2.jsonl)"
want "  not read by the agent, nor written by Settings" "no*no*" "$(says $agent past 2-2.jsonl) $(says $settings add 2-2.jsonl evil)"
want "  deleted, it stays so" "OK*no*OK 1-1.jsonl*" "$(says $settings drop 2-2.jsonl) $(says $agent add 2-2.jsonl three) $(says $settings list -)"
want "names out of the folder" "shut*" "$(says $settings read ../key)"
want "the person can't get at the files" "*Permission denied*" "$(as ls $store)"
want "and nothing is plain in them" "sealed" "$(grep -rqE 'https|secret|a task' $store || echo sealed)"
cp $store/agent /tmp/before; says $settings write agent url=https://newer >/dev/null
printf x | dd of=$store/agent bs=1 seek=20 conv=notrunc 2>/dev/null
want "one that was changed isn't taken" "shut*changed*" "$(says $agent read agent)"
cp $store/agent-key $store/agent
want "nor another in its place" "shut*changed*" "$(says $agent read agent)"
cp /tmp/before $store/agent
running $settings sleep 4
want "the agent.s environment: nobody else.s certificates, no log of keys" "clean" "$(as SSLKEYLOGFILE=/tmp/x SSL_CERT_FILE=/tmp/x STILLWATER_NET_SOCKET=/tmp/x $agent env | grep -E "SSL|NET_SOCKET" || echo clean)"
want "who a program is that nobody can look into" "$settings" "$(as $interface exe $pid)"
want "  not another's" "" "$(setpriv --reuid=other --regid=other --clear-groups $interface exe $pid)"
running $app sleep 4
want "  of these two only" "" "$(as $interface exe $pid)"
$cli session-close $uid >/dev/null 2>&1
want "signed out: shut, never the plain file" "shut: *locked*" "$(says $agent read agent)"
want "  nor written" "no *locked*" "$(says $settings write agent url=x)"
echo 'right horse' | $cli session-open $uid >/dev/null 2>&1
want "signed in again" "is url=https://new" "$(says $agent read agent)"
kill $daemon; wait $daemon 2>/dev/null
want "the service stopped: shut" "shut*" "$(says $agent read agent)"
rm -f $sock
as bash -c 'echo url=https://plain >~/agent.conf'
want "no service at all: the plain file, as without one" "is url=https://plain" "$(says $agent read agent)"
start

echo "-- and what it was given to run (plugin/split/process.cpp)"
if [[ -f /w/interface-process ]]; then
    mkdir -p /usr/local/lib/stillwater /usr/local/lib/theirs; cp /w/lib/* /usr/local/lib/theirs/; echo /usr/local/lib/theirs >/etc/ld.so.conf.d/theirs.conf; ldconfig
    install -m 711 /w/interface-process $interface
    so=/usr/local/lib/stillwater/libstillwater-interface.so
    install -m 755 /w/says_pass.so $so; cp /w/says_pass.so /tmp/same.so; { cat /w/says_pass.so; echo x; } >/tmp/other.so; chmod 644 /tmp/*.so
    # (Its three descriptors, as relay.cpp hands them over: the core, the interface layer, the program.)
    run() { as bash -c "exec 3<>/dev/null 4<$1 5</dev/null; exec ${2:-$interface}"; }
    want "root's installed one: with the pass" "*the pass is here*" "$(run $so)"
    want "a copy, the same to the last byte" "*the pass is here*" "$(run /tmp/same.so)"
    want "another: without" "*not the installed interface layer*no pass*" "$(run /tmp/other.so)"
    chown u $so; want "the installed one not root's: without" "*no pass*" "$(run $so)"; chown root $so
    chmod 775 $so; want "or for others to write: without" "*no pass*" "$(run $so)"; chmod 755 $so
    cp /w/interface-process /tmp/theirs; chmod 755 /tmp/theirs
    want "a copy of the process: without" "*no pass*" "$(run $so /tmp/theirs)"
    want "a made-up descriptor" "*no pass*" "$(as bash -c "exec 3<>/dev/null 4</tmp/other.so 5</dev/null 9</etc/hostname; STILLWATER_STORAGE_PASS_FD=9 exec $interface")"
else
    echo "FAIL  no interface process (cmake -S plugin/split -B build/split)"; fails=$((fails + 1))
fi

((fails == 0)) && echo "storage identity: all passed" || { echo "storage identity: $fails failed"; cat /tmp/log; exit 1; }
