#!/usr/bin/env bash
# stillwater-system-setup: turns on the machine's root services whose files are already in place
# (put there by system/install.sh, or by a release's install.sh --system), and takes them off.
# Installed as $PREFIX/libexec/stillwater/stillwater-system-setup; it finds $PREFIX from where it
# is. system/lib.sh sources this file for the folders (sw_paths) without running anything.
#
#   stillwater-system-setup activate SERVICE [ARGS]   turn one on (systemd, PAM, polkit, udev):
#       userswitch [PRIMARY [USER...]]   sign-in to other accounts; with names, writes who may switch
#       storage                          the apps' encrypted storage, unlocked at sign-in (unless `pam off`)
#       net                              the network broker Stillwater's parts and plugins go through
#       wasm-compiler                    apps' WebAssembly compiled ahead of time
#       netmon | scaphandre              per-app network counters | per-app energy
#       ddc                              external monitors' brightness (DDC/CI: i2c-dev, uaccess)
#       input                            /dev/uhid for root only (no made-up keyboards)
#       charge-limit | fan               a Chromebook EC's charge band | fan curve (need ectool)
#       memory | tuned                   this machine's memory and power tuning (see each)
#   stillwater-system-setup remove SERVICE...         stop it, disable it and delete its files
#   stillwater-system-setup pam on|off|status         app storage's unlock at sign-in
#   stillwater-system-setup fingerprint on|off|status pam_fprintd in the system's PAM stack (the
#                                                     polkit prompt, sudo, su): a finger or the password
#   stillwater-system-setup signin-password on|off|status   the login screen (GDM) takes the password
#                                                     only, no face or finger: it's what opens the
#                                                     keyring and the apps' storage. The lock screen,
#                                                     sudo and polkit keep theirs
#   stillwater-system-setup keyboards on|off|status   keep every keyboard's keys from programs that read
#                                                     the device itself (off as shipped: it stops
#                                                     OpenRazer's lighting and macros)
#   stillwater-system-setup autologin on|off|status   GDM signs the first `primary` account in by itself
#   stillwater-system-setup display try|on|off|restart|status Stillwater's own login screen, the core in an account of its
#                                                     own (docs/split-plan.md, section 15). try: now, on virtual
#                                                     terminal 8, beside what is there (Ctrl+Alt+F8 there,
#                                                     Ctrl+Alt+F1, F2 back); on: from the next start GDM or SDDM signs
#                                                     that account in by itself (their own screen comes if it can't
#                                                     run); off: as before. restart: the core alone, for a new build of it: who is
#                                                     signed in gives their password and has their windows back (docs/split-plan.md,
#                                                     section 18). `display state`: for programs, no root
#   stillwater-system-setup sw0 on|off|status         an interface of its own for what Stillwater's parts and plugins send
#                                                     (docs/network.md): firewalls, routes and Wireshark see it apart
#   stillwater-system-setup polkit                    the on-screen person's polkit rules, again
#
# Where things go: units, udev rules, tmpfiles and sysctl snippets in $PREFIX/lib/... for /usr and
# /usr/local (systemd reads both), else in /etc. Never another package's file, except where that
# package reads nothing else: memory's /etc/uresourced.conf and tuned's /etc/tuned/ppd.conf (both
# kept as .orig first; those two services are this machine's tuning, not part of a release).

sw_paths() {  # PREFIX
    PREFIX=$1
    BINDIR=$PREFIX/bin
    LIBEXECDIR=$PREFIX/libexec
    DATADIR=$PREFIX/share
    SETUP=$LIBEXECDIR/stillwater/stillwater-system-setup
    SYSTEM_DATA=$DATADIR/stillwater/system          # what setup copies or fills in at activation
    MANIFEST_DIR=$DATADIR/stillwater-core/manifest.d
    PAM_MODULE=$PREFIX/lib/stillwater/pam/pam_stillwater_storage.so
    case $PREFIX in
        /usr | /usr/local)
            UNITDIR=$PREFIX/lib/systemd/system UDEVDIR=$PREFIX/lib/udev/rules.d
            TMPFILESDIR=$PREFIX/lib/tmpfiles.d SYSCTLDIR=$PREFIX/lib/sysctl.d
            MODULESLOADDIR=$PREFIX/lib/modules-load.d SYSUSERSDIR=$PREFIX/lib/sysusers.d
            ZRAMDIR=$PREFIX/lib/systemd/zram-generator.conf.d ;;
        *)
            UNITDIR=/etc/systemd/system UDEVDIR=/etc/udev/rules.d
            TMPFILESDIR=/etc/tmpfiles.d SYSCTLDIR=/etc/sysctl.d
            MODULESLOADDIR=/etc/modules-load.d SYSUSERSDIR=/etc/sysusers.d
            ZRAMDIR=/etc/systemd/zram-generator.conf.d ;;
    esac
    if [[ $PREFIX == /usr ]]; then DBUSDIR=/usr/share/dbus-1/system.d; else DBUSDIR=/etc/dbus-1/system.d; fi
    SLEEPDIR=/usr/lib/systemd/system-sleep            # the only folder systemd-sleep reads everywhere
}

# Sourced by system/lib.sh: the folders only.
[[ ${BASH_SOURCE[0]} == "$0" ]] || return 0

set -euo pipefail
[[ $EUID -eq 0 || "$*" == "display state" || "$*" == "pam status" ]] || exec sudo "$0" "$@"
sw_paths "$(dirname "$(dirname "$(dirname "$(readlink -f "$0")")")")"
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

