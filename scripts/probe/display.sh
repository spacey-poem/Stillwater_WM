#!/usr/bin/env bash
# The core as the display manager (docs/split-plan.md, section 15), headless, in this one account: the core believes it is
# account 990 (a preloaded getuid), scripts/probe/display_helper.py stands in for root's myshell-userswitchd, and who signs
# in is this account and "nobody". Parts, each a core of its own, side by side (about a minute):
#   login    the login screen; a wrong password; the right one: their desktop, programs, X11, sockets and files are theirs;
#            the core refuses to quit; their own lock and its password; signing out; somebody else signs in after them
#   people   two signed in at once: each with their own desk; who is away has no keys, shows nothing, runs on; crashes, 50
#            switches, a new relay under both, signing out while away
#   switch   Switch user from an open desktop and from the lock's button: the login screen, and back with Enter (their own
#            lock asks, or nothing does); root is told whose screen it is; the lights are taken as they are
#   faults   signed in elsewhere; the interface killed (back without the helper); a new relay; the login screen killed;
#            their process killed: back to the login screen, and in again; no helper at first
#   looks    the login screen as the lock screen of whoever is picked: their theme and clock, kept while they are out; their
#            plugin's lock screen, shut off by the kernel; what isn't a look, or a lock screen that ends, does no harm
#   page     the people page: everybody's card; a desk as it is now, whole and live, or its lock once it is locked; it grows into
#            the screen and shrinks back; Escape, Back, clicks; a session that ends; nothing of it in the login screen's process
#   often    a hundred switches in a row by the page, two people: what the core holds after the first twenty and at the end
#   typing   each person's own autocorrect: what one types is read and changed by theirs alone, also one that starts while
#            its owner is away; no grab and no made-up keys from who is away; signed out and in again
#   again    the core killed (docs/split-plan.md, section 18): their programs, sockets and X11 stay, a job goes on; the password; a Qt
#            window that connects again is back
#   places   the same with seven windows on five workspaces: each is back in its very tile, a numbered workspace, the tray; the
#            one whose program ended is named on a card, and its place is kept for it
#   enough   the core killed twice within ten minutes: the second time nothing is kept
#   restart  the core restarted on purpose three times in a row (`stillwater-system-setup display restart`): the same session each
#            time, and the login screen says who is signed in
#   crash    a fault while it serves a program (scripts/probe/crash.sh has what is written down): the person is told which, by the
#            app's name, once
#   vain     the core killed and no other comes: their session ends by itself
#   session  the installed session script (stillwater-session --person) of a staged install, STAGE=build/stage: the interface,
#            settingsd and Files come up, nothing but stillwater-person holds the core's socket (without a stage: left out)
#   [ONLY=login] [CORE=<stillwater-core>] [LOCK=<stillwater-lock>] [AS=<prefix of the run folder>] scripts/probe/display.sh [<interface .so>]
# Left in /tmp/msc-display-<part>/: core.log, person-NAME.log, helper.log, NAME.png.
set -uo pipefail
# Started from a terminal of a running session: `msg` would go to that session's core (its `quit` too), not to this one's.
unset MYSHELL_CORE_SOCKET STILLWATER_PERSON
here="$(cd "$(dirname "$0")/../.." && pwd)"
so="$(realpath "${1:-$here/build/plugin/stillwater/libstillwater-interface.so}")"
core="$(realpath "${CORE:-$here/target/release/stillwater-core}")"
split="${SPLIT_DIR:-$here/build/split}"
lock="${LOCK:-$here/build/tools/lock/stillwater-lock}"
lockview="${LOCK_VIEW:-$here/target/release/stillwater-lock-view}"
if [ -z "${PART:-}" ]; then
    export STAGE="$(realpath "${STAGE:-$here/build/stage}")"
    parts="${ONLY:-people login faults switch back looks page typing again places enough restart crash vain often$([ ! -x "$STAGE/usr/local/bin/stillwater-person" ] || echo " session")}"
    outs="$(mktemp -d)"; trap 'rm -rf "$outs"' EXIT
    for p in $parts; do while [ "$(jobs -rp | wc -l)" -ge 4 ]; do wait -n; done; PART=$p CORE="$core" timeout 170 "$(realpath "$0")" "$so" >"$outs/$p" 2>&1 & sleep 2; done; wait  # (apart: two sessions that begin at once take the same X display)
    for p in $parts; do
        sed "s/^/[$p] /" "$outs/$p"
        grep -qx finished "$outs/$p" || { echo "FAIL [$p] the run was cut off" | tee -a "$outs/$p"; }
    done
    ! grep -q '^FAIL' "$outs"/*; exit
fi

run="/tmp/msc-display-${AS:-}$PART"
rm -rf "$run"; mkdir -m 700 -p "$run"/{core,display,shots,bin,home,shader-cache} && cd "$run" || exit 1
cp -r "$here/build/probe/shader-cache/." shader-cache/ 2>/dev/null
[ "$PART" != session ] || { stage="$STAGE/usr/local"; core="$stage/bin/stillwater-core" split="$stage/bin" so="$stage/lib/stillwater/libstillwater-interface.so"; export HELPER_SESSION="$stage/bin/stillwater-session"; }
[ "$PART" = session ] || [ -e "$split/stillwater-between" ] || ln -sfn "$here/target/release/stillwater-between" "$split/stillwater-between"
helperPid="" me="$(id -un)" uid="$(id -u)" two=nobody uid2="$(id -u nobody)"
cat >as.c <<'C'
// getuid() as MYSHELL_TEST_UID says; with TEST_PEERS, who connects is that account too. geteuid() stays the real one.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
static uid_t as(void) { const char *e = getenv("MYSHELL_TEST_UID"); return e ? (uid_t)atoi(e) : geteuid(); }
// NVIDIA's driver hears the real one: where the two differ it leaves its shader cache alone, and each core compiles for 13 s.
uid_t getuid(void) {
    Dl_info of;
    return dladdr(__builtin_return_address(0), &of) && of.dli_fname && strstr(of.dli_fname, "nvidia") ? geteuid() : as();
}
int getsockopt(int fd, int level, int name, void *v, socklen_t *n) {
    static int (*real)(int, int, int, void *, socklen_t *);
    if (!real) real = dlsym(RTLD_NEXT, "getsockopt");
    const int r = real(fd, level, name, v, n);
    if (r == 0 && level == SOL_SOCKET && name == SO_PEERCRED && getenv("TEST_PEERS") && ((struct ucred *)v)->uid == geteuid()) ((struct ucred *)v)->uid = as();
    return r;
}
// The core's account may not open what only its owner may read: by its name in a home folder, or by /proc/self/fd (the kernel asks
// for the file's mode there too).
static int closed(const char *path, int fd) {
    struct stat s;
    if (fd < 0 || as() != 990 || (strncmp(path, "/proc/self/fd/", 14) && !strstr(path, "/home-")) || fstat(fd, &s) || (s.st_mode & 0004)) return fd;
    fprintf(stderr, "closed to the core: %s\n", path);
    close(fd);
    errno = EACCES;
    return -1;
}
int open(const char *path, int flags, ...) {
    va_list a;
    va_start(a, flags);
    const int mode = flags & (O_CREAT | O_TMPFILE) ? va_arg(a, int) : 0;
    va_end(a);
    return closed(path, (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode));
}
int open64(const char *path, int flags, ...) {
    va_list a;
    va_start(a, flags);
    const int mode = flags & (O_CREAT | O_TMPFILE) ? va_arg(a, int) : 0;
    va_end(a);
    return closed(path, (int)syscall(SYS_openat, AT_FDCWD, path, flags | O_LARGEFILE, mode));
}
// Not closed to their own account: how the core reads which one each is here (users.rs uid_of).
int prctl(int op, ...) {
    va_list a;
    va_start(a, op);
    unsigned long v[4];
    for (int i = 0; i < 4; ++i) v[i] = va_arg(a, unsigned long);
    va_end(a);
    return op == PR_SET_DUMPABLE ? 0 : (int)syscall(SYS_prctl, op, v[0], v[1], v[2], v[3]);
}
C
cc -shared -fPIC -O1 as.c -o as.so -ldl || exit 1
for b in kbd-backlight screen-backlight systemctl loginctl; do printf '#!/bin/sh\necho "$0 $*" >>%s/calls.log\nexit 1\n' "$run" >"bin/$b"; done
printf '#!/bin/sh\necho "$*" >>%s/wlopm.log\n' "$run" >bin/wlopm
# The session's setup: what they get, and a window of theirs.
cat >setup.sh <<S
#!/bin/sh
env >"\$XDG_RUNTIME_DIR/env.txt"
echo begun >>"\$XDG_RUNTIME_DIR/setup.txt"
case "\$XDG_RUNTIME_DIR" in */$two) c=ff2020d0;; *) c=ff20d020;; esac
PROBE_COLOR=\$c PROBE_APP_ID=theirs exec "$here/build/probe/key_probe" 200 >"\$XDG_RUNTIME_DIR/keys.txt" 2>&1
S
chmod +x bin/* setup.sh
[ "$PART" = session ] && relay="$stage/lib/stillwater/libstillwater-relay.so" || relay="$split/librelay.so"
cp "$relay" relay.so

pass() { echo "PASS $*"; }
fail() { echo "FAIL $*"; }
check() { local _n="$1"; shift; if eval "$@" >/dev/null 2>&1; then pass "$_n"; else fail "$_n ($*)"; fi; }
until_() { local _i; for _i in $(seq $(($1 * 5))); do eval "$2" >/dev/null 2>&1 && return 0; sleep 0.2; done; return 1; }
soon() { local _n="$1" _s="$2"; shift 2; if until_ "$_s" "$*"; then pass "$_n"; else fail "$_n (not in $_s s: $*)"; fi; }
# As the core's account; as the person, from their side.
m() { XDG_RUNTIME_DIR="$run/core" WAYLAND_DISPLAY="$sock" MYSHELL_TEST_UID=990 timeout 5 "$core" msg "$@"; }
t() { local rt="$run/$1" u="$uid"; [ "$1" = "$two" ] && u="$uid2"; shift; env -i PATH="$PATH" XDG_RUNTIME_DIR="$rt" MYSHELL_TEST_UID="$u" WAYLAND_DISPLAY=wayland-stillwater timeout 5 "$core" msg "$@"; }
# Who is in and whose desk is on screen; an interface is asked about from its person's side.
status() { m plugin status | grep -E '^(display|on screen):'; }
field() { t "${2:-$me}" plugin status | sed -n "s/^interface:.* $1 \([^ ]*\).*/\1/p"; }
up() { t "${1:-$me}" plugin status | grep -q '^interface: up'; }
shows() { status | grep -qx "on screen: $1"; }
key() { local k; for k in "$@"; do m realkey "$k" >/dev/null; sleep 0.06; done; }
abc() { key 30 48 46 28; }
# The people page's card of the first one, or the second one: their desk, or their login screen.
one() { key 102 28; sleep 0.7; }
other() { key 107 28; sleep 0.7; }
shot() { rm -f shots/*.png; touch shots/shot; until_ 4 'ls shots/*.png'; sleep 0.2; mv shots/*.png "$1.png"; }
# How much of a picture is the window's green.
green() { python3 -I -c '
import sys; from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB").resize((192, 120)); n = sum(1 for r, g, b in im.getdata() if g > 170 and r < 90 and b < 90); print(int(100 * n / 23040))' "$1.png"; }
blue() { python3 -I -c '
import sys; from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB").resize((192, 120)); n = sum(1 for r, g, b in im.getdata() if b > 170 and r < 90 and g < 90); print(int(100 * n / 23040))' "$1.png"; }
log() { grep -aq -- "$1" core.log; }
lives() { grep '^State:' "/proc/$1/status" 2>/dev/null | grep -vq zombie; }
helped() { grep -cE "$1" helper.log; }

helper() {
    env PATH="$run/bin:$PATH" PERSON_PATH="$run/bin:$PATH" PERSON_LANG=C.UTF-8 PERSON_XDG_DATA_DIRS=/usr/share PERSON_DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent \
        PERSON_STILLWATER_LOCK_VIEW="$lockview" PERSON_STILLWATER_LOCK_THEMES="$here/crates/lock-view/themes" PERSON_STILLWATER_STATE_DIR="$run/machine-state" PERSON_MYSHELL_NO_IDLE=1 PERSON_LD_PRELOAD="$run/as.so" PERSON_TEST_PEERS=1 \
        PERSON_MYSHELL_LOCK_BIN="$lock" PERSON_STILLWATER_LOCK_TEST_PASSWORD=abc \
        PERSON___GL_SHADER_DISK_CACHE_PATH="$run/shader-cache" PERSON_MESA_SHADER_CACHE_DIR="$run/shader-cache" \
        python3 -I "$here/scripts/probe/display_helper.py" "$run" "$run/helper.sock" "$split/stillwater-person" "$me=$uid" "$two=$uid2" >>helper.out 2>&1 &
    helperPid=$!
}
begin() {
    env -u WAYLAND_DISPLAY -u DISPLAY -u DBUS_SESSION_BUS_ADDRESS HOME="$run/home" XDG_CONFIG_HOME="$run/home/config" XDG_STATE_HOME="$run/home/state" XDG_CACHE_HOME="$run/home/cache" \
        XDG_RUNTIME_DIR="$run/core" XDG_DATA_DIRS=/usr/share DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent STILLWATER_STATE_DIR="$run/machine-state" \
        __GL_SHADER_DISK_CACHE_PATH="$run/shader-cache" MESA_SHADER_CACHE_DIR="$run/shader-cache" PATH="$run/bin:$PATH" \
        MYSHELL_CORE_HEADLESS=1920x1200 MYSHELL_CORE_HEADLESS_SHOTS="$run/shots" RUST_LOG=info,plugin=debug,smithay=warn \
        LD_PRELOAD="$run/as.so" MYSHELL_TEST_USER_SWITCH=1 MYSHELL_TEST_UID=990 STILLWATER_DISPLAY=1 \
        MYSHELL_CORE_INPUT_ALLOW="$here/build/tools/autocorrect/myshell-autocorrect:$here/build/probe/input_grab_probe" \
        MYSHELL_USER_SWITCH_SOCKET="$run/helper.sock" MYSHELL_LOCK_BIN="$lock" STILLWATER_DISPLAY_DIR="$run/display" \
        STILLWATER_LOCK_VIEW="$lockview" STILLWATER_LOCK_THEMES="$here/crates/lock-view/themes" \
        STILLWATER_INTERFACE="$so" STILLWATER_INTERFACE_HOST="$split/stillwater-interface" STILLWATER_INTERFACE_AGAIN_MS=300 \
        "$core" --headless --plugin "$run/relay.so" >core.log 2>&1 &
    corePid=$!
    until_ 20 'ls core/wayland-* | grep -v lock'
    sock="$(cd core && ls wayland-* | grep -v '\.lock$' | head -1)"
}
end() { kill "$corePid" 2>/dev/null; for _ in $(seq 40); do kill -0 "$corePid" 2>/dev/null || break; sleep 0.1; done; kill -9 "$corePid" 2>/dev/null; kill "$helperPid" $(jobs -p) 2>/dev/null; wait 2>/dev/null
    # Compiled again: kept for the next run, as headless-shell.sh does.
    if grep -aqE 'effect shaders compiled in [0-9.]+s' core.log && mkdir "$here/build/probe/shader-cache.lock" 2>/dev/null; then
        rm -rf "$here/build/probe/shader-cache"; cp -r shader-cache "$here/build/probe/shader-cache"; rmdir "$here/build/probe/shader-cache.lock"
    fi
    rm -rf shader-cache; }
trap end EXIT
# What the rest hangs on: without it, enough.
must() { soon "$@" | tee must.txt; ! grep -q ^FAIL must.txt || { echo finished; exit; }; }
into() { must "$1 is in" 25 "status | grep -qx 'display: $1 signed in' && up $1 && test -s $1/setup.txt"; }
wm() { local u="$uid"; [ "$1" = "$two" ] && u="$uid2"; XDG_RUNTIME_DIR="$run/$1" MYSHELL_TEST_UID="$u" python3 -I "$here/scripts/probe/sock.py" "$2" "$3"; }
# A program of theirs, from their side, for `secs` at most.
of() { local rt="$run/$1" u="$uid"; [ "$1" = "$two" ] && u="$uid2"; shift; env -i PATH=/usr/bin XDG_RUNTIME_DIR="$rt" MYSHELL_TEST_UID="$u" WAYLAND_DISPLAY=wayland-stillwater timeout "${secs:-3}" "$@"; }

# Another core after this one, its log beside the first's.
next_core() { mv core.log "core-$1.log"; rm -f core/wayland-*; begin; must "the login screen, on a core of its own" 40 'log "session locked"'; }
session() { pgrep -f "^$split/stillwater-person $run/setup.sh"; }

case $PART in
login)
    helper; begin
    soon "nobody at first" 10 'status | grep -qx "display: no one is in"'
    must "the login screen is up" 40 'log "session locked"'
    sleep 1.5; shot page; one; shot login
    check "no interface runs" '! pgrep -P $corePid -f stillwater-interface'
    key 48 48 28; sleep 1.5; shot wrong
    check "a wrong password: still nobody" '[ "$(helped "UNLOCK $me")" = 1 ] && [ "$(helped PERSON)" = 0 ]'
    abc; into "$me"
    soon "the login screen goes once the desktop is drawn" 12 'log "display: the desktop after"'
    soon "and is gone" 5 'log "session unlocked"'
    soon "the next login screen waits behind it, locked" 10 '[ "$(grep -ac "session locked" core.log)" = 2 ]'
    sleep 2; shot desktop
    check "their window is on the screen" '[ "$(green desktop)" -gt 15 ]'
    grep -aoE 'the desktop (after [0-9]+ ms|is late.*)' core.log | sed 's/^/INFO /'
    e="$me/env.txt"
    check "their programs' Wayland is theirs" 'grep -qx WAYLAND_DISPLAY=wayland-stillwater $e && grep -qx "XDG_RUNTIME_DIR=$run/$me" $e'
    command -v xwayland-satellite >/dev/null && check "and an X display" 'grep -qE "^DISPLAY=:[0-9]+$" $e'
    check "nothing of the core's" '! grep -qE "STILLWATER_DISPLAY|=990$" $e'
    check "the setup ran once" '[ "$(cat $me/setup.txt)" = begun ]'
    key 45; check "typing goes to their window" 'grep -q "key 45 down" $me/keys.txt'
    check "msg from their side" 't $me plugin status | grep -q "^interface: up"'
    m quit >/dev/null; t "$me" quit >/dev/null; sleep 0.5
    check "neither side can end the core with quit" 'kill -0 $corePid && up'
    check "their socket for the shell's lines" 'wm $me 1 GET_WINDOWS | grep -qE "\[(0, )*1"'
    # Their own lock (Super+L), with their password.
    m realkey 125 press >/dev/null; key 38; m realkey 125 release >/dev/null
    soon "their own lock" 10 '[ "$(grep -ac "session locked" core.log)" = 3 ]'
    sleep 1.5; shot locked
    check "their window is behind it" '[ "$(green locked)" -lt 3 ]'
    key 45; check "which types into nothing of theirs" '[ "$(grep -c "key 45 down" $me/keys.txt)" = 1 ]'
    key 14; abc; soon "and its password" 8 '[ "$(grep -ac "session unlocked" core.log)" = 2 ]'
    # Signing out.
    inter="$(field pid)" theirs="$(pgrep -f "^$here/build/probe/key_probe 200" | tr '\n' ' ')"
    wm "$me" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1
    soon "signed out" 10 'status | grep -qx "display: no one is in"'
    soon "the login screen again" 10 'shows "the login screen"'
    soon "the helper was told" 5 '[ "$(helped "LOGOUT $me")" = 1 ]'
    check "their interface is gone" '! kill -0 $inter'
    sleep 1; shot login2
    check "nothing of theirs shows" '[ "$(green login2)" -lt 3 ]'
    check "the core is the same" 'kill -0 $corePid'
    # The next one: the second tile.
    other; shot login3; abc
    into "$two"
    soon "the desktop again" 12 '[ "$(grep -ac "display: the desktop after" core.log)" = 2 ]'
    sleep 1.5; shot desktop2
    check "their window" '[ "$(blue desktop2)" -gt 15 ]'
    check "the first one's socket is dead" '! t $me plugin status | grep -q interface'
    check "the second one's works" 't $two plugin status | grep -q "^interface: up"'
    ;;
people)
    helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; soon "the desktop" 12 'shows "$me"'; sleep 1.5
    a="$(field pid)"
    m plugin show login >/dev/null; soon "the login screen over somebody signed in" 5 'shows "the login screen"'
    sleep 1; shot people-login; check "theirs is a small picture on it" 'g=$(green people-login); [ $g -ge 1 ] && [ $g -lt 12 ]'
    key 45; check "nor do they get a key" '! grep -q "key 45 down" $me/keys.txt'
    env -i PATH=/usr/bin XDG_RUNTIME_DIR="$run/$me" MYSHELL_TEST_UID="$uid" WAYLAND_DISPLAY=wayland-stillwater WAYLAND_DEBUG=client timeout 12 wl-paste --watch true >/dev/null 2>heard.txt &
    other; abc; into "$two"; soon "the second one's desktop" 12 'shows "$two"'; sleep 1.5
    check "what is made for the second one isn't offered to the first one's programs" '[ "$(grep -c "global(.*zmyshell_autocorrect_v1" heard.txt)" = 1 ]'
    b="$(field pid "$two")"
    shot people-two; check "their window, not the first one's" '[ "$(blue people-two)" -gt 15 ] && [ "$(green people-two)" -lt 3 ]'
    check "both are in" '[ "$(status | grep -c "signed in")" = 2 ]'
    check "the first one's interface runs on" '[ "$(field pid)" = "$a" ] && up'
    key 45; check "typing is the second one's" 'grep -q "key 45 down" $two/keys.txt && ! grep -q "key 45 down" $me/keys.txt'
    # Away, the first one does things.
    check "their socket for the shell's lines" 'wm $me 1 GET_WINDOWS | grep -qE "\[(0, )*1"'
    env -i PATH="$PATH" XDG_RUNTIME_DIR="$run/$me" MYSHELL_TEST_UID="$uid" WAYLAND_DISPLAY=wayland-stillwater PROBE_COLOR=ff20d020 PROBE_APP_ID=late "$here/build/probe/key_probe" 100 >late.txt 2>&1 &
    late=$!
    soon "a window that opens while its owner is away" 5 'wm $me 1 GET_WINDOWS | grep -qE "\[(0, )*2"'
    key 46; check "takes no keys" '! grep -q "key 46 down" late.txt && grep -q "key 46 down" $two/keys.txt'
    # What the one on screen copies, and has open, is theirs alone.
    secs=60 of "$me" wl-paste --watch sh -c 'cat; echo' >watch.txt 2>&1 &
    watch=$!
    sleep 0.4; printf secret-two >copy; secs=20 of "$two" wl-copy --foreground <copy 2>/dev/null &
    soon "what they copy, they can paste" 4 'of "$two" wl-paste -n | grep -qx secret-two'
    check "who is away can't" '! of "$me" wl-paste -n 2>&1 | grep -q secret-two'
    check "nor by watching" '! grep -q secret watch.txt'
    printf from-away >copy2; of "$me" wl-copy --foreground <copy2 2>/dev/null; sleep 0.2
    check "nor put something there" 'of "$two" wl-paste -n | grep -qx secret-two'
    check "they see their own windows' names" 'of "$two" "$here/build/probe/image_capture_probe" list | grep -q theirs'
    check "who is away sees none" '[ -z "$(of "$me" "$here/build/probe/image_capture_probe" list)" ]'
    check "msg from who is away changes nothing on screen" 't $me output create 800x600 2>&1 | grep -q "not on screen"; ! m outputs | grep -q 800'
    sleep 0.5; shot people-two2; check "and nothing shows of it" '[ "$(green people-two2)" -lt 3 ]'
    # The one who is away crashes.
    kill -9 "$a"; soon "their interface killed: another comes" 15 'up && [ "$(field pid)" != "$a" ]'
    check "the second one's never noticed" '[ "$(field pid "$two")" = "$b" ] && shows "$two"'
    kill -9 "$b"; soon "the one on screen killed: back too" 15 'up "$two" && [ "$(field pid "$two")" != "$b" ]'
    # There and back.
    m plugin show "$me" >/dev/null; soon "the first one again" 3 'shows "$me"'; sleep 0.8; shot people-back
    check "their windows as they were" '[ "$(green people-back)" -gt 15 ] && [ "$(blue people-back)" -lt 3 ]'
    key 47; check "typing is theirs" 'grep -q "key 47 down" $me/keys.txt late.txt && ! grep -q "key 47 down" $two/keys.txt'
    check "nothing of the other's clipboard" '! of "$me" wl-paste -n 2>&1 | grep -q secret; ! grep -q secret watch.txt'
    printf mine >copy3; secs=4 of "$me" wl-copy --foreground <copy3 2>/dev/null &
    soon "their own watcher sees their own again" 3 'grep -q mine watch.txt'
    kill $watch 2>/dev/null
    n0="$(awk '/VmRSS/ {print $2}' /proc/$corePid/status)"
    for _ in $(seq 25); do m plugin show "$two" >/dev/null; sleep 0.05; m plugin show "$me" >/dev/null; sleep 0.05; done
    sleep 1; shot people-often; n1="$(awk '/VmRSS/ {print $2}' /proc/$corePid/status)"
    check "50 switches: still theirs, both up" 'shows "$me" && [ "$(green people-often)" -gt 15 ] && up && up "$two"'
    echo "INFO the core before and after: $n0 $n1 kB"
    check "and the core no bigger" '[ $((n1 - n0)) -lt 30000 ]'
    # A new relay under both.
    { cat "$split/librelay.so"; echo x; } >relay.new; a="$(field pid)"; mv relay.new relay.so
    soon "a new relay takes over for both" 25 'up && up "$two" && [ "$(field pid)" != "$a" ] && [ "$(status | grep -c "signed in")" = 2 ]'
    check "the same one on screen" 'shows "$me"'
    check "the one on screen is no guest of the other's shell" '! XDG_RUNTIME_DIR="$run/$two" MYSHELL_TEST_UID="$uid" python3 -I "$here/scripts/probe/sock.py" 0.5 GET_WINDOWS | grep -q WINDOWS'
    # The one away signs out; then the other.
    wm "$two" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "the one away signs out" 10 '[ "$(status | grep -c "signed in")" = 1 ] && shows "$me"'
    soon "root is told" 5 '[ "$(helped "LOGOUT $two")" = 1 ]'
    check "the other is as before" 'up'
    wm "$me" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "and the last" 10 'status | grep -q "no one is in" && shows "the login screen"'
    kill $late 2>/dev/null
    ;;
typing)
    # "teh" is a word of the first one's own: it stays for them, and is mended for the second one. So what became of it says
    # whose autocorrect it was; what each daemon was told is in its log.
    words="home-$me/.local/share/MyShell/autocorrect/lang/en"; mkdir -p "$words"; echo teh >"$words/words.txt"
    # started FILE COMMAND...: it writes its own process id there, and only that one is ever stopped.
    noted='echo $$ >"$1"; shift; exec "$@"'
    ime() { secs=100 of "$1" env HOME="$run/home-$1" WAYLAND_DEBUG=client sh -c "$noted" sh "$run/ime-$1.pid" "$here/build/tools/autocorrect/myshell-autocorrect" >"ime-$1.log" 2>&1 & }
    ends() { kill "$(cat "$1.pid")" 2>/dev/null; until_ 4 "! kill -0 $(cat "$1.pid")"; }
    runs() { grep -q 'get_input_method' "ime-$1.log" && ! grep -q 'already has an active' "ime-$1.log"; }
    told() { grep -c 'surrounding_text(' "ime-$1.log"; }
    types() { secs=12 of "$1" "$here/build/probe/text_input_probe" typed 2>&1; }
    helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; soon "the desktop" 12 'shows "$me"'
    ime "$me"; soon "the first one's autocorrect" 8 'runs "$me"'; sleep 1
    check "goes by their words" '[ "$(types "$me")" = "typed: [teh ] 4" ]'
    m plugin show login >/dev/null; soon "the login screen" 5 'shows "the login screen"'; sleep 1
    other; abc; into "$two"; soon "the second one's desktop" 12 'shows "$two"'; sleep 1.5
    n="$(told "$me")"; echo "INFO the first one's was told $n times"; check "(it was told of theirs)" '[ "$n" -gt 0 ]'
    types "$two" >none.txt; check "what the second one types isn't told to the first one's" '[ "$(told "$me")" = "$n" ]'
    m plugin show "$me" >/dev/null; soon "back to the first one" 3 'shows "$me"'
    ime "$two"; soon "the second one's autocorrect starts while they are away" 8 'runs "$two"'; sleep 1
    check "the first one's goes on" '[ "$(types "$me")" = "typed: [teh ] 4" ] && [ "$(told "$me")" -gt "$n" ]'
    check "and the second one's hears nothing of it" '[ "$(told "$two")" = 0 ]'
    m plugin show "$two" >/dev/null; soon "the second one again" 3 'shows "$two"'; n="$(told "$me")"
    check "theirs corrects for them" '[ "$(types "$two")" = "typed: [the ] 4" ]'
    check "the first one's heard nothing" '[ "$(told "$me")" = "$n" ] && [ "$(told "$two")" -gt 0 ]'
    # Who is away can neither read keys nor make them.
    ends "ime-$two"
    secs=20 of "$two" sh -c "$noted" sh "$run/grab.pid" "$here/build/probe/input_grab_probe" grab >grab-two.txt 2>&1 &
    soon "an input method in its place holds the keyboard" 4 'key 46; grep -q "key 46" grab-two.txt'
    m plugin show "$me" >/dev/null; soon "the first one" 3 'shows "$me"'; sleep 0.4; key 47
    check "its grab ends with its desk" 'grep -q "key 47 down" $me/keys.txt && ! grep -q "key 47" grab-two.txt'
    kill -USR1 "$(cat grab.pid)"; sleep 0.6; key 49
    check "nor gets one while away" '[ "$(grep -c "grab asked" grab-two.txt)" = 2 ] && grep -q "key 49 down" $me/keys.txt && ! grep -q "key 49" grab-two.txt'
    secs=5 of "$two" "$here/build/probe/input_grab_probe" type 48 3 >type.txt 2>&1
    check "keys made up by who is away reach nobody" 'grep -q typed type.txt && ! grep -q "key 48 down" $me/keys.txt $two/keys.txt'
    ends grab; secs=5 of "$me" "$here/build/probe/input_grab_probe" type 48 3 >type.txt 2>&1
    check "those of who is there do" 'grep -q "key 48 down" $me/keys.txt'
    check "the first one's autocorrect as before" '[ "$(types "$me")" = "typed: [teh ] 4" ]'
    # Signed out and in again.
    wm "$me" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "the first one signs out" 10 'status | grep -c "signed in" | grep -qx 1 && shows "the login screen"'
    ends "ime-$me"; rm -f "$words/words.txt" "$me/setup.txt"
    sleep 1.5; one; abc; into "$me"; soon "and in again" 12 'shows "$me"'; sleep 1
    ime "$me"; soon "autocorrect again" 8 'runs "$me"'; sleep 1
    check "corrects" '[ "$(types "$me")" = "typed: [the ] 4" ]'
    ;;
switch)
    # Their window's app has an icon only they may read, as a web app of Chrome's has.
    apps="home-$me/.local/share/applications"; mkdir -p "$apps"
    python3 -I -c 'import sys; from PIL import Image; Image.new("RGB", (128, 128), (255, 0, 255)).save(sys.argv[1])' "$run/home-$me/icon.png"; chmod 600 "home-$me/icon.png"
    printf '[Desktop Entry]\nType=Application\nName=Theirs\nExec=true\nIcon=%s\n' "$run/home-$me/icon.png" >"$apps/theirs.desktop"
    pink() { python3 -I -c 'import sys; from PIL import Image; print(sum(1 for r, g, b in Image.open(sys.argv[1]).convert("RGB").getdata() if r > 220 and b > 220 and g < 40))' "$1.png"; }
    helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; soon "the desktop" 12 'shows "$me"'; sleep 1.5
    soon "root is told whose screen it is" 5 '[ "$(helped "ONSCREEN $me")" = 1 ]'
    t "$me" plugin skiabar on >/dev/null; sleep 2; shot switch-icon; echo "INFO the icon's px: $(pink switch-icon)"
    check "an icon only they may read is in their bar" '[ "$(pink switch-icon)" -gt 100 ]'
    # (it wants two windows)
    secs=8 of "$me" env PROBE_COLOR=ff20d020 PROBE_APP_ID=theirs "$here/build/probe/key_probe" 6 >/dev/null 2>&1 & sleep 1.5
    m realkey 56 press >/dev/null; key 15; sleep 0.8; shot switch-tab; m realkey 56 release >/dev/null; wait $!; sleep 1
    echo "INFO with Alt+Tab: $(pink switch-tab)"; check "and in the Alt+Tab switcher" '[ "$(pink switch-tab)" -gt $(($(pink switch-icon) + 1000)) ]'
    check "the core was asked to open nothing it may not" '! log "closed to the core"'
    # From an open desktop: it stays open.
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "Switch user: the login screen" 5 'shows "the login screen"'
    soon "root is told" 5 'grep ONSCREEN helper.log | tail -1 | grep -q "ONSCREEN -"'
    sleep 1; shot switch-login; check "theirs is a small picture on it" 'g=$(green switch-login); [ $g -ge 1 ] && [ $g -lt 12 ]'
    n="$(helped "UNLOCK $me")"
    key 28; soon "Enter: their open desktop, no password" 5 'shows "$me"'
    check "nobody was asked" '[ "$(helped "UNLOCK $me")" = "$n" ]'
    soon "the lights are taken as they are" 5 'grep -q "kbd-backlight sync" calls.log && grep -q "screen-backlight sync" calls.log'
    sleep 1; shot switch-back; check "their window is there" '[ "$(green switch-back)" -gt 15 ]'
    check "a light that is no name of one is refused" 'm backlight leds ../x 3 2>&1 | grep -q "no such light"'
    # From their lock, by its button: it stays locked.
    k="$(grep -ac "session locked" core.log)"
    m realkey 125 press >/dev/null; key 38; m realkey 125 release >/dev/null
    soon "their lock" 10 '[ "$(grep -ac "session locked" core.log)" -gt "$k" ]'
    sleep 1.8; shot switch-lock
    m pointer 1770 1149 >/dev/null; sleep 0.3; shot switch-hover; m pointer 1770 1149 press >/dev/null; m pointer 1770 1149 release >/dev/null
    soon "its button: the login screen" 5 'shows "the login screen"'
    sleep 1; key 28; soon "Enter: their lock" 5 'shows "$me"'
    sleep 1; shot switch-locked; check "still locked" '[ "$(green switch-locked)" -lt 3 ]'
    abc; sleep 2.5; shot switch-open; check "their password opens it" '[ "$(green switch-open)" -gt 15 ]'
    # Signed out, with their tile picked: a password is asked for again; the same while their login screen is up.
    wm "$me" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "signed out" 10 'status | grep -q "no one is in" && shows "the login screen"'
    n="$(helped "UNLOCK $me")"; sleep 1.5; key 28; sleep 0.6; shot switch-out
    check "Enter alone opens nothing" 'shows "the login screen" && [ "$(helped "UNLOCK $me")" = "$n" ]'
    abc; into "$me"; soon "their password does" 12 'shows "$me"'; sleep 1.5
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "the login screen over them" 5 'shows "the login screen"'
    person="$(pgrep -f "^[^ ]*stillwater-person .*msc-display-switch")"; kill $person; soon "their session ends behind it" 10 'status | grep -q "no one is in"'
    sleep 1.5; key 28; sleep 0.6; check "Enter alone opens nothing now" 'shows "the login screen"'
    abc; into "$me"; soon "and their password does" 12 'shows "$me"'
    ;;
back)
    # Back at one's own lock (Backlit), after it had things to draw that nobody saw.
    cfg="$run/home-$me/.config"; mkdir -p "$cfg"/{stillwater,MyShell}
    look() { printf '[Theme]\nlastDarkMode=true\nseedColor=%s\nseedFromWallpaper=false\n' "$1" >"$cfg/MyShell/new"; mv "$cfg/MyShell/new" "$cfg/MyShell/TelemetryService.conf"; }
    held() { t "$me" plugin polkit | grep -q "requests held"; }
    dots() { shot "$1-0"; key 30 48; sleep 0.8; shot "$1-1"; python3 -I -c 'import sys; from PIL import Image, ImageChops
a, b = (Image.open(p).convert("L") for p in sys.argv[1:3]); sys.exit(sum(ImageChops.difference(a, b).histogram()[24:]) < 400)' "$1-0.png" "$1-1.png"; }
    look "#20ff20"; helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; soon "the desktop" 12 'shows "$me"'; sleep 1
    t "$me" plugin skiabar on >/dev/null
    echo "theme=backlit" >"$cfg/stillwater/lock_screen.conf"; sleep 1.5
    check "a request for a password is shown at once" '! held'
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "somebody else has the screen: it waits" 5 'held'
    sleep 1; key 28; soon "it is shown when they are back" 5 'shows "$me" && ! held'
    wm "$me" 0.5 LOCK >/dev/null; soon "it waits under the lock" 8 'held'
    sleep 2.5; check "typing shows on the lock" 'dots back-here'; key 14 14
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "the login screen" 5 'shows "the login screen"'
    # (Somebody else's desktop: on the login page theirs is a live picture, and its frames are answered.)
    sleep 1; other; sleep 0.7; abc; into "$two"; soon "the second one's desktop" 12 'shows "$two"'
    for c in ff2020 2020ff ff20ff; do look "#$c"; sleep 2.6; done
    wm "$two" 0.5 SWITCH_USER >/dev/null; soon "the login screen again" 5 'shows "the login screen"'
    sleep 1; key 105; sleep 0.3; key 28; soon "back at the lock" 5 'shows "$me"'; sleep 0.8
    check "typing shows at once" 'dots back-again'; key 14 14
    check "and waits still" 'held'
    n="$(grep -ac "session unlocked" core.log)"; abc; soon "their password opens it" 6 '[ "$(grep -ac "session unlocked" core.log)" -gt "$n" ]'
    soon "then it is shown" 5 '! held'
    ;;
looks)
    cfg="$run/home-$me/.config" kept="display/people/$uid"
    mkdir -p "$cfg"/{stillwater,MyShell} "home-$me/.local/share/stillwater/lock-themes"
    look() { printf '[Theme]\nlastDarkMode=true\nseedColor=%s\nseedFromWallpaper=false\n[Time]\nformat=12h\n[Secrets]\ntoken=hush\n' "$1" >"$cfg/MyShell/new"; mv "$cfg/MyShell/new" "$cfg/MyShell/TelemetryService.conf"; }
    # The colour of the glow above the horizon and the cards: which of red, green and blue leads there.
    hue() { python3 -I -c '
import sys; from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB"); w, h = im.size
im = im.crop((w * 2 // 5, h * 41 // 100, w * 3 // 5, h * 49 // 100)).resize((96, 48)); s = [sum(p[i] for p in im.getdata()) for i in range(3)]
print("rgb"[s.index(max(s))] if max(s) > 1.03 * sorted(s)[1] else "-")' "$1.png"; }
    view() { pgrep -P "$(pgrep -P "$corePid" -f 'stillwater-lock --greeter' | head -1)" -f "stillwater-lock-view --serve"; }
    look "#20ff20"
    helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1.5; one; shot looks-none
    check "nothing is known of them yet" '[ ! -e $kept ] && [ "$(hue looks-none)" != g ]'
    abc; into "$me"; soon "their look is kept" 12 'test -s $kept'
    check "for nobody else to read" '[ "$(stat -c %a $kept)" = 600 ] && [ "$(stat -c %a display/people)" = 700 ]'
    check "and nothing besides" 'grep -aq "format=12h" $kept && ! grep -aq hush $kept'
    soon "the desktop" 12 'shows "$me"'; sleep 1
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "the login screen" 5 'shows "the login screen"'; sleep 1.2; shot looks-green
    check "in their colours" '[ "$(hue looks-green)" = g ]'
    look "#ff2020"; sleep 7; shot looks-red; check "which it follows" '[ "$(hue looks-red)" = r ]'
    other; sleep 0.6; shot looks-other; check "the next one's are the next one's" '[ "$(hue looks-other)" != r ]'
    key 1; sleep 0.8; key 102 28; soon "theirs is a desk" 5 'shows "$me"'; wm "$me" 0.5 SWITCH_USER >/dev/null; soon "and back" 5 'shows "the login screen"'
    sleep 1.2; shot looks-first; check "in their colours again" '[ "$(hue looks-first)" = r ]'
    # A theme of their own, from their home folder.
    sed 's/"name": "Backlit[^"]*"/"name": "Mine own"/' "$here/crates/lock-view/themes/backlit.json" >"home-$me/.local/share/stillwater/lock-themes/mine.json"
    key 28; soon "back" 5 'shows "$me"'
    echo "theme=mine" >"$cfg/stillwater/lock_screen.conf"
    soon "the theme itself goes along" 12 'grep -aq "Mine own" $kept'
    wm "$me" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "signed out" 10 'status | grep -q "no one is in" && shows "the login screen"'
    sleep 1.5; shot looks-cards; one; soon "their lock screen before they are in" 10 'view'; sleep 1.5; shot looks-theme
    v="$(view)"
    check "a picture of its own" '! cmp -s looks-theme.png looks-first.png && ! log "drawing is gone"'
    check "shut off by the kernel" 'grep -q "^Seccomp:.2" /proc/$v/status && grep -q "^NoNewPrivs:.1" /proc/$v/status'
    check "with nothing of the core's to go by" '! tr "\\0" "\\n" </proc/$v/environ | grep -E "^(XDG_RUNTIME_DIR|WAYLAND_DISPLAY|DBUS_)"'
    key 48 48 28; sleep 1.2; shot looks-wrong; check "a wrong password: nobody" 'status | grep -q "no one is in"'; sleep 2
    abc; into "$me"; soon "the right one opens" 12 'shows "$me"'
    wm "$me" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "out again" 10 'shows "the login screen"'
    sleep 1.5; one; soon "it is there once more" 10 'view'; sleep 1.5
    kill -9 "$(view)"; soon "it ends: a plain one" 5 'log "drawing is gone"'; sleep 0.4; shot looks-gone
    soon "and it is started again" 5 'view'; sleep 1; shot looks-again; check "with their look" '! cmp -s looks-again.png looks-gone.png'
    # What isn't a look: as if there were none.
    head -c 3000 /dev/urandom >$kept; key 1; sleep 0.8; other; key 1; sleep 0.8; one; sleep 0.6; shot looks-noise
    check "noise in its place" '[ "$(hue looks-noise)" != r ] && pgrep -P $corePid -f "stillwater-lock --greeter"'
    abc; into "$me"
    ;;
page)
    # The mean colour of a part of a picture: x y w h.
    part() { python3 -I -c '
import sys; from PIL import Image
im = Image.open(sys.argv[1]).convert("RGB"); x, y, w, h = map(int, sys.argv[2:]); im = im.crop((x, y, x + w, y + h)).resize((16, 16)); d = list(im.getdata())
print(*[sum(p[i] for p in d) // 256 for i in range(3)])' "$1.png" $2; }
    is() { read -r R G B <<<"$(part "$1" "$2")"; case $3 in green) [ "$G" -gt 110 ] && [ "$R" -lt 100 ] && [ "$B" -lt 100 ];; blue) [ "$B" -gt 110 ] && [ "$R" -lt 100 ] && [ "$G" -lt 100 ];; esac; }
    helper; begin
    must "the login screen is up" 40 'log "session locked"'
    c1="460 640 400 240" c2="1010 640 400 240"
    look() { shot "$1"; is "$1" "$2" "$3"; }
    soonis() { local _n="$1"; shift; if until_ 6 "look $*"; then pass "$_n"; else fail "$_n"; fi; }
    click() { m pointer "$1" "$2" >/dev/null; sleep 0.2; m pointer "$1" "$2" press >/dev/null; m pointer "$1" "$2" release >/dev/null; }
    sleep 1.5; shot page-none; check "nobody's desk at first" '! is page-none "$c1" green'
    one; key 1; sleep 0.8; shot page-back; check "Escape on a login screen: the page again" '[ "$(part page-back "0 560 400 400")" = "$(part page-none "0 560 400 400")" ]'
    one; abc; into "$me"; soon "the desktop" 12 'shows "$me"'; sleep 1.5; shot page-desk
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "the page" 5 'shows "the login screen"'
    soonis "their desk on its card" page-one '"$c1"' green
    check "the other's is a login screen" '! is page-one "$c2" green && ! is page-one "$c2" blue'
    other; abc; into "$two"; soon "the second one's desktop" 12 'shows "$two"'; sleep 1.5
    wm "$two" 0.5 SWITCH_USER >/dev/null; soon "the page" 5 'shows "the login screen"'; sleep 0.8; shot page-both
    check "both desks, each on its card" 'is page-both "$c1" green && is page-both "$c2" blue'
    # Frame after frame while it grows into the screen, and back: never gone, never the other way.
    series() { rm -f $1-?.png shots/*.png; local i; for i in 1 2 3 4 5 6 7 8; do touch shots/shot; until ls shots/*.png >/dev/null 2>&1; do sleep 0.01; done; until python3 -I -c 'import sys; from PIL import Image; Image.open(sys.argv[1]).load()' shots/*.png 2>/dev/null; do sleep 0.01; done; mv shots/*.png "$1-$i.png"; done; }
    along() { local i v last="$2"; for i in 1 2 3 4 5 6 7 8; do v="$(blue "$1-$i")"; echo -n "$v " >>series.txt; [ "$v" -ge 5 ] || return 1; if [ "$3" = up ]; then [ "$v" -ge "$last" ]; else [ "$v" -le "$last" ]; fi || return 1; last=$v; done; }
    m realkey 1 >/dev/null & series grow; check "it grows into the screen" 'along grow 0 up'
    soon "Escape: who it was opened from" 5 'shows "$two"'; sleep 0.8
    wm "$two" 0.5 SWITCH_USER >/dev/null & sleep 0.12; series shrink; check "and shrinks back to its card" 'along shrink 100 down'; echo "INFO blue: $(cat series.txt)"
    sleep 1; key 1; soon "there again" 5 'shows "$two"'; sleep 0.8; shot page-two; check "their whole desktop" '[ "$(blue page-two)" -gt 70 ]'
    wm "$two" 0.5 SWITCH_USER >/dev/null; soon "the page" 5 'shows "the login screen"'; sleep 0.8
    # The one that shrank last lies under the one that grows now.
    click 640 760 & series over; soon "a click on the other's card" 5 'shows "$me"'
    for i in 1 2 3 4 5 6 7 8; do echo -n "$(green over-$i)/$(blue over-$i) " >>over.txt; done; echo "INFO green/blue: $(cat over.txt)"
    check "the picture that grows covers the one that shrank before" 'python3 -I -c "import sys; f = [tuple(map(int, x.split(\"/\"))) for x in open(\"over.txt\").read().split()]; m = [b for g, b in f if 55 <= g]; sys.exit(not m or max(m) > 0)"'
    sleep 0.6; shot page-me; check "their whole desktop" '[ "$(green page-me)" -gt 70 ]'
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "the page" 5 'shows "the login screen"'; sleep 0.8
    click 100 1149; soon "Back" 5 'shows "$me"'
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "the page" 5 'shows "the login screen"'; sleep 0.8
    # Live: what they do while they are away.
    kill "$(pgrep -f "^$here/build/probe/key_probe 200" | while read -r p; do tr '\0' '\n' </proc/$p/environ | grep -qx "XDG_RUNTIME_DIR=$run/$me" && echo $p; done | head -1)"
    sleep 1.5; shot page-closed; check "a window of theirs closes on the card" '! is page-closed "$c1" green && is page-closed "$c2" blue'
    n="$(grep -ac "session locked" core.log)"; wm "$two" 0.5 LOCK_AWAKE >/dev/null; soon "a desk locks behind the page" 8 '[ "$(grep -ac "session locked" core.log)" -gt "$n" ]'
    sleep 2.5; shot page-locked; check "and is its lock on the card" '! is page-locked "$c2" blue'
    key 107 28; soon "chosen" 5 'shows "$two"'; sleep 0.8; shot page-locked2; check "it is locked" '[ "$(blue page-locked2)" -lt 3 ]'
    abc; sleep 2.5; shot page-opened; check "their password opens it" '[ "$(blue page-opened)" -gt 70 ]'
    wm "$two" 0.5 SWITCH_USER >/dev/null; soon "the page" 5 'shows "the login screen"'; sleep 0.8
    wm "$two" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "one signs out behind it" 10 '[ "$(status | grep -c "signed in")" = 1 ]'
    sleep 1.5; shot page-out; check "their card is a login screen again" '! is page-out "$c2" blue'
    key 107 28; sleep 0.8; check "and asks" 'shows "the login screen"'
    # At rest: a page nobody touches draws next to nothing.
    key 1; sleep 1; a="$(awk '{print $14+$15}' /proc/$corePid/stat)"; sleep 3; b="$(awk '{print $14+$15}' /proc/$corePid/stat)"
    echo "INFO the core with the page up: $(((b - a) / 3)) % of a CPU"
    check "the page costs little" '[ $((b - a)) -lt 60 ]'
    ;;
often)
    helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; soon "the desktop" 12 'shows "$me"'; sleep 1
    wm "$me" 0.5 SWITCH_USER >/dev/null; soon "the page" 5 'shows "the login screen"'; sleep 0.7; other; abc; into "$two"; soon "the second one's" 12 'shows "$two"'; sleep 1.5
    a="$(field pid)" b="$(field pid "$two")"
    # Descriptors, threads, kB, programs of the core's, connections to it.
    holds() { echo "$(ls /proc/$corePid/fd | wc -l) $(ls /proc/$corePid/task | wc -l) $(awk '/VmRSS/ {print $2}' /proc/$corePid/status) $(pgrep -P $corePid | wc -l) $(nvidia-smi --query-compute-apps=pid,used_memory --format=csv,noheader,nounits 2>/dev/null | awk -F, -v p=$corePid '$1 == p {print $2 + 0}')"; }
    # There and back is two switches; the next page has to be up first (a login screen is one switch old at most).
    ready() { local n; n="$(grep -ac "session locked" core.log)"; for _ in $(seq 60); do [ "$n" -gt "$had" ] && break; sleep 0.05; n="$(grep -ac "session locked" core.log)"; done; had=$n; }
    had=$(($(grep -ac "session locked" core.log) - 1)); ready
    now_="$two" missed=0
    for i in $(seq 50); do
        [ "$now_" = "$me" ] && { next="$two" k=107; } || { next="$me" k=102; }
        wm "$now_" 0.02 SWITCH_USER >/dev/null; until_ 3 'shows "the login screen"' || missed=$((missed + 1))
        key $k 28; until_ 3 'shows "$next"' || missed=$((missed + 1))
        now_="$next"; ready
        [ $i = 10 ] && first="$(holds)"
    done
    sleep 2; last="$(holds)"
    echo "INFO after 20 and after 100 (descriptors, threads, kB, programs, MB of graphics memory): $first -> $last"
    check "every one of the hundred went where it should" '[ $missed = 0 ]'
    read -r f1 t1 r1 p1 v1 <<<"$first"; read -r f2 t2 r2 p2 v2 <<<"$last"
    check "no more descriptors" '[ $((f2 - f1)) -le 4 ]'
    check "nor threads, nor programs" '[ $((t2 - t1)) -le 2 ] && [ $((p2 - p1)) -le 1 ]'
    check "nor memory" '[ $((r2 - r1)) -lt 30000 ] && [ $((${v2:-0} - ${v1:-0})) -lt 80 ]'
    check "the same two interfaces" '[ "$(field pid)" = "$a" ] && [ "$(field pid "$two")" = "$b" ]'
    shot often; check "the screen is whose it says" '[ "$now_" = "$two" ] && [ "$(blue often)" -gt 70 ] && [ "$(green often)" -lt 3 ]'
    key 48; check "and the keys" 'grep -q "key 48 down" $two/keys.txt && ! grep -q "key 48 down" $me/keys.txt'
    ;;
session)
    export HELPER_AGAIN=25; helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc
    must "$me is in" 40 'status | grep -qx "display: $me signed in" && up'
    soon "the desktop" 12 'log "display: the desktop after"'
    theirs() { local p; for p in $(pgrep -f "$1"); do grep -qszx "XDG_RUNTIME_DIR=$run/$me" /proc/$p/environ && echo $p; done; }
    soon "settingsd and Files run, as theirs" 25 '[ -n "$(theirs stillwater-settingsd)" ] && [ -n "$(theirs stillwater-files-neo)" ]'
    s="home-$me/.local/state/stillwater-core/session.log"
    check "the script says how" 'grep -q "for the core of another account" $s && ! grep -q PROBLEM $s'
    grep -E 'PROBLEM|not found|No such' "$s" | head -5 | sed 's/^/INFO /'
    p="$(theirs stillwater-person | head -1)" sock_="$(readlink /proc/$(theirs stillwater-person | head -1)/fd/3)"
    check "it is stillwater-person's own process" '[ "$(cat /proc/$p/comm)" = sw-person ] && [[ $sock_ == socket:* ]]'
    check "nobody else has the core's socket" '[ "$(ls -l /proc/[0-9]*/fd 2>/dev/null | grep -cF "$sock_")" = 1 ]'
    a="$(theirs "^/bin/bash .*stillwater-autostart$" | head -1)"
    echo "INFO person $p, setup $a told $(tr '\0' '\n' </proc/$a/environ | grep MYSHELL_COMPOSITOR_PID): $(tr '\0' ' ' </proc/$a/cmdline)"
    check "the setup waits for it" 'tr "\\0" "\\n" </proc/$a/environ | grep -qx MYSHELL_COMPOSITOR_PID=$p'
    check "their login shell's environment (snaps, Flatpaks)" 'x="$(env -i HOME="$HOME" PATH=/usr/bin:/bin bash -l -c "echo \$XDG_DATA_DIRS")"; [ -z "$x" ] || tr "\\0" "\\n" </proc/$a/environ | grep "^XDG_DATA_DIRS=" | grep -qF "${x##*:}"'
    check "their lock is the installed one" 'tr "\\0" "\\n" </proc/$a/environ | grep -q "^MYSHELL_LOCK_BIN=/.*stillwater-lock"'
    shot session
    # A core that goes: the setup is the same one, and starts again what was tied to the core (its on_new_core).
    d="$(theirs stillwater-settingsd | head -1)"
    fi="$(theirs "^[^ ]*/stillwater-files-neo --service" | head -1)"
    kill -9 $corePid; soon "their session waits" 5 '[ "$(helped "$me waits")" = 1 ]'
    ac="$(grep -c "^.autocorrect. compositor does not" $s)"
    next_core 1; sleep 1; one; abc; must "in again" 25 'status | grep -qx "display: $me signed in" && up'
    check "the same setup and settingsd" 'lives $p && lives $a && lives $d'
    # (this one isn't root's, so a core turns it away, and it is tried a few times)
    soon "autocorrect was started on the new core too" 12 '[ "$(grep -c "^.autocorrect. compositor does not" $s)" -gt "$ac" ]'
    sleep 3; check "and the same Files" '[ -n "$fi" ] && lives $fi && [ "$(theirs "^[^ ]*/stillwater-files-neo --service")" = "$fi" ]'
    check "no second settingsd was tried" '! grep -a "supervisor: started" core.log | grep -q .'
    sleep 1; shot session-again
    wm "$me" 0.5 QUIT_COMPOSITOR >/dev/null 2>&1; soon "signed out" 10 'status | grep -q "no one is in"'
    soon "nothing of theirs runs on" 10 '[ -z "$(theirs stillwater-settingsd)$(theirs stillwater-files-neo)$(theirs stillwater-person)$(theirs stillwater-autostart)" ]'
    ;;
