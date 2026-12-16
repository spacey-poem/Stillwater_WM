#!/bin/bash
#
# The session of an account switched to on the primary user's compositor
# (instant user switching, system/userswitch/). myshell-userswitchd starts
# this in that account's systemd --user manager, as them, once their
# sockets exist — the compositor is already running, so this is the part of
# myshell-autostart.sh that belongs to a user rather than to the machine:
# their shell (and its media popout), Files service, keyring, portals and
# their Pulse server (a bridge into the primary user's PipeWire).
# Not here, because the primary session already runs them for the whole
# screen: the idle/lock daemon, autocorrect (the single input-method slot),
# backlight restore, the update check.
#
# Logs go to their journal: journalctl --user -u myshell-user-session
# (as them), or journalctl _SYSTEMD_USER_UNIT=myshell-user-session.service.

# What the helper put in the manager's environment (WAYLAND_DISPLAY etc.),
# plus what start-myshell-wm exports for the primary user's shell.
export QT_QPA_PLATFORM=wayland
export QT_QPA_PLATFORMTHEME=xdgdesktopportal
export XDG_CURRENT_DESKTOP=MyShell
export XDG_SESSION_TYPE=wayland
unset GTK_THEME DISPLAY

# On the smithay core (preview-rs, myshell-core) the compositor draws the UI itself, for every
# account: this account runs myshell-account-agent instead of its own shell (preview-rs
# docs/second-account.md). It keeps the compositor's mirror of this account's files, serves its
# notifications and starts what the UI launches, as this account. Then also its settings daemon
# and files-neo, as a primary core session runs them.
AGENT_BIN="$(command -v stillwater-account-agent || command -v myshell-account-agent || true)"
if [ -z "$AGENT_BIN" ]; then
    echo "myshell-user-session: no stillwater-account-agent installed (./install.sh)" >&2
    exit 1
fi
FILES_BIN="$(command -v stillwater-files-neo || command -v myshell-files-neo || true)"
SETTINGSD_BIN="$(command -v stillwater-settingsd || command -v myshell-settingsd || true)"
# This account's first session: the default look, bar layout and clock format, as
# stillwater-session does for the primary.
FIRST_RUN="$(dirname "$AGENT_BIN")/stillwater-first-run"
[ -x "$FIRST_RUN" ] && "$FIRST_RUN"
# The core session's desktop name: files-neo's entry (OnlyShowIn=MyShellCore) is this
# account's file manager.
export XDG_CURRENT_DESKTOP=MyShellCore:MyShell
{
    # Folders open in files-neo, as for the primary (preview-rs data/myshell-core-session): the
    # core session's own mimeapps list, read first under that desktop name, written once.
    cfg="${XDG_CONFIG_HOME:-$HOME/.config}"
    mimes="$cfg/myshellcore-mimeapps.list"
    if grep -qs '^inode/directory=myshell-files-neo\.desktop$' "$mimes"; then
        sed -i 's|^inode/directory=myshell-files-neo\.desktop$|inode/directory=stillwater-files-neo.desktop|' "$mimes"
    elif [ -n "$FILES_BIN" ] && ! grep -qs '^inode/directory=' "$mimes"; then
        mkdir -p "$cfg"
        if grep -qs '^\[Default Applications\]' "$mimes"; then
            sed -i '/^\[Default Applications\]/a inode/directory=stillwater-files-neo.desktop' "$mimes"
        else
            [ -s "$mimes" ] && echo >>"$mimes"
            printf '[Default Applications]\ninode/directory=stillwater-files-neo.desktop\n' >>"$mimes"
        fi
    fi
}

# Screen sharing: the core's xdg-desktop-portal-wlr config in this account's own config folder
# (preview-rs data/stillwater-session does the same for the primary).
xdpw_conf="$(dirname "$(dirname "$AGENT_BIN")")/share/stillwater-core/xdpw.conf"
if [ -r "$xdpw_conf" ]; then
    user_xdpw="${XDG_CONFIG_HOME:-$HOME/.config}/xdg-desktop-portal-wlr/MyShellCore"
    if [ ! -e "$user_xdpw" ] || { [ "$(head -n1 "$user_xdpw")" = "$(head -n1 "$xdpw_conf")" ] && ! cmp -s "$xdpw_conf" "$user_xdpw"; }; then
        install -Dm644 "$xdpw_conf" "$user_xdpw"
    fi
fi