relabel() { command -v restorecon >/dev/null && restorecon -R "$@" 2>/dev/null; return 0; }
relabel_service() {  # SERVICE: every file its manifest lists (SELinux)
    local m=$MANIFEST_DIR/system-$1
    [[ -f $m ]] && mapfile -t _files <"$m" && ((${#_files[@]})) && relabel "${_files[@]}" "$m"
    return 0
}
has_unit() { systemctl cat "$1" >/dev/null 2>&1; }

# Files of ours from before they moved (units and snippets used to go to /etc). A unit left in
# /etc/systemd/system would override the new one, so it goes, disabled first; enabling again
# afterwards links the new one. PATTERN: what the old file has in it, so only our own goes.
retire_etc_units() {  # PATTERN UNIT...
    local pattern=$1 u f; shift
    [[ $UNITDIR == /etc/systemd/system ]] && return 0
    for u; do
        f=/etc/systemd/system/$u
        [[ -f $f && ! -L $f ]] && grep -qE "$pattern" "$f" || continue
        systemctl disable --quiet "$u" 2>/dev/null || true
        rm -f "$f"
        echo "  $u: moved from /etc/systemd/system to $UNITDIR"
    done
    return 0
}
moved() {  # OLD NEW: OLD is ours from before; gone once NEW is somewhere else
    [[ $1 != "$2" && -e $1 && ! -L $1 ]] || return 0
    rm -f "$1" && echo "  $1: moved to $2"
}

# ---- userswitch -----------------------------------------------------------------------------

# The distribution's PAM stacks: Fedora/RHEL (authselect's password-auth, then postlogin),
# Debian/Ubuntu/openSUSE (common-*), Arch (system-login).
pam_stack() {
    local d
    for d in /etc/pam.d /usr/lib/pam.d; do
        [[ -e $d/password-auth ]] && { echo "password-auth password-auth password-auth post"; return; }
    done
    for d in /etc/pam.d /usr/lib/pam.d; do
        [[ -e $d/common-auth ]] && { echo "common-auth common-account common-session -"; return; }
    done
    for d in /etc/pam.d /usr/lib/pam.d; do
        [[ -e $d/system-login ]] && { echo "system-login system-login system-login -"; return; }
    done
    return 1
}

put_pam() {  # FILE NAME: /etc/pam.d/NAME, only when it changed
    cmp -s "$1" "/etc/pam.d/$2" && return 0
    install -m 644 "$1" "/etc/pam.d/$2"
    echo "  /etc/pam.d/$2"
}

write_switch_pam() {
    local stack _ acct sess post tmp
    if ! stack=$(pam_stack); then
        echo "  PAM: no password-auth, common-auth or system-login here: /etc/pam.d/myshell-switch not written" >&2
        echo "       (switching to another account can't check its password)" >&2
        return 0
    fi
    read -r _ acct sess post <<<"$stack"
    tmp=$(mktemp)
    # First the one the other names, so it's there when the other is read.
    sed -e "s/@ACCOUNT@/$acct/" "$SYSTEM_DATA/stillwater-password.pam.in" >"$tmp"
    put_pam "$tmp" stillwater-password
    sed -e "s/@ACCOUNT@/$acct/; s/@SESSION@/$sess/; s|@PAM_MODULE@|$PAM_MODULE|" \
        -e "$([[ $post == post ]] && echo 's/^@POST@//; /^@NOPOST@/d' || echo '/^@POST@/d; s/^@NOPOST@//')" \
        "$SYSTEM_DATA/myshell-switch.pam.in" >"$tmp"
    put_pam "$tmp" myshell-switch
    rm -f "$tmp"
}

switch_conf() {  # PRIMARY USER...
    local primary=$1; shift
    sed "s/^primary = .*/primary = $primary/; s/^users = .*/users = $*/" \
        "$SYSTEM_DATA/user-switch.conf.example" >/etc/myshell/user-switch.conf
}

activate_userswitch() {
    retire_etc_units 'myshell-userswitchd|myshell-userswitch' myshell-userswitch.socket myshell-userswitch.service
    install -d /etc/myshell
    write_switch_pam
    local conf=/etc/myshell/user-switch.conf
    if (($#)); then
        switch_conf "$@"
    elif [[ ! -f $conf ]]; then
        switch_conf "${SUDO_USER:-root}"
    fi
    chmod 644 "$conf"
    "$LIBEXECDIR/myshell/myshell-polkit-rules"
    relabel_service userswitch
    relabel /etc/pam.d/myshell-switch /etc/pam.d/stillwater-password /etc/myshell
    systemctl daemon-reload
    systemctl enable --quiet myshell-userswitch.socket
    # A running helper holds people's sessions open: restarting it signs them all out. Started
    # only when it isn't running; otherwise the new one runs from the next boot (or now, with
    # systemctl restart myshell-userswitch.service from the login screen).
    if systemctl is-active --quiet myshell-userswitch.service; then
        echo "  myshell-userswitchd: the running one keeps going (the new one runs from the next boot)"
    else
        systemctl restart myshell-userswitch.socket
    fi
    echo "  who may switch ($conf):"
    grep -v '^#' "$conf" | sed '/^$/d; s/^/    /'
}

# ---- display: the core as the display manager -------------------------------------------------------

DISPLAY_ACCOUNT=stillwater
DISPLAY_HOME=/var/lib/stillwater-display
DISPLAY_UNIT=stillwater-display.service
DISPLAY_VT=/run/stillwater-display.vt
DISPLAY_SESSION=/usr/share/wayland-sessions/stillwater-display.desktop  # there only while it is on
DISPLAY_ACCOUNTSSERVICE=/var/lib/AccountsService/users/$DISPLAY_ACCOUNT
DISPLAY_MARK="stillwater-system-setup display"

# Lines of ours in a login manager's own file, at the top of SECTION between two marks; its own lines for the same keys are
# set aside with a mark, not lost. ini_drop takes out exactly that, whatever else was changed in the file since.
ini_put() {  # FILE SECTION KEY=VALUE...
    local f=$1 section=$2 tmp made=0
    shift 2
    ini_drop "$f"
    [[ -e $f ]] || { install -D -m 644 /dev/null "$f"; made=1; }
    tmp=$(mktemp "$f.XXXXXX")
    cp -p "$f" "$tmp"
    awk -v section="[$section]" -v mark="$DISPLAY_MARK" -v made=$made -v lines="$(printf '%s\n' "$@")" '
        function block(head) {
            print "# >>> " mark (made ? " (made this file)" : "")
            if (head) print section
            print lines
            print "# <<< " mark
            done = 1
        }
        BEGIN { n = split(lines, l, "\n"); for (i = 1; i <= n; i++) { k = l[i]; sub(/=.*/, "", k); ours[k] = 1 } }
        /^[ \t]*\[/ { t = $0; gsub(/^[ \t]+|[ \t]+$/, "", t); in_it = t == section; print; if (in_it && !done) block(0); next }
        in_it { k = $0; if (k ~ /=/) { sub(/[ \t]*=.*/, "", k); sub(/^[ \t]+/, "", k); if (k in ours) { print "#stillwater-was# " $0; next } } }
        { print }
        END { if (!done) block(1) }' "$f" >"$tmp" && mv -f "$tmp" "$f" || { rm -f "$tmp"; return 1; }
    relabel "$f"
}
ini_drop() {  # FILE
    local f=$1 tmp made
    ini_has "$f" || return 0
    made=$(grep -c "^# >>> $DISPLAY_MARK (made this file)" "$f" || true)
    tmp=$(mktemp "$f.XXXXXX")
    cp -p "$f" "$tmp"
    sed -e "/^# >>> $DISPLAY_MARK/,/^# <<< $DISPLAY_MARK/d" -e 's/^#stillwater-was# //' "$f" >"$tmp" && mv -f "$tmp" "$f" || { rm -f "$tmp"; return 1; }
    if ((made)) && ! grep -q '[^[:space:]]' "$f"; then rm -f "$f"; else relabel "$f"; fi
}
ini_has() { grep -qs "^# >>> $DISPLAY_MARK" "$1"; }

display_manager() {  # gdm, sddm, another's name, or none
    local u
    u=$(basename "$(readlink /etc/systemd/system/display-manager.service 2>/dev/null || echo none)" .service)
    [[ $u == gdm3 ]] && u=gdm
    echo "$u"
}
gdm_conf() { if [[ -d /etc/gdm3 ]]; then echo /etc/gdm3/custom.conf; else echo /etc/gdm/custom.conf; fi; }
SDDM_CONF=/etc/sddm.conf  # read after sddm.conf.d: what is in it wins
display_boots() { ini_has "$(gdm_conf)" || ini_has "$SDDM_CONF"; }
display_runs() {  # by the unit (`try`), or in the session a login manager started
    systemctl is-active --quiet "$DISPLAY_UNIT" && { echo try; return; }
    pgrep -u "$DISPLAY_ACCOUNT" -x stillwater-core >/dev/null 2>&1 && { echo boot; return; }
    echo no
}

activate_display() {
    relabel_service display
    systemctl daemon-reload
    udevadm control --reload 2>/dev/null || true
    echo "  display: installed, not running (stillwater-system-setup display try)"
}

display_missing() {  # a line per file that isn't there
    local f
    for f in "$BINDIR/stillwater-core" "$BINDIR/stillwater-interface" "$BINDIR/stillwater-person" "$PREFIX/lib/stillwater/libstillwater-relay.so" "$LIBEXECDIR/myshell/myshell-userswitchd" \
        "$UNITDIR/$DISPLAY_UNIT" "$SYSTEM_DATA/stillwater-display.pam" "$SYSTEM_DATA/stillwater-display.desktop" \
        /etc/pam.d/myshell-switch /etc/myshell/user-switch.conf; do
        [[ -e $f ]] || echo "$f"
    done
}

display_ready() {  # what `try` and `on` both need; says what is missing
    local missing
    missing=$(display_missing)
    [[ -n $missing ]] && { sed 's/^/  missing: /' <<<"$missing" >&2; echo "(./install.sh, then system/install.sh userswitch display)" >&2; return 1; }
    grep -q '"PERSON"\|PERSON %s' "$LIBEXECDIR/myshell/myshell-userswitchd" || { echo "myshell-userswitchd is an older one (system/install.sh userswitch)" >&2; return 1; }
    if ! getent passwd "$DISPLAY_ACCOUNT" >/dev/null; then
        useradd --system --user-group --home-dir "$DISPLAY_HOME" --shell /bin/bash --comment "Stillwater display" "$DISPLAY_ACCOUNT"
        echo "  the account $DISPLAY_ACCOUNT (no password: nobody can sign in with it)"
    fi
    install -d -m 700 -o "$DISPLAY_ACCOUNT" -g "$DISPLAY_ACCOUNT" "$DISPLAY_HOME"
    # The sound cards and cameras there are now, by the rule for the people who sign in there (74-stillwater-person.rules).
    udevadm control --reload 2>/dev/null && udevadm trigger --action=change --settle --tag-match=uaccess --subsystem-nomatch=drm 2>/dev/null || true
    # It has a session of its own on the screen, and so would have a PipeWire of its own, holding the sound card and the
    # Bluetooth headset that belong to who is signed in: not for this account.
    runuser -u "$DISPLAY_ACCOUNT" -- sh -c 'mkdir -p "$1/.config/systemd/user" && cd "$1/.config/systemd/user" && for u in \
        pipewire.socket pipewire.service pipewire-pulse.socket pipewire-pulse.service wireplumber.service \
        pulseaudio.socket pulseaudio.service; do ln -sfn /dev/null "$u"; done' sh "$DISPLAY_HOME"
    put_pam "$SYSTEM_DATA/stillwater-display.pam" stillwater-display
    relabel /etc/pam.d/stillwater-display "$DISPLAY_HOME"
    if ! grep -qE '^display *=' /etc/myshell/user-switch.conf; then
        printf '# The display\x27s own account (stillwater-system-setup display).\ndisplay = %s\n' "$DISPLAY_ACCOUNT" >>/etc/myshell/user-switch.conf
    fi
    # As that account, before anything changes on the screen: what it can't start would leave an empty terminal there.
    runuser -u "$DISPLAY_ACCOUNT" -- "$LIBEXECDIR/stillwater/stillwater-display" --check || { echo "Stillwater's display can't start: nothing was changed on the screen." >&2; return 1; }
    # The tag for devices that are here already (their permissions are only given again, not changed).
    udevadm control --reload
    udevadm trigger --action=change --tag-match=uaccess
    udevadm settle --timeout=10 2>/dev/null || true
    # The helper that runs may be from before it was installed. It holds the people it signed in: not under them.
    if systemctl is-active --quiet myshell-userswitch.service; then
        if [[ -n $(pgrep -P "$(systemctl show -p MainPID --value myshell-userswitch.service)" || true) ]]; then
            echo "  myshell-userswitchd has somebody signed in: kept as it is (if it is an older one, sign them out and run this again)" >&2
        else
            systemctl restart myshell-userswitch.service
        fi
    fi
    systemctl start myshell-userswitch.socket
}

display_try() {
    display_ready || return 1
    case $(display_runs) in
        try) echo "it runs already: Ctrl+Alt+F8"; return 0 ;;
        boot) echo "it is what this machine started with: nothing to try"; return 0 ;;
    esac
    fgconsole >"$DISPLAY_VT" 2>/dev/null || true
    systemctl reset-failed "$DISPLAY_UNIT" 2>/dev/null || true
    local ok=1
    systemctl start "$DISPLAY_UNIT" || ok=0
    for _ in 1 2 3 4 5 6; do  # started is not up: it may end at once
        ((ok)) || break
        sleep 0.5
        systemctl is-active --quiet "$DISPLAY_UNIT" || ok=0
    done
    if ((!ok)); then
        systemctl stop "$DISPLAY_UNIT" 2>/dev/null || true
        display_back
        journalctl -b -u "$DISPLAY_UNIT" -n 30 --no-pager >&2
        echo "Stillwater's display didn't start (its log is above): back to where you were." >&2
        return 1
    fi
    echo "It is on virtual terminal 8. Ctrl+Alt+F$(cat "$DISPLAY_VT" 2>/dev/null || echo 2) goes back to where you were, Ctrl+Alt+F8 to it."
    echo "Somebody with a session here already can't sign in there too: another account, or sign out of this one first."
    echo "To end it: stillwater-system-setup display off. Its log: journalctl -u $DISPLAY_UNIT"
}

display_back() {  # to the terminal it was started from, if its own is on the screen
    [[ $(fgconsole 2>/dev/null) == 8 && -s $DISPLAY_VT ]] && chvt "$(cat "$DISPLAY_VT")" || true
}

display_on() {
    local dm conf
    dm=$(display_manager)
    case $dm in
        gdm)
            conf=$(gdm_conf)
            if grep -qsE '^[[:space:]]*WaylandEnable[[:space:]]*=[[:space:]]*false' "$conf"; then
                echo "$conf says WaylandEnable=false: GDM would start no Wayland session. Take that line out first." >&2
                return 1
            fi ;;
        sddm) conf=$SDDM_CONF ;;
        *) echo "This machine's login manager is \"$dm\": only GDM and SDDM can be told to start Stillwater's display. Nothing was changed." >&2; return 1 ;;
    esac
    display_ready || return 1
    install -D -m 644 "$SYSTEM_DATA/stillwater-display.desktop" "$DISPLAY_SESSION"
    relabel "$DISPLAY_SESSION"
    if [[ $dm == gdm ]]; then
        # GDM asks AccountsService which session an account has.
        install -d /var/lib/AccountsService/users
        printf '[User]\nSession=stillwater-display\nXSession=stillwater-display\nSystemAccount=true\n' >"$DISPLAY_ACCOUNTSSERVICE"
        chmod 600 "$DISPLAY_ACCOUNTSSERVICE"
        systemctl try-restart accounts-daemon.service 2>/dev/null || true
        ini_put "$conf" daemon AutomaticLoginEnable=true "AutomaticLogin=$DISPLAY_ACCOUNT"
    else
        ini_put "$conf" Autologin "User=$DISPLAY_ACCOUNT" Session=stillwater-display Relogin=false
    fi
    display_status
    echo "Nothing changes until you restart. Back to how it was, any time: $SETUP display off"
    echo "If Stillwater's screen doesn't come up: Ctrl+Alt+F3, sign in, and run that there."
}

display_off() {
    local runs
    runs=$(display_runs)
    ini_drop "$(gdm_conf)"
    ini_drop "$SDDM_CONF"
    rm -f "$DISPLAY_SESSION"
    if [[ -e $DISPLAY_ACCOUNTSSERVICE ]]; then
        rm -f "$DISPLAY_ACCOUNTSSERVICE"
        systemctl try-restart accounts-daemon.service 2>/dev/null || true
    fi
    if [[ $runs == boot ]]; then
        # Whoever is signed in there stays, and can lock and sign in again until then.
        echo "It goes on until you restart."
    else
        # (The helper goes on for the switching there was before.)
        sed -i '/^# The display.s own account (stillwater-system-setup display)\.$/d; /^display *= *'"$DISPLAY_ACCOUNT"'$/d' /etc/myshell/user-switch.conf 2>/dev/null || true
    fi
    display_status
    if [[ $runs == try ]]; then
        # Last: this may be running in a terminal on that very screen, which goes with it.
        trap '' HUP TERM
        display_back
        systemctl stop "$DISPLAY_UNIT" 2>/dev/null || true
        echo "  ended"
    fi
    rm -f "$DISPLAY_VT"
}

# The core alone, ended and started again by what started it. Not a crash (two of those in ten minutes and nobody's
# session is kept), so the helper is told first.
display_restart() {
    [[ $(display_runs) == no ]] && { echo "Stillwater's display isn't running." >&2; return 1; }
    runuser -u "$DISPLAY_ACCOUNT" -- "$LIBEXECDIR/stillwater/stillwater-display" --check || { echo "What is installed can't start: nothing was ended." >&2; return 1; }
    "$LIBEXECDIR/myshell/myshell-userswitchd" --restarting || { echo "The myshell-userswitchd that runs is an older one: nothing was ended. Restart the computer once." >&2; return 1; }
    echo "The screen starts again: give your password there. What isn't kept over it closes."
    # (KILL: asked nicely it would sign everybody out. This terminal may go with it: nothing comes after.)
    pkill -KILL -u "$DISPLAY_ACCOUNT" -x stillwater-core
}

display_status() {
    case $(display_runs) in
        try) echo "  running: on virtual terminal 8" ;;
        boot) echo "  running: started with the machine" ;;
        *) echo "  not running" ;;
    esac
    if display_boots; then
        echo "  at the next start: $(display_manager) starts Stillwater's login screen"
    else
        echo "  at the next start: $(display_manager), as it always did"
    fi
}