faults)
    # A program the interface looks after, as settingsd is.
    mkdir -p "home-$me/.config/stillwater"; echo "kept=exec sleep 173.25" >"home-$me/.config/stillwater/components.conf"
    begin
    must "without the helper: the login screen all the same" 40 'log "session locked"'
    soon "and it is said" 3 'log "no answer from myshell-userswitchd"'
    helper; soon "it is asked again" 10 '[ "$(helped LIST)" -ge 1 ]'; sleep 1
    touch elsewhere; one; abc; soon "signed in elsewhere: not here" 8 'log "ERR elsewhere"'; sleep 1; shot elsewhere
    check "nobody is in" 'status | grep -q "no one is in"'
    rm elsewhere; sleep 1; abc; into "$me"
    soon "the desktop" 12 'log "display: the desktop after"'; sleep 1
    # The interface dies: its keeper is their own process, not the helper.
    n="$(grep -c . helper.log)" one="$(field pid)" theirs="$(pgrep -f "^$here/build/probe/key_probe 200" | head -1)"
    kill -9 "$one"; soon "killed: another comes" 15 "up && [ \"\$(field pid)\" != $one ]"
    check "nobody asked root for it" '[ "$(grep -c . helper.log)" = "$n" ]'
    check "the setup isn't run again" '[ "$(cat $me/setup.txt)" = begun ]'
    sleep 1; shot again; check "their window stays" '[ "$(green again)" -gt 15 ]'
    # A new relay: the person and their programs stay.
    canvases() { t "$me" plugin status | sed -n 's/^canvases: \([0-9]*\).*/\1/p'; }
    kept="$(pgrep -fx "sleep 173.25")"; drawn="$(canvases)"
    check "what the interface looks after runs, once" '[ "$(echo "$kept" | grep -c .)" = 1 ]'
    two_="$(field pid)"; { cat "$split/librelay.so"; echo x; } >relay.new; mv relay.new relay.so
    soon "a new relay takes over" 25 "up && [ \"\$(field pid)\" != $two_ ]"
    sleep 3; check "nothing of the old interface stays on screen" '[ -n "$drawn" ] && [ "$(canvases)" = "$drawn" ]'
    echo "canvases: $drawn before, $(canvases) after"
    check "what it looks after is the same one, not started again" '[ -n "$kept" ] && [ "$(pgrep -fx "sleep 173.25")" = "$kept" ]'
    check "the same person" 'status | grep -qx "display: $me signed in"'
    check "their session as it was" '[ "$(cat $me/setup.txt)" = begun ] && [ "$(helped PERSON)" = 2 ]'
    check "msg from their side" 't $me plugin status | grep -q "^interface: up"'
    check "the shell's socket" 'wm $me 1 GET_WINDOWS | grep -qE "\[(0, )*1"'
    # Their own process dies.
    p="$(pgrep -f "^$split/stillwater-person $run/setup.sh")"
    kill -9 $p; soon "their process killed: the login screen" 12 'status | grep -q "no one is in" && shows "the login screen"'
    soon "the helper ends the rest" 5 '[ "$(helped "LOGOUT $me")" = 1 ]'
    # The login screen dies.
    sleep 1; l="$(pgrep -P "$corePid" -f 'stillwater-lock --greeter')"; kill -9 $l
    soon "the login screen killed: another" 10 'n=$(pgrep -P $corePid -f "stillwater-lock --greeter"); [ -n "$n" ] && [ "$n" != "$l" ]'
    sleep 2.5; shot login; check "nothing shows between" '[ "$(green login)" -lt 3 ]'
    one; abc; into "$me"
    soon "in again" 12 '[ "$(grep -ac "display: the desktop after" core.log)" = 2 ]'
    kill -TERM $corePid; soon "the core ends: their process does" 12 '! pgrep -f "^$split/stillwater-person $run/setup.sh"'
    pkill -fx "sleep 173.25"  # (theirs, left by the killed ones)
    ;;
