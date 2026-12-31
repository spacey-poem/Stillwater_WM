#!/bin/bash
# Builds the probe clients into build/probe (wayland-scanner over the XMLs).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$here/../.."
out="$here/../../build/probe"
mkdir -p "$out"
tablet=/usr/share/wayland-protocols/stable/tablet/tablet-v2.xml
[ -f "$tablet" ] || tablet=/usr/share/wayland-protocols/unstable/tablet/tablet-unstable-v2.xml  # (before 1.35)
for x in /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml "$tablet" /usr/share/wayland-protocols/stable/linux-dmabuf/linux-dmabuf-v1.xml "$root/protocols/kde-appmenu.xml" "$root/protocols/myshell-autocorrect-v1.xml" "$root/protocols/myshell-capture-monitor-v1.xml" "$root/protocols/ext-background-effect-v1.xml" "$root/protocols/myshell-apps-v1.xml" /usr/share/wayland-protocols/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml /usr/share/wayland-protocols/unstable/xdg-foreign/xdg-foreign-unstable-v2.xml /usr/share/wayland-protocols/staging/xdg-activation/xdg-activation-v1.xml /usr/share/wayland-protocols/staging/security-context/security-context-v1.xml /usr/share/wayland-protocols/unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml /usr/share/wayland-protocols/unstable/pointer-constraints/pointer-constraints-unstable-v1.xml /usr/share/wayland-protocols/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml /usr/share/wayland-protocols/staging/ext-image-capture-source/ext-image-capture-source-v1.xml /usr/share/wayland-protocols/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml /usr/share/wayland-protocols/staging/tearing-control/tearing-control-v1.xml /usr/share/wayland-protocols/staging/ext-session-lock/ext-session-lock-v1.xml /usr/share/wayland-protocols/unstable/text-input/text-input-unstable-v3.xml "$root/protocols/input-method-unstable-v2.xml" "$root/protocols/virtual-keyboard-unstable-v1.xml"; do
    n="$(basename "$x" .xml)"; n="${n/tablet-unstable/tablet}"
    wayland-scanner client-header "$x" "$out/$n.h"
    wayland-scanner private-code "$x" "$out/$n.c"
done
cc -O1 -I"$out" -o "$out/window_probe" "$here/window_probe.c" "$out/xdg-shell.c" "$out/kde-appmenu.c" "$out/myshell-autocorrect-v1.c" "$out/xdg-decoration-unstable-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/capture_probe" "$here/capture_probe.c" "$out/myshell-capture-monitor-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/dnd_probe" "$here/dnd_probe.c" "$out/xdg-shell.c" -lwayland-client
cc -O1 -I"$out" -o "$out/touch_probe" "$here/touch_probe.c" "$out/xdg-shell.c" "$out/tablet-v2.c" -lwayland-client
cc -O1 -I"$out" -o "$out/scroll_probe" "$here/scroll_probe.c" "$out/xdg-shell.c" -lwayland-client
cc -O1 -I"$out" -o "$out/frame_probe" "$here/frame_probe.c" "$out/xdg-shell.c" -lwayland-client
cc -O1 -I"$out" -o "$out/bg_probe" "$here/bg_probe.c" "$out/xdg-shell.c" "$out/ext-background-effect-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/dialog_probe" "$here/dialog_probe.c" "$out/xdg-shell.c" "$out/xdg-foreign-unstable-v2.c" -lwayland-client
cc -O1 -I"$out" -o "$out/apps_probe" "$here/apps_probe.c" "$out/myshell-apps-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/activation_probe" "$here/activation_probe.c" "$out/xdg-shell.c" "$out/xdg-activation-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/hosted_probe" "$here/hosted_probe.c" "$out/xdg-shell.c" -lwayland-client
cc -O1 -I"$out" -o "$out/key_probe" "$here/key_probe.c" "$out/xdg-shell.c" "$out/keyboard-shortcuts-inhibit-unstable-v1.c" "$out/pointer-constraints-unstable-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/sandbox_probe" "$here/sandbox_probe.c" "$out/xdg-shell.c" "$out/security-context-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/image_capture_probe" "$here/image_capture_probe.c" "$out/ext-foreign-toplevel-list-v1.c" "$out/ext-image-capture-source-v1.c" "$out/ext-image-copy-capture-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/cover_probe" "$here/cover_probe.c" "$out/xdg-shell.c" "$out/linux-dmabuf-v1.c" "$out/tearing-control-v1.c" -lwayland-client
cc -O1 -I"$out" -o "$out/input_grab_probe" "$here/input_grab_probe.c" "$out/xdg-shell.c" "$out/ext-session-lock-v1.c" "$out/input-method-unstable-v2.c" "$out/virtual-keyboard-unstable-v1.c" "$out/text-input-unstable-v3.c" -lwayland-client
cc -O1 -I"$out" -o "$out/text_input_probe" "$here/text_input_probe.c" "$out/xdg-shell.c" "$out/text-input-unstable-v3.c" -lwayland-client
cc -O1 -w -I"$out" -o "$out/field_probe" "$here/field_probe.c" "$out/xdg-shell.c" "$out/text-input-unstable-v3.c" -lwayland-client
if pkg-config --exists x11; then cc -O1 -o "$out/on_top_probe" "$here/on_top_probe.c" -lX11; fi  # X11 (xwayland-satellite)
if pkg-config --exists x11; then cc -O1 -o "$out/x11_place_probe" "$here/x11_place_probe.c" -lX11; fi  # x11_places.sh
echo "built $out/text_input_probe $out/input_grab_probe $out/scroll_probe $out/image_capture_probe $out/key_probe $out/hosted_probe $out/sandbox_probe $out/activation_probe $out/dialog_probe $out/apps_probe $out/bg_probe $out/window_probe $out/capture_probe $out/dnd_probe $out/frame_probe"