display_state() {  # for Settings
    echo "manager=$(display_manager)"
    echo "missing=$(display_missing | tr '\n' ' ')"
    echo "running=$(display_runs)"
    echo "boots=$(display_boots && echo yes || echo no)"
}

# ---- storage --------------------------------------------------------------------------------

STORAGE_PAM_LINES=(
    "-auth       optional    $PAM_MODULE"
    "-password   optional    $PAM_MODULE"
    "-session    optional    $PAM_MODULE"
)
AUTHSELECT_DIR=/etc/authselect/custom/stillwater
AUTHSELECT_BASE=/etc/stillwater/authselect-base
STORAGE_PAM_OFF=/etc/stillwater/storage-pam-off   # `pam off` was asked for: installing again leaves it off
STORAGE_STATE=/var/lib/stillwater-storage         # storaged.cpp's: UID/key once somebody has one

# Lines the earlier install added straight into these files (pam_stillwater_storage.so by name):
# taken out, and the files left as their packages had them. Says whether there were any.
strip_legacy_pam() {
    local f found=1
    for f in /etc/pam.d/gdm-password /etc/pam.d/passwd /etc/pam.d/myshell-switch; do
        [[ -f $f ]] && grep -qE '^-?[a-z]+ +optional +pam_stillwater_storage\.so' "$f" || continue
        sed -i -E '/^-?[a-z]+ +optional +pam_stillwater_storage\.so/d' "$f"
        echo "  $f: the old storage lines taken out"
        found=0
    done
    return $found
}