again)
    qt_() { find /usr/lib* -name "libQt6$1.so.6" 2>/dev/null | head -1; }
    g++ -O1 "$here/scripts/probe/qt_window.cpp" -o qtwin "$(qt_ Widgets)" "$(qt_ Gui)" "$(qt_ Core)" || fail "no Qt window"
    windows() { t "$me" windows | grep -c "$1"; }
    apps="home-$me/.local/share/applications"; mkdir -p "$apps" "home-$me/.config/stillwater"
    # `other` leaves a program behind when it ends, in a scope of the account's real service manager, as the launcher makes one.
    real="XDG_RUNTIME_DIR=/run/user/$uid DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/bus"
    printf '#!/bin/sh\nexec env -u LD_PRELOAD %s systemd-run --user --scope --quiet --collect --unit=app-myshell-otherapp-$$.scope -- env XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" LD_PRELOAD="$LD_PRELOAD" sh -c "sleep 171.5 & exec %s/build/probe/key_probe 140"\n' "$real" "$here" >otherapp
    printf '#!/bin/sh\necho "$0 $*" >>%s/calls.log\ncase "$*" in *app-myshell-otherapp-*) exec env -u LD_PRELOAD %s /usr/bin/systemctl "$@";; esac\nexit 1\n' "$run" "$real" >bin/systemctl
    chmod +x otherapp bin/systemctl
    for n in chosen other; do printf '[Desktop Entry]\nType=Application\nName=%s\nExec=env PROBE_APP_ID=%s %s\n' $n $n "$([ $n = chosen ] && echo "$here/build/probe/key_probe 140" || echo "$run/otherapp")" >"$apps/$n.desktop"; done
    echo -other >"home-$me/.config/stillwater/keep_apps.conf"
    helpers() { pgrep -fx 'sleep 171.5' | wc -l; }
    export HELPER_AGAIN=25; helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"
    soon "their desktop" 12 'log "session unlocked"'
    t $me plugin skiabar on >/dev/null  # (the card is a notification)
    theirs="$(session)" x="$(sed -n 's/^DISPLAY=//p' $me/env.txt)"
    secs=150 of "$me" env HOME="$run/home-$me" QT_QPA_PLATFORM=wayland QT_WAYLAND_RECONNECT=1 ./qtwin >qtwin.log 2>&1 &
    secs=150 of "$me" sh -c 'while echo x; do sleep 0.5; done >job.txt' &
    secs=150 of "$me" env HOME="$run/home-$me" DISPLAY="$x" xterm -class behindx -e sleep 150 >xterm.log 2>&1 &
    secs=150 of "$me" env PROBE_APP_ID=kept "$split/stillwater-between" "$here/build/probe/key_probe" 150 >kept.log 2>&1 &
    soon "an X11 window, and one behind the go-between" 10 '[ "$(windows behindx)" -gt 0 ] && [ "$(windows kept)" -gt 0 ]'
    pidof_() { t "$me" plugin launches | sed -n "s/^window .* pid=\([0-9]*\).* app=$1\b.*/\1/p"; }
    k="$(pgrep -fx "$here/build/probe/key_probe 150" | head -1)" xt="$(pgrep -f "^xterm -class behindx" | head -1)"
    t "$me" plugin launches >launches.txt
    check "it is itself, not the go-between" '[ "$(pidof_ kept)" = "$k" ]'
    check "and the X11 one is xterm" '[ "$(pidof_ behindx)" = "$xt" ]'
    for n in chosen other; do t "$me" plugin launch $n.desktop >/dev/null; soon "$n opens" 10 '[ "$(windows $n)" -gt 0 ]'; done
    c="$(pidof_ chosen)" o="$(pidof_ other)"
    at_() { tr '\0' '\n' <"/proc/$1/environ" | sed -n 's/^WAYLAND_DISPLAY=//p'; }
    check "an app behind the go-between, the one taken out not" '[[ "$(at_ $c)" = wayland-between-* ]] && [ "$(at_ $o)" = wayland-stillwater ]'
    soon "a Qt window" 10 '[ "$(windows qtwin)" -gt 0 ]'
    sleep 2.5; q="$(pgrep -fx ./qtwin)"
    # One that connects as the core is ending: to one that won't read it any more.
    kill -STOP $corePid; sleep 0.3
    secs=150 of "$me" env PROBE_APP_ID=between "$here/build/probe/key_probe" 150 >between.log 2>&1 &
    sleep 0.7
    kill -9 $corePid
    soon "their session waits" 5 '[ "$(helped "$me waits")" = 1 ]'
    soon "its interface is gone" 3 '! pgrep -P $theirs -f stillwater-interface'
    a=$(wc -l <job.txt); next_core 1
    soon "everything of theirs is there, their job goes on" 3 'lives $theirs && lives $q && [ "$(wc -l <job.txt)" -gt $((a + 1)) ]'
    check "nobody is in without a password" 'status | grep -qx "display: no one is in" && shows "the login screen"'
    sleep 1; one; key 48 48 28; sleep 1.2
    check "nor with a wrong one" 'status | grep -qx "display: no one is in"'
    abc; must "in again" 25 "status | grep -qx 'display: $me signed in' && up"
    check "the same session: nothing started twice" '[ "$(session)" = "$theirs" ] && [ "$(cat $me/setup.txt)" = begun ] && [ "$(helped "$me goes on")" = 1 ]'
    check "its interface has what the last one left" 'log "session is from the core before"'
    soon "the Qt window is back, the same process" 12 '[ "$(windows qtwin)" -gt 0 ] && [ "$(pgrep -fx ./qtwin)" = "$q" ]'
    soon "the X11 window and the one behind the go-between too" 8 'lives $k && lives $xt && [ "$(pidof_ kept)" = "$k" ] && [ "$(pidof_ behindx)" = "$xt" ]'
    soon "the app as well; the one taken out ended" 5 'lives $c && [ "$(pidof_ chosen)" = "$c" ] && ! lives $o'
    check "what that one had started runs on" '[ "$(helpers)" = 1 ]'
    soon "one that connected to the core that was ending is here" 12 '[ "$(windows between)" -gt 0 ]'
    soon "their desktop is on screen" 12 'log "session unlocked"'
    sleep 1; shot again
    command -v xwayland-satellite >/dev/null && soon "X11 again, on the same display" 8 'pgrep -P "$(pgrep -P $theirs -f "xwayland-satellite $x")" Xwayland' && sleep 1 &&
        check "for good" 'pgrep -P "$(pgrep -P $theirs -f "xwayland-satellite $x")" Xwayland && ! grep -q "server already running" person-$me.log'
    check "msg from their side" 't $me plugin status | grep -q "^interface: up"'
    check "the shell's socket" 'wm $me 1 GET_WINDOWS | grep -q "\["'
    h="$(pgrep -fx 'sleep 171.5')"; soon "a card names it" 14 't $me plugin comeback | grep -q "^card"'
    t $me plugin comeback open >/dev/null
    soon "opened again: a new one, the old one's program is stopped" 12 '[ "$(windows other)" = 1 ] && [ "$(helpers)" = 1 ] && [ "$(pgrep -fx "sleep 171.5")" != "$h" ]'
    t "$me" plugin launch other.desktop >/dev/null; sleep 1.5
    check "only once" '[ "$(grep -c "stop.*otherapp" calls.log)" = 1 ] && [ "$(helpers)" -ge 1 ] && lives $c'
    for s in $(env $real systemctl --user list-units --plain --no-legend 'app-myshell-otherapp-*' | cut -d' ' -f1); do env $real systemctl --user stop "$s"; done
    ;;
