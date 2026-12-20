#!/usr/bin/env bash
# stillwater-system-setup: turns on the machine's root services whose files are already in place
# (put there by system/install.sh, or by a release's install.sh --system), and takes them off.
# Installed as $PREFIX/libexec/stillwater/stillwater-system-setup; it finds $PREFIX from where it
# is. system/lib.sh sources this file for the folders (sw_paths) without running anything.
#
#   stillwater-system-setup activate SERVICE [ARGS]   turn one on (systemd, PAM, polkit, udev):
#       userswitch [PRIMARY [USER...]]   sign-in to other accounts; with names, writes who may switch
#       storage [--pam]                  the apps' encrypted storage; --pam: unlock it at sign-in
#       wasm-compiler                    apps' WebAssembly compiled ahead of time
#       netmon | scaphandre              per-app network counters | per-app energy
#       ddc                              external monitors' brightness (DDC/CI: i2c-dev, uaccess)
#       charge-limit | fan               a Chromebook EC's charge band | fan curve (need ectool)
#       memory | tuned                   this machine's memory and power tuning (see each)
#   stillwater-system-setup remove SERVICE...         stop it, disable it and delete its files
#   stillwater-system-setup pam on|off|status         app storage's unlock at sign-in
#   stillwater-system-setup fingerprint on|off|status pam_fprintd in the system's PAM stack (the
#                                                     polkit prompt, sudo, su): a finger or the password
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
[[ $EUID -eq 0 ]] || exec sudo "$0" "$@"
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

write_switch_pam() {
    local stack auth acct sess post tmp
    if ! stack=$(pam_stack); then
        echo "  PAM: no password-auth, common-auth or system-login here: /etc/pam.d/myshell-switch not written" >&2
        echo "       (switching to another account can't check its password)" >&2
        return 0
    fi
    read -r auth acct sess post <<<"$stack"
    tmp=$(mktemp)
    sed -e "s/@AUTH@/$auth/; s/@ACCOUNT@/$acct/; s/@SESSION@/$sess/" \
        -e "$([[ $post == post ]] && echo 's/^@POST@//' || echo '/^@POST@/d')" \
        "$SYSTEM_DATA/myshell-switch.pam.in" >"$tmp"
    if ! cmp -s "$tmp" /etc/pam.d/myshell-switch; then
        install -m 644 "$tmp" /etc/pam.d/myshell-switch
        echo "  /etc/pam.d/myshell-switch ($auth)"
    fi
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
    relabel /etc/pam.d/myshell-switch /etc/myshell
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

# ---- storage --------------------------------------------------------------------------------

STORAGE_PAM_LINES=(
    "-auth       optional    $PAM_MODULE"
    "-password   optional    $PAM_MODULE"
    "-session    optional    $PAM_MODULE"
)
AUTHSELECT_DIR=/etc/authselect/custom/stillwater
AUTHSELECT_BASE=/etc/stillwater/authselect-base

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
        manual) grep -qsl "pam_stillwater_storage.so" /etc/pam.d/* ;;
    esac && echo "on ($(pam_mode))" || echo "off ($(pam_mode))"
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

activate_storage() {
    local t missing=()
    for t in cryptsetup losetup mkfs.ext4; do command -v "$t" >/dev/null || missing+=("$t"); done
    ((${#missing[@]} == 0)) || { echo "  storage needs: ${missing[*]} (cryptsetup, util-linux, e2fsprogs)" >&2; return 1; }
    local libs; libs=$(ldconfig -p)
    [[ $libs == *libargon2.so.1* ]] || echo "  note: libargon2 isn't installed: keys can't be made or unwrapped (argon2 / libargon2-1)" >&2
    [[ $libs == *libcrypto.so.[34]\ * ]] || echo "  note: OpenSSL's libcrypto (3 or 4) isn't installed: keys can't be made or unwrapped (openssl-libs / libssl3)" >&2
    retire_etc_units 'stillwater-storaged' stillwater-storaged.socket stillwater-storaged.service
    local was_on=""
    strip_legacy_pam && was_on=1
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
    modprobe loop 2>/dev/null || true
    modprobe dm_crypt 2>/dev/null || true
    systemctl daemon-reload
    systemctl enable --now --quiet stillwater-storaged.socket
    # Restarting it would lock everyone's storage until they sign in again.
    if systemctl is-active --quiet stillwater-storaged.service; then
        echo "  stillwater-storaged: the running one keeps going (the new one runs from the next boot, or:"
        echo "    sudo systemctl restart stillwater-storaged.service && stillwater-storage unlock)"
    fi
    if [[ ${1:-} == --pam || -n $was_on ]]; then pam_on; fi
    echo "  stillwater-storaged: on. App storage opens at sign-in with a password$( [[ $(pam_status) == on* ]] || echo ' once PAM is set up (stillwater-system-setup pam on)')."
}

# ---- netmon, scaphandre ---------------------------------------------------------------------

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
        userswitch) rm -f /etc/pam.d/myshell-switch /etc/polkit-1/rules.d/49-myshell-on-screen.rules ;;
        charge-limit) ectool chargecontrol normal >/dev/null 2>&1 || true ;;
        memory) if [[ -e /etc/uresourced.conf.orig ]]; then mv -f /etc/uresourced.conf.orig /etc/uresourced.conf; fi ;;
        tuned) if [[ -e /etc/tuned/ppd.conf.orig ]]; then mv -f /etc/tuned/ppd.conf.orig /etc/tuned/ppd.conf; fi ;;
    esac
    # Not templates (name@.service): nothing to disable, and systemctl would refuse the lot.
    while IFS= read -r f; do [[ $f == "$UNITDIR"/* && $f != *@.service ]] && units+=("$(basename "$f")"); done <"$m"
    if ((${#units[@]})); then systemctl disable --now --quiet "${units[@]}" 2>/dev/null || true; fi
    while IFS= read -r f; do [[ -n $f ]] && rm -f "$f"; done <"$m"
    if [[ $svc == wasm-compiler ]]; then rm -rf /var/cache/stillwater-wasm; fi
    rm -f "$m"
    systemctl daemon-reload
    udevadm control --reload 2>/dev/null || true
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
            on) pam_on ;;
            off) pam_off ;;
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
    polkit) "$LIBEXECDIR/myshell/myshell-polkit-rules" ;;
    -h | --help | "") sed -n '2,/^$/s/^# \{0,1\}//p' "$0" ;;
    *) echo "unknown command: $cmd (--help)" >&2; exit 2 ;;
esac