pam_mode() {
    if command -v pam-auth-update >/dev/null; then echo debian
    elif command -v authselect >/dev/null && authselect current --raw >/dev/null 2>&1; then echo authselect
    else echo manual
    fi
}

pam_on() {
    [[ -f $PAM_MODULE ]] || { echo "  $PAM_MODULE isn't installed (system/install.sh storage)" >&2; return 1; }
    strip_legacy_pam || true
    case $(pam_mode) in
        debian)
            # A pam-auth-update profile: it adds the lines to common-auth/-password/-session,
            # after the password modules, as gnome-keyring's does.
            install -d /usr/share/pam-configs
            cat >/usr/share/pam-configs/stillwater-storage <<EOF
Name: Stillwater app storage (unlocked with your password at sign-in)
Default: yes
Priority: 0
Auth-Type: Additional
Auth:
	optional	$PAM_MODULE
Password-Type: Additional
Password:
	optional	$PAM_MODULE
Session-Type: Additional
Session:
	optional	$PAM_MODULE
EOF
            DEBIAN_FRONTEND=noninteractive pam-auth-update --enable stillwater-storage
            echo "  PAM: pam-auth-update profile stillwater-storage (common-auth, -password, -session)" ;;
        authselect)
            # A custom authselect profile: the current one, everything linked to it except
            # postlogin, which gains the three lines. gdm-password, login and passwd include
            # postlogin after their password checks.
            local cur base feats
            cur=$(authselect current --raw)
            base=${cur%% *} feats=""
            [[ $cur == *" "* ]] && feats=${cur#* }
            if [[ $base != custom/stillwater ]]; then
                rm -rf "$AUTHSELECT_DIR"
                authselect create-profile stillwater -b "$base" --symlink-meta --symlink-nsswitch --symlink-dconf --symlink-pam >/dev/null
                cp --remove-destination "$(readlink -f "$AUTHSELECT_DIR/postlogin")" "$AUTHSELECT_DIR/postlogin"
                install -d "$(dirname "$AUTHSELECT_BASE")"
                echo "$base" >"$AUTHSELECT_BASE"
            fi
            local line
            for line in "${STORAGE_PAM_LINES[@]}"; do
                grep -qxF -- "$line" "$AUTHSELECT_DIR/postlogin" || printf '%s\n' "$line" >>"$AUTHSELECT_DIR/postlogin"
            done
            if [[ $base == custom/stillwater ]]; then
                authselect apply-changes >/dev/null
            else
                # shellcheck disable=SC2086 # the features are words
                if ! authselect select custom/stillwater $feats >/dev/null; then
                    rm -rf "$AUTHSELECT_DIR" "$AUTHSELECT_BASE"
                    echo "  PAM: authselect wouldn't switch (files changed by hand? see authselect check): not turned on" >&2
                    return 1
                fi
            fi
            echo "  PAM: authselect profile custom/stillwater (from $base${feats:+, $feats}): postlogin unlocks app storage" ;;
        manual)
            echo "  PAM: no pam-auth-update or authselect here, so no other package's file is changed."
            echo "  To unlock app storage at sign-in, add these lines at the end of your display manager's"
            echo "  PAM file (e.g. /etc/pam.d/gdm-password or sddm) and of /etc/pam.d/passwd:"
            printf '    %s\n' "${STORAGE_PAM_LINES[@]}" ;;
    esac
}