places)
    qt_() { find /usr/lib* -name "libQt6$1.so.6" 2>/dev/null | head -1; }
    g++ -O1 "$here/scripts/probe/qt_window.cpp" -o qtwin "$(qt_ Widgets)" "$(qt_ Gui)" "$(qt_ Core)" || fail "no Qt window"
    mkdir -p "home-$me/.local/share/applications" "home-$me/.config/stillwater"
    printf '[Desktop Entry]\nType=Application\nName=Their app\nExec=env PROBE_APP_ID=theirs %s/build/probe/key_probe 200\n' "$here" >"home-$me/.local/share/applications/theirs.desktop"
    # Every window by its app: the workspace (and its number), its place, whether it is in the tray; which workspace is shown and who has the keys.
    where() { t "$me" plugin windows | python3 -I -c '
import json, sys
j = json.load(sys.stdin); out = []
for i, w in enumerate(j["workspaces"]):
    for x in w["windows"]:
        out.append(f"{x["app_id"]}: ws {i} fixed {w.get("fixed", 0)} {x["x"]},{x["y"]} {x["width"]}x{x["height"]}" + (" keys" if x["focused"] else ""))
out += [f"{x["app_id"]}: tray" for x in j.get("minimized", [])]
print("\n".join(sorted(out))); print("shown", j.get("active"))'; }
    win() { t "$me" plugin windows | python3 -I -c 'import json, sys; print(next(x["id"] for w in json.load(sys.stdin)["workspaces"] for x in w["windows"] if x["app_id"] == sys.argv[1]))' "$1"; }
    export HELPER_AGAIN=25; helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; theirs="$(session)"
    soon "their desktop" 12 'log "session unlocked"'
    t $me plugin skiabar on >/dev/null; sleep 1.5
    for n in 1 2 3 4 5 6; do
        ln qtwin "qw$n"; secs=150 of "$me" env HOME="$run/home-$me" QT_QPA_PLATFORM=wayland QT_WAYLAND_RECONNECT=1 sh -c './"$0"; echo "ended: $?"' "qw$n" >"qw$n.log" 2>&1 &
        until_ 8 "win qw$n"; sleep 0.4
    done
    sleep 0.6
    wm $me 0.3 "MOVE_WINDOW_TO_FIXED_WORKSPACE $(win qw3) 4" >/dev/null
    wm $me 0.3 "MOVE_WINDOW_TO_FIXED_WORKSPACE $(win qw5) 7" >/dev/null
    wm $me 0.3 "MINIMIZE_WINDOW $(win qw6)" >/dev/null
    wm $me 0.3 "FOCUS_WINDOW $(win qw2)" >/dev/null
    sleep 3; where >before.txt; shot before; cat before.txt | sed 's/^/INFO /'
    check "seven windows, two of them numbered, one in the tray" '[ "$(grep -c : before.txt)" = 7 ] && grep -q "fixed 4" before.txt && grep -q "fixed 7" before.txt && grep -q "qw6: tray" before.txt'
    kill -9 $corePid; soon "their session waits" 5 '[ "$(helped "$me waits")" = 1 ]'
    next_core 1; sleep 1; one; abc; must "in again" 25 "status | grep -qx 'display: $me signed in' && up"
    soon "all but the one that ended are back" 12 '[ "$(where | grep -c "^qw")" = 6 ]'
    sleep 1; where >rest.txt; sed 's/^/INFO /' rest.txt
    check "without it the others lie as they did: one over the other, the third beside them, the keys where they were" 'python3 -I -c "
import re
p = {m[1]: (int(m[2]), int(m[3])) for m in re.finditer(r\"(qw[124]): ws 1 fixed 0 (\\d+),(\\d+)\", open(\"rest.txt\").read())}
assert p[\"qw1\"][0] == p[\"qw2\"][0] < p[\"qw4\"][0] and p[\"qw1\"][1] < p[\"qw2\"][1]" && grep -q "^qw2.* keys" rest.txt && grep -qx "shown 1" rest.txt'
    soon "a card names it" 14 't $me plugin comeback | grep -q "^card"'
    sleep 1; shot card; t $me plugin comeback | sed 's/^/INFO /'
    check "it alone" '[ "$(t $me plugin comeback | grep -c ^ended:)" = 1 ] && grep -aq "comeback: ended: Their app" core.log person-$me.log'
    t $me plugin comeback open >/dev/null
    soon "opened again" 12 'where | grep -q "^theirs"'
    sleep 2.5; where >after.txt; shot after
    # (the keys are the one's that was opened last)
    check "everything is where it was" 'diff <(sed "s/ keys//" before.txt) <(sed "s/ keys//" after.txt)'
    ;;
enough)
    export HELPER_AGAIN=25; helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; theirs="$(session)"
    kill -9 $corePid; soon "their session waits" 5 '[ "$(helped "$me waits")" = 1 ]'
    next_core 1; sleep 1; one; abc; must "in again" 25 "status | grep -qx 'display: $me signed in' && up"
    # Again: what was kept may be why.
    kill -9 $corePid
    soon "a second core gone: their session isn't kept" 8 '! lives $theirs && [ "$(helped "$me: enough")" = 1 ]'
    next_core 2; sleep 1; one; abc; into "$me"
    check "in with a session made anew" '[ "$(session)" != "$theirs" ] && [ "$(grep -c begun $me/setup.txt)" = 2 ]'
    ;;
restart)
    # A new build of the core, again and again within ten minutes (stillwater-system-setup display restart).
    export HELPER_AGAIN=25; helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; theirs="$(session)"
    for n in 1 2 3; do
        python3 -I -c 'import socket, sys; s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(b"RESTARTING\n"); s.recv(9)' "$run/helper.sock"
        kill -9 $corePid; soon "restarted ($n): their session waits" 5 '[ "$(helped "$me waits")" = $n ]'
        next_core $n; sleep 1.2; [ $n != 1 ] || shot people
        one; [ $n != 1 ] || { sleep 1; shot signedin; }
        abc; must "in again" 25 "status | grep -qx 'display: $me signed in' && up"
        check "the same session" '[ "$(session)" = "$theirs" ] && [ "$(cat $me/setup.txt)" = begun ]'
    done
    ;;
crash)
    apps="home-$me/.local/share/applications"; mkdir -p "$apps"
    printf '[Desktop Entry]\nType=Application\nName=Harbour Chart\nExec=env PROBE_APP_ID=chart %s/build/probe/key_probe 140\n' "$here" >"$apps/chart.desktop"
    printf '[Desktop Entry]\nType=Application\nName=Second\nExec=env PROBE_APP_ID=second %s/build/probe/key_probe 140\n' "$here" >"$apps/second.desktop"
    export HELPER_AGAIN=25 MYSHELL_CORE_HEADLESS_CRASH="$run/crash"; helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"; theirs="$(session)"
    t $me plugin skiabar on >/dev/null
    t $me plugin launch chart.desktop >/dev/null; soon "an app" 10 't $me windows | grep -q chart'; sleep 3
    p="$(t "$me" plugin launches | sed -n 's/^window .* pid=\([0-9]*\).* app=chart\b.*/\1/p')"
    b="$(pgrep -x "between-$p")"; check "its go-between" '[ -n "$b" ]'
    # That app's next commit is the core's last: it is told to draw by a new size.
    echo "commit segv $b" >crash; t $me plugin launch second.desktop >/dev/null
    soon "the core goes" 15 '! lives $corePid'
    soon "their session waits" 5 '[ "$(helped "$me waits")" = 1 ]'
    sed -n 's/^crash: /INFO /p' core.log
    next_core 1; sleep 1; one; abc; must "in again" 25 "status | grep -qx 'display: $me signed in' && up"
    said() { cat person-$me.log core.log | grep -a "comeback: the last core:"; }
    soon "they are told" 15 'said | grep -q "segmentation fault, serving Harbour Chart"'
    said | sed 's/^/INFO /'; sleep 1; shot told
    check "once, with the request" '[ "$(said | wc -l)" = 1 ] && said | grep -q "wl_surface.commit"'
    check "nothing is left for the next core" '[ -z "$(find home/state -name crash.now)" ]'
    ;;
vain)
    helper; begin
    must "the login screen is up" 40 'log "session locked"'
    sleep 1; one; abc; into "$me"
    theirs="$(pgrep -f "^$split/stillwater-person $run/setup.sh")"
    kill -9 $corePid; sleep 2
    check "their session waits" 'kill -0 $theirs && [ "$(helped "$me waits")" = 1 ]'
    soon "no core comes: it ends" 10 '! lives $theirs'
    check "the helper says why" '[ "$(helped "$me: no core came")" = 1 ]'
    ;;
esac
# (xwayland-satellite panics by itself when its display goes: src/server/mod.rs is its own.)
check "no crash" '! grep -aE "panicked at|SIGSEGV|AddressSanitizer|Segmentation" core*.log person-*.log | grep -v "src/server/mod.rs"'
echo finished