if command -v dbus-update-activation-environment >/dev/null 2>&1; then
    dbus-update-activation-environment --systemd \
        WAYLAND_DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_TYPE \
        QT_QPA_PLATFORM QT_QPA_PLATFORMTHEME GDK_BACKEND MOZ_ENABLE_WAYLAND 2>/dev/null
fi

# graphical-session.target, through a session target of our own, as in
# myshell-autostart.sh: the portals (dark mode for GTK4/Chrome, file
# pickers) are gated on it.
SESSION_UNIT_DIR="$XDG_RUNTIME_DIR/systemd/user"
SESSION_UNIT="$SESSION_UNIT_DIR/myshell-session.target"
SESSION_UNIT_TEXT='[Unit]
Description=MyShell graphical session
BindsTo=graphical-session.target
Wants=graphical-session-pre.target
After=graphical-session-pre.target'
if [ "$(cat "$SESSION_UNIT" 2>/dev/null)" != "$SESSION_UNIT_TEXT" ]; then
    mkdir -p "$SESSION_UNIT_DIR"
    printf '%s\n' "$SESSION_UNIT_TEXT" > "$SESSION_UNIT"
    systemctl --user daemon-reload 2>/dev/null
fi
systemctl --user start myshell-session.target 2>/dev/null

# Their keyring (org.freedesktop.secrets), the one the PAM session unlocked
# with their password. oo7 where it's packaged (Fedora 45+): pam_oo7 auto_start
# has normally started it already; if not (no PAM module, a race), it starts
# here locked and asks on first use. SSH keys from gcr's agent, as oo7 has none.
# gnome-keyring (pam_gnome_keyring, secrets + ssh) where oo7 isn't packaged.
if systemctl --user cat oo7-daemon.service >/dev/null 2>&1; then
    pgrep -u "$(id -u)" '^oo7-daemon' >/dev/null || systemctl --user start oo7-daemon.service 2>/dev/null
    if systemctl --user start gcr-ssh-agent.socket 2>/dev/null && [ -z "${SSH_AUTH_SOCK:-}" ]; then
        export SSH_AUTH_SOCK="$XDG_RUNTIME_DIR/gcr/ssh"
    fi
elif command -v gnome-keyring-daemon >/dev/null 2>&1; then
    eval "$(gnome-keyring-daemon --start --components=secrets,ssh 2>/dev/null)"
    export SSH_AUTH_SOCK
fi

# Their file manager / file picker, resident like in a primary session (files-neo on the core).
if [ -n "$FILES_BIN" ]; then
    "$FILES_BIN" --service &
fi

# keep NAME CMD...: runs CMD again whenever it exits, like the compositor's
# Supervisor does for the primary user's shell — backing off, and giving up
# after five quick exits in a minute (the power button then takes the
# screen back to the primary user, see UserSwitch::onUnclaimedPowerKey()).
keep() {
    local name="$1"
    shift
    local exits=() delay=1
    while true; do
        local started=$SECONDS
        "$@"
        local status=$?
        local now=$SECONDS
        echo "myshell-user-session: $name exited ($status) after $((now - started)) s" >&2
        exits+=("$now")
        local recent=()
        for t in "${exits[@]}"; do (( now - t < 60 )) && recent+=("$t"); done
        exits=("${recent[@]}")
        if (( ${#exits[@]} >= 5 )); then
            echo "myshell-user-session: $name keeps exiting; not restarting it" >&2
            return 1
        fi
        (( now - started > 30 )) && delay=1
        sleep "$delay"
        delay=$(( delay < 8 ? delay * 2 : 10 ))
    done
}

# Their Pulse server: a bridge into the primary user's PipeWire
# (PIPEWIRE_REMOTE, set by the helper), whose devices and default output are
# the ones to play on. Run here because its unit is bound to the PipeWire
# daemon masked for this session (see routeAudio() in userswitchd.cpp).
if command -v pipewire-pulse >/dev/null 2>&1 && [ -n "${PIPEWIRE_REMOTE:-}" ]; then
    keep audio pipewire-pulse &
fi

if [ -n "$SETTINGSD_BIN" ]; then
    export MYSHELL_SETTINGSD=1
    keep settingsd "$SETTINGSD_BIN" &
fi
keep agent "$AGENT_BIN"

# The agent gave up: the session target goes, its services with it, and so
# does this unit — the Pulse bridge's loop would keep it active otherwise,
# and the helper's next START starts a fresh session only for a stopped one.
systemctl --user stop myshell-session.target 2>/dev/null
kill $(jobs -p) 2>/dev/null
wait