pam_off() {
    strip_legacy_pam || true
    case $(pam_mode) in
        debian)
            if [[ -f /usr/share/pam-configs/stillwater-storage ]]; then
                DEBIAN_FRONTEND=noninteractive pam-auth-update --remove stillwater-storage
                rm -f /usr/share/pam-configs/stillwater-storage
                echo "  PAM: pam-auth-update profile stillwater-storage removed"
            fi ;;
        authselect)
            local cur feats="" base
            cur=$(authselect current --raw)
            [[ $cur == *" "* ]] && feats=${cur#* }
            if [[ ${cur%% *} == custom/stillwater ]]; then
                base=$(cat "$AUTHSELECT_BASE" 2>/dev/null || echo local)
                # shellcheck disable=SC2086
                authselect select "$base" $feats >/dev/null
                echo "  PAM: authselect back to $base${feats:+ ($feats)}"
            fi
            rm -rf "$AUTHSELECT_DIR" "$AUTHSELECT_BASE" ;;
        manual)
            echo "  PAM: take the pam_stillwater_storage.so lines out of the files you added them to" ;;
    esac
}

pam_status() {
    case $(pam_mode) in
        debian) [[ -f /usr/share/pam-configs/stillwater-storage ]] && grep -q "$PAM_MODULE" /etc/pam.d/common-auth 2>/dev/null ;;
        authselect) [[ $(authselect current --raw 2>/dev/null) == custom/stillwater* ]] ;;
        # Not myshell-switch: that one is ours, and only for switching to another account.
        manual) grep -ls "pam_stillwater_storage.so" /etc/pam.d/* | grep -qv '/myshell-switch$' ;;
    esac && echo "on ($(pam_mode))" || echo "off ($(pam_mode)$([[ ! -e $STORAGE_PAM_OFF ]] || echo ', as chosen'))"
}

# ---- fingerprint: pam_fprintd, the distribution's own feature (the lock talks to fprintd itself) --

fprintd_module() {
    local d
    for d in /usr/lib64/security /usr/lib/security /lib/security /usr/lib/x86_64-linux-gnu/security /usr/lib/aarch64-linux-gnu/security; do
        [[ -f $d/pam_fprintd.so ]] && return 0
    done
    return 1
}

fingerprint_on() {
    fprintd_module || { echo "  pam_fprintd.so isn't installed (fprintd-pam on Fedora, libpam-fprintd on Debian/Ubuntu)" >&2; return 1; }
    case $(pam_mode) in
        debian)
            # libpam-fprintd ships the profile ("fprintd"); pam-auth-update puts it before the password.
            [[ -f /usr/share/pam-configs/fprintd ]] || { echo "  no pam-auth-update profile 'fprintd' (libpam-fprintd)" >&2; return 1; }
            DEBIAN_FRONTEND=noninteractive pam-auth-update --enable fprintd
            echo "  PAM: pam-auth-update profile fprintd (common-auth)" ;;
        authselect)
            authselect enable-feature with-fingerprint >/dev/null
            echo "  PAM: authselect feature with-fingerprint ($(authselect current --raw))" ;;
        manual)
            echo "  PAM: no pam-auth-update or authselect here, so no other package's file is changed."
            echo "  For the polkit prompt, add this line before the password's in /etc/pam.d/polkit-1:"
            echo "    auth  sufficient  pam_fprintd.so" ;;
    esac
}

fingerprint_off() {
    case $(pam_mode) in
        debian) DEBIAN_FRONTEND=noninteractive pam-auth-update --remove fprintd && echo "  PAM: pam-auth-update profile fprintd off" ;;
        authselect) authselect disable-feature with-fingerprint >/dev/null && echo "  PAM: authselect feature with-fingerprint off" ;;
        manual) echo "  PAM: take the pam_fprintd.so line out of the files you added it to" ;;
    esac
}

fingerprint_status() {
    case $(pam_mode) in
        debian) grep -qs pam_fprintd /etc/pam.d/common-auth ;;
        authselect) [[ $(authselect current --raw 2>/dev/null) == *with-fingerprint* ]] ;;
        manual) grep -qs pam_fprintd /etc/pam.d/polkit-1 ;;
    esac && echo "on ($(pam_mode))" || echo "off ($(pam_mode))"
}

# ---- signin-password: the login screen takes the typed password only ---------------------------
#
# A face or a finger signs in without a password, and the keyring and the apps' storage are locked
# with it: they stay shut and ask later. GDM has two ways in: the password's (gdm-password, through
# common-auth, where pam_visage, howdy and pam_fprintd come first) and its own fingerprint one
# (gdm-fingerprint, which the greeter offers unless its setting says no).

SIGNIN_PROFILE=/usr/share/pam-configs/stillwater-signin
SIGNIN_SERVICES=gdm-password:sddm:lightdm
SIGNIN_DCONF=(/usr/share/gdm/dconf /etc/dconf/db/gdm.d)  # Debian's and Ubuntu's; Fedora's and others'
SIGNIN_DCONF_FILE=95-stillwater-signin

greeter_dconf_again() {  # what the greeter reads the next time it starts
    if [[ -x /usr/share/gdm/generate-config ]]; then /usr/share/gdm/generate-config || true; fi
    if [[ -d /etc/dconf/db/gdm.d ]] && command -v dconf >/dev/null; then dconf update || true; fi
}

signin_in_common_auth() { grep -qsF "service notin $SIGNIN_SERVICES" /etc/pam.d/common-auth; }

# The modules of common-auth's Primary block that aren't known here to take a password or a body
# part: the profile below would shut out accounts that sign in with one.
other_primary_modules() {
    awk '/"Primary" block/ {on = 1; next} /fallback if no module succeeds/ {exit}
         on && $1 == "auth" && match($0, /pam_[a-z0-9_]+\.so/) {print substr($0, RSTART, RLENGTH)}' /etc/pam.d/common-auth |
        { grep -vxE 'pam_(unix|sss|visage|howdy|fprintd|succeed_if|deny)\.so' || true; } | sort -u | xargs
}

signin_password_on() {
    local other d sss="" skip=2
    if [[ $(pam_mode) == debian ]]; then
        other=$(other_primary_modules)
        [[ -z $other ]] || { echo "  PAM: accounts here may also sign in with $other: left as it is" >&2; return 1; }
        if grep -qE '^auth.*pam_sss\.so' /etc/pam.d/common-auth; then
            sss=$'\n\t[success=end default=ignore]\tpam_sss.so use_first_pass'
            skip=3
        fi
        # First in common-auth. Anything but a login screen skips the block; a login screen ends in
        # it, with the password right or wrong. (pam-auth-update turns "end" into the jump.)
        cat >"$SIGNIN_PROFILE" <<EOF
Name: Stillwater: the login screen takes the password only
Default: no
Priority: 2000
Auth-Type: Primary
Auth:
	[success=$skip default=ignore]	pam_succeed_if.so quiet service notin $SIGNIN_SERVICES
	[success=end default=ignore]	pam_unix.so nullok try_first_pass$sss
	[default=die]	pam_deny.so
EOF
        DEBIAN_FRONTEND=noninteractive pam-auth-update --enable stillwater-signin || true
        # It leaves files that were changed by hand alone, without an exit code to say so.
        if ! signin_in_common_auth; then
            rm -f "$SIGNIN_PROFILE"
            echo "  PAM: pam-auth-update left /etc/pam.d/common-auth as it is (changed by hand?): not turned on" >&2
            return 1
        fi
        echo "  PAM: pam-auth-update profile stillwater-signin (common-auth)"
    elif grep -qsE '^[^#]*pam_(visage|howdy|fprintd)' /etc/pam.d/gdm-password /etc/pam.d/password-auth; then
        echo "  PAM: /etc/pam.d/gdm-password or password-auth has a face or fingerprint line: take it out by hand" >&2
        return 1
    fi
    for d in "${SIGNIN_DCONF[@]}"; do
        [[ -d $d ]] || continue
        printf '# stillwater-system-setup signin-password on\n[org/gnome/login-screen]\nenable-fingerprint-authentication=false\n' >"$d/$SIGNIN_DCONF_FILE"
        chmod 644 "$d/$SIGNIN_DCONF_FILE"
    done
    greeter_dconf_again
    echo "  the login screen takes the password only (GDM's fingerprint: from its next start)"
}

signin_password_off() {
    local d had=""
    if [[ -f $SIGNIN_PROFILE ]]; then
        DEBIAN_FRONTEND=noninteractive pam-auth-update --remove stillwater-signin || true
        if signin_in_common_auth; then
            echo "  PAM: pam-auth-update left /etc/pam.d/common-auth as it is (changed by hand?)" >&2
            return 1
        fi
        rm -f "$SIGNIN_PROFILE"
        had=1
    fi
    for d in "${SIGNIN_DCONF[@]}"; do
        if [[ -f $d/$SIGNIN_DCONF_FILE ]]; then rm -f "$d/$SIGNIN_DCONF_FILE"; had=1; fi
    done
    [[ -n $had ]] || return 0
    greeter_dconf_again
    echo "  the login screen takes what the system's PAM does again"
}

signin_password_status() {
    local d on=""
    if [[ $(pam_mode) == debian ]]; then
        if signin_in_common_auth; then on=1; fi
    else
        for d in "${SIGNIN_DCONF[@]}"; do if [[ -f $d/$SIGNIN_DCONF_FILE ]]; then on=1; fi; done
    fi
    [[ -n $on ]] && echo "on ($(pam_mode))" || echo "off ($(pam_mode))"
}

activate_storage() {
    local t missing=()
    for t in cryptsetup losetup mkfs.ext4; do command -v "$t" >/dev/null || missing+=("$t"); done
    ((${#missing[@]} == 0)) || { echo "  storage needs: ${missing[*]} (cryptsetup, util-linux, e2fsprogs)" >&2; return 1; }
    local libs; libs=$(ldconfig -p)
    [[ $libs == *libargon2.so.1* ]] || echo "  note: libargon2 isn't installed: keys can't be made or unwrapped (argon2 / libargon2-1)" >&2
    [[ $libs == *libcrypto.so.[34]\ * ]] || echo "  note: OpenSSL's libcrypto (3 or 4) isn't installed: keys can't be made or unwrapped (openssl-libs / libssl3)" >&2
    retire_etc_units 'stillwater-storaged' stillwater-storaged.socket stillwater-storaged.service
    strip_legacy_pam || true
    # The module used to go to the system's PAM folder; PAM files now name it by its full path.
    local d
    for d in /usr/lib64/security /usr/lib/security /lib/security /usr/lib/x86_64-linux-gnu/security /usr/lib/aarch64-linux-gnu/security; do
        moved "$d/pam_stillwater_storage.so" "$PAM_MODULE"
    done
    # The program that vouches for stillwater-app and Files: its group is its identity, so nobody is
    # in it, and only this puts the bit on (docs/storage.md "Who can reach a space").
    systemd-sysusers "$SYSUSERSDIR/stillwater-storage.conf"
    chown root:stillwater-storage "$LIBEXECDIR/stillwater/stillwater-storage-pass"
    chmod 2755 "$LIBEXECDIR/stillwater/stillwater-storage-pass"
    relabel_service storage
    # The images are no disks to show (90-stillwater-storage.rules): those open now too
    udevadm control --reload 2>/dev/null || true
    udevadm trigger --action=change --subsystem-match=block --property-match='ID_FS_LABEL=stillwater:*' \
        --property-match=ID_FS_LABEL=swstore 2>/dev/null || true
    modprobe loop 2>/dev/null || true
    modprobe dm_crypt 2>/dev/null || true
    systemctl daemon-reload
    systemctl enable --now --quiet stillwater-storaged.socket
    # A new version: at once while nobody has a key yet. After that a restart would close the storage people have open,
    # until they sign in again.
    if systemctl is-active --quiet stillwater-storaged.service; then
        if compgen -G "$STORAGE_STATE/*/key" >/dev/null; then
            echo "  stillwater-storaged: the running one keeps going, apps' storage is open in it. RESTART THE COMPUTER for the"
            echo "    new one, or: sudo systemctl restart stillwater-storaged.service && stillwater-storage unlock"
        else
            systemctl restart stillwater-storaged.service
        fi
    fi
    # Without this nobody ever gets a key, and apps can't save anything.
    [[ -e $STORAGE_PAM_OFF ]] || pam_on
    case $(pam_status) in
        on*) echo "  stillwater-storaged: on. It opens when you sign in with your password; the first time makes your key." ;;
        *) echo "  stillwater-storaged: on, but no sign-in opens it: apps can't save until: $SETUP pam on" ;;
    esac
}

# ---- netmon, scaphandre ---------------------------------------------------------------------

# ---- net ------------------------------------------------------------------------------------

NET_STATE=/var/lib/stillwater-net   # there: a broker that doesn't answer isn't gone around (libs/net/net/client.cpp)

activate_net() {
    systemd-sysusers "$SYSUSERSDIR/stillwater-net.conf"
    install -d -m 711 -o stillwater-net -g stillwater-net "$NET_STATE"
    relabel_service net
    systemctl daemon-reload
    systemctl enable --now --quiet stillwater-net-dialer.socket stillwater-net.socket
    systemctl try-restart stillwater-net-dialer.service stillwater-net.service
    systemctl try-restart stillwater-net-adapter.service
    echo "  stillwater-net: on: what Stillwater's own parts and plugins may reach"
}

SW0=stillwater-net-adapter.service

sw0_on() {
    [[ -f $UNITDIR/$SW0 ]] || { echo "the network service isn't installed (system/net/install.sh)" >&2; return 1; }
    local need
    for need in ip nft; do command -v $need >/dev/null || { echo "it needs $need (packages iproute2 or iproute, nftables)" >&2; return 1; }; done
    systemctl enable --quiet $SW0
    systemctl restart $SW0 stillwater-net-sw0-dialer.socket || true
    sw0_status
    [[ $(head -1 /run/stillwater-net/sw0.state 2>/dev/null) == up ]]
}

sw0_off() {
    systemctl disable --now --quiet stillwater-net-sw0-dialer.socket stillwater-net-sw0-dialer.service $SW0 2>/dev/null || true
    sw0_status
}

sw0_status() {
    local state=/run/stillwater-net/sw0.state
    if [[ $(head -1 $state 2>/dev/null) == up ]]; then echo "on"
    elif [[ -f $state ]]; then echo "on, but it doesn't work: $(sed -n 2p $state). Everything goes without it"
    elif systemctl is-enabled --quiet $SW0 2>/dev/null; then echo "on, but it isn't running (journalctl -u $SW0)"
    else echo "off"; fi
}

# ---- wasm-compiler --------------------------------------------------------------------------------

activate_wasm_compiler() {
    relabel_service wasm-compiler
    systemd-sysusers "$SYSUSERSDIR/stillwater-wasm.conf"
    systemctl daemon-reload
    systemctl enable --now --quiet stillwater-wasm-compiler.socket
    echo "  stillwater-wasm-compiler: on, per request. Apps' compiled code: /var/cache/stillwater-wasm"
}

activate_netmon() {
    retire_etc_units 'netmon_daemon|stillwater-netmon' myshell-netmon.service stillwater-netmon.service
    moved /opt/myshell/netmon_daemon "$LIBEXECDIR/stillwater/stillwater-netmon"
    moved "$LIBEXECDIR/myshell/netmon_daemon" "$LIBEXECDIR/stillwater/stillwater-netmon"
    moved "$UNITDIR/myshell-netmon.service" "$UNITDIR/stillwater-netmon.service"
    rmdir /opt/myshell 2>/dev/null || true
    relabel_service netmon
    systemctl daemon-reload
    systemctl disable --quiet myshell-netmon.service 2>/dev/null || true
    systemctl enable --quiet stillwater-netmon.service
    systemctl restart stillwater-netmon.service
}

activate_scaphandre() {
    if ! command -v scaphandre >/dev/null; then
        echo "  scaphandre isn't installed (its package, or cargo install --root /usr/local scaphandre): unit left off"
        return 0
    fi
    retire_etc_units 'scaphandre prometheus' scaphandre.service
    relabel_service scaphandre
    systemctl daemon-reload
    systemctl enable --now --quiet scaphandre.service
}

# ---- ddc ----------------------------------------------------------------------------------------

activate_ddc() {
    relabel_service ddc
    modprobe i2c-dev 2>/dev/null || echo "  modprobe i2c-dev failed: built in, or not in this kernel" >&2
    udevadm control --reload
    udevadm trigger --action=add --subsystem-match=i2c-dev
    udevadm settle --timeout=5 2>/dev/null || true
    local n=0 d
    for d in /dev/i2c-*; do [[ -e $d ]] && n=$((n + 1)); done
    echo "  ddc: $n I2C bus(es); the display adapters' open to the person on screen"
}

# ---- input: who may make up a keyboard, or read one behind the session ---------------------------

KEYBOARD_RULES=/etc/udev/rules.d/72-stillwater-keyboards.rules  # this machine's choice

# The rules again for what is plugged in. "change", never "add": the running session would take each
# device for a second one.
input_rules_again() {
    udevadm control --reload 2>/dev/null || true
    udevadm trigger --action=change --subsystem-match=misc --sysname-match=uhid 2>/dev/null || true
    udevadm trigger --action=change --subsystem-match=input --subsystem-match=hidraw --subsystem-match=usb 2>/dev/null || true
    udevadm settle --timeout=5 2>/dev/null || true
}

activate_input() {
    relabel_service input
    [[ -e $KEYBOARD_RULES ]] && install -m 644 "$SYSTEM_DATA/72-stillwater-keyboards.rules" "$KEYBOARD_RULES"
    input_rules_again
    echo "  input: /dev/uhid is root's"
    keyboards_status
}

keyboards_on() {
    [[ -f $SYSTEM_DATA/72-stillwater-keyboards.rules ]] || { echo "its files aren't installed (system/install.sh input)" >&2; return 1; }
    install -d "$(dirname "$KEYBOARD_RULES")"
    install -m 644 "$SYSTEM_DATA/72-stillwater-keyboards.rules" "$KEYBOARD_RULES"
    relabel "$KEYBOARD_RULES"
    input_rules_again
    keyboards_status
    echo "  a program that has a keyboard open keeps it until it ends: restart to be sure"
}

keyboards_off() {
    rm -f "$KEYBOARD_RULES"
    input_rules_again
    keyboards_status
    echo "  vendors' programs get their keyboards back when they are plugged in again, or after a restart"
}

keyboards_status() {
    if [[ -e $KEYBOARD_RULES ]]; then echo "  keyboards: kept from other programs"; else echo "  keyboards: as their vendors' packages leave them"; fi
}

# ---- charge-limit, fan (a Chromebook's EC, through ectool) -------------------------------------

activate_charge_limit() {
    local out
    out=$(ectool chargecontrol normal 2>&1) || { echo "  ectool chargecontrol normal failed: $out" >&2; return 1; }
    retire_etc_units 'myshell-charge-limit' myshell-charge-limit.service myshell-charge-limit.timer myshell-charge-limit.path
    moved /etc/udev/rules.d/99-myshell-charge-limit.rules "$UDEVDIR/99-myshell-charge-limit.rules"
    moved /etc/tmpfiles.d/myshell-charge-limit.conf "$TMPFILESDIR/myshell-charge-limit.conf"
    install -d /etc/myshell
    # Keep a band the person already edited.
    [[ -e /etc/myshell/charge-limit.conf ]] || install -m 644 "$SYSTEM_DATA/charge-limit.conf" /etc/myshell/charge-limit.conf
    relabel_service charge-limit
    relabel /etc/myshell
    systemd-tmpfiles --create "$TMPFILESDIR/myshell-charge-limit.conf"
    udevadm control --reload
    systemctl daemon-reload
    systemctl enable --now --quiet myshell-charge-limit.timer myshell-charge-limit.path
    systemctl start myshell-charge-limit.service
    "$LIBEXECDIR/myshell/myshell-charge-limit" status
    echo "  band: /etc/myshell/charge-limit.conf; log: journalctl -t myshell-charge-limit"
}

activate_fan() {
    local out unit
    out=$(ectool pwmgetnumfans 2>&1) || { echo "  ectool cannot talk to the EC: $out" >&2; return 1; }
    # Other fan controllers fight ours: my-fan-control.service is the old hand-written script.
    # Stopped, its files left, so systemctl enable --now brings it back.
    for unit in my-fan-control.service; do
        if systemctl is-enabled --quiet "$unit" 2>/dev/null || systemctl is-active --quiet "$unit" 2>/dev/null; then
            echo "  disabling $unit: it sets the fan duty itself and would override this daemon"
            systemctl disable --now "$unit"
        fi
    done
    retire_etc_units 'myshell-fand' myshell-fan.service
    moved /etc/dbus-1/system.d/org.myshell.FanControl.conf "$DBUSDIR/org.myshell.FanControl.conf"
    relabel_service fan
    systemctl reload dbus-broker.service 2>/dev/null || systemctl reload dbus.service
    systemctl daemon-reload
    systemctl enable --quiet myshell-fan.service
    systemctl restart myshell-fan.service
    echo "  steps: Settings > Cooling; samples: /var/lib/myshell-fan/samples.sqlite"
}

# ---- memory, tuned (this machine's tuning) -----------------------------------------------------

activate_memory() {
    # uresourced reads only /etc/uresourced.conf: replaced, the original kept once.
    if [[ -e /etc/uresourced.conf ]]; then
        [[ -e /etc/uresourced.conf.orig ]] || cp /etc/uresourced.conf /etc/uresourced.conf.orig
        install -m 644 "$SYSTEM_DATA/uresourced.conf" /etc/uresourced.conf
        systemctl restart uresourced.service
    else
        echo "  uresourced isn't installed: the session's memory floor left as it is"
    fi
    moved /etc/sysctl.d/99-myshell-memory.conf "$SYSCTLDIR/99-myshell-memory.conf"
    sysctl -q --load "$SYSCTLDIR/99-myshell-memory.conf"
    moved /etc/tmpfiles.d/myshell-lru-gen.conf "$TMPFILESDIR/myshell-lru-gen.conf"
    systemd-tmpfiles --create "$TMPFILESDIR/myshell-lru-gen.conf"
    # zram used to replace the generator's whole config; a drop-in now. The old copy is ours
    # when it says what the drop-in says.
    if [[ -f /etc/systemd/zram-generator.conf ]] && cmp -s /etc/systemd/zram-generator.conf "$ZRAMDIR/99-myshell.conf"; then
        rm -f /etc/systemd/zram-generator.conf
        echo "  /etc/systemd/zram-generator.conf: now a drop-in, $ZRAMDIR/99-myshell.conf"
    fi
    relabel_service memory
    echo "  memory: swappiness $(cat /proc/sys/vm/swappiness), min_ttl_ms $(cat /sys/kernel/mm/lru_gen/min_ttl_ms 2>/dev/null || echo -); zstd zram after a reboot"
}

activate_tuned() {
    systemctl disable --now auto-cpufreq.service 2>/dev/null || true
    rm -f /opt/auto-cpufreq/override.pickle
    local p
    for p in "$SYSTEM_DATA"/tuned/profiles/*/; do
        install -d "/etc/tuned/profiles/$(basename "$p")"
        install -m 644 "$p/tuned.conf" "/etc/tuned/profiles/$(basename "$p")/tuned.conf"
    done
    # tuned-ppd reads only /etc/tuned/ppd.conf: replaced, the original kept once.
    [[ -e /etc/tuned/ppd.conf.orig || ! -e /etc/tuned/ppd.conf ]] || cp /etc/tuned/ppd.conf /etc/tuned/ppd.conf.orig
    install -m 644 "$SYSTEM_DATA/tuned/ppd.conf" /etc/tuned/ppd.conf
    moved /etc/udev/rules.d/99-myshell-ac-refresh.rules "$UDEVDIR/99-myshell-ac-refresh.rules"
    relabel_service tuned
    relabel /etc/tuned
    udevadm control --reload
    udevadm trigger --action=change --subsystem-match=power_supply --sysname-match=AC
    systemctl unmask tuned.service tuned-ppd.service
    systemctl enable --quiet tuned.service tuned-ppd.service
    systemctl restart tuned.service tuned-ppd.service
    sleep 2
    tuned-adm active
}

# ---- remove -------------------------------------------------------------------------------------

remove_service() {  # SERVICE
    local svc=$1 m=$MANIFEST_DIR/system-$1 f units=()
    [[ -f $m ]] || { echo "$svc: not installed here (no $m)"; return 0; }
    case $svc in
        storage) pam_off ;;
        userswitch) signin_password_off || true; rm -f /etc/pam.d/myshell-switch /etc/pam.d/stillwater-password /etc/polkit-1/rules.d/49-myshell-on-screen.rules ;;
        display) display_off; rm -f /etc/pam.d/stillwater-display ;;
        input) rm -f "$KEYBOARD_RULES" ;;
        charge-limit) ectool chargecontrol normal >/dev/null 2>&1 || true ;;
        memory) if [[ -e /etc/uresourced.conf.orig ]]; then mv -f /etc/uresourced.conf.orig /etc/uresourced.conf; fi ;;
        tuned) if [[ -e /etc/tuned/ppd.conf.orig ]]; then mv -f /etc/tuned/ppd.conf.orig /etc/tuned/ppd.conf; fi ;;
    esac
    # Not templates (name@.service): nothing to disable, and systemctl would refuse the lot.
    while IFS= read -r f; do [[ $f == "$UNITDIR"/* && $f != *@.service ]] && units+=("$(basename "$f")"); done <"$m"
    if ((${#units[@]})); then systemctl disable --now --quiet "${units[@]}" 2>/dev/null || true; fi
    while IFS= read -r f; do [[ -n $f ]] && rm -f "$f"; done <"$m"
    if [[ $svc == wasm-compiler ]]; then rm -rf /var/cache/stillwater-wasm; fi
    # Its folder says that everything goes through it: left there, nothing would get out.
    if [[ $svc == net ]]; then rm -rf /var/lib/stillwater-net; rm -f /run/stillwater-net.sock; fi
    rm -f "$m"
    systemctl daemon-reload
    udevadm control --reload 2>/dev/null || true
    if [[ $svc == input ]]; then input_rules_again; fi
    echo "$svc: removed (its settings in /etc/myshell and its data in /var/lib are kept)"
}

# ---- main ---------------------------------------------------------------------------------------

cmd=${1:-}
shift || true
case $cmd in
    activate)
        svc=${1:?activate what? (see --help)}
        shift
        [[ -f $MANIFEST_DIR/system-$svc ]] || { echo "$svc: its files aren't installed (system/install.sh $svc)" >&2; exit 1; }
        echo "== $svc"
        "activate_${svc//-/_}" "$@" ;;
    remove)
        (($#)) || { echo "remove what?" >&2; exit 2; }
        for s; do remove_service "$s"; done ;;
    pam)
        case ${1:-status} in
            on) rm -f "$STORAGE_PAM_OFF"; pam_on ;;
            off) pam_off; install -d "$(dirname "$STORAGE_PAM_OFF")"; touch "$STORAGE_PAM_OFF" ;;
            status) pam_status ;;
            *) echo "pam on|off|status" >&2; exit 2 ;;
        esac ;;
    fingerprint)
        case ${1:-status} in
            on) fingerprint_on ;;
            off) fingerprint_off ;;
            status) fingerprint_status ;;
            *) echo "fingerprint on|off|status" >&2; exit 2 ;;
        esac ;;
    signin-password)
        case ${1:-status} in
            on) signin_password_on ;;
            off) signin_password_off ;;
            status) signin_password_status ;;
            *) echo "signin-password on|off|status" >&2; exit 2 ;;
        esac ;;
    keyboards)
        case ${1:-status} in
            on) keyboards_on ;;
            off) keyboards_off ;;
            status) keyboards_status ;;
            *) echo "keyboards on|off|status" >&2; exit 2 ;;
        esac ;;
    display)
        case ${1:-status} in
            try) display_try ;;
            on) display_on ;;
            off) display_off ;;
            restart) display_restart ;;
            status) display_status ;;
            state) display_state ;;
            back) display_back ;;  # stillwater-display-back.service
            *) echo "display try|on|off|restart|status|state" >&2; exit 2 ;;
        esac ;;
    autologin)
        case ${1:-status} in
            on | off) if display_boots; then echo "Stillwater's display is what starts here: $SETUP display off first" >&2; exit 1; fi ;;&
            on | off | status) "$LIBEXECDIR/myshell/myshell-userswitchd" --autologin "${1:-status}" ;;
            *) echo "autologin on|off|status" >&2; exit 2 ;;
        esac ;;
    sw0)
        case ${1:-status} in
            on) sw0_on ;;
            off) sw0_off ;;
            status) sw0_status ;;
            *) echo "sw0 on|off|status" >&2; exit 2 ;;
        esac ;;
    polkit) "$LIBEXECDIR/myshell/myshell-polkit-rules" ;;
    -h | --help | "") sed -n '2,/^$/s/^# \{0,1\}//p' "$0" ;;
    *) echo "unknown command: $cmd (--help)" >&2; exit 2 ;;
esac
