# Sourced: a PipeWire, WirePlumber and pipewire-pulse of the test's own in $rig, with three made-up outputs ("test-out", the
# usual one, "test-other" and "test-phones", headphones) and no device of this machine. Ends with the script
# (a WirePlumber started again ends with its PipeWire).
#   rig=DIR; . pipewire_rig.sh
mkdir -p "$rig/run" "$rig/conf/pipewire/pipewire.conf.d" "$rig/conf/wireplumber/wireplumber.conf.d" "$rig/state"
chmod 700 "$rig/run"
sink() { echo "{ factory = adapter args = { factory.name = support.null-audio-sink node.name = $1 media.class = Audio/Sink audio.position = [ FL FR ] priority.session = $2 ${3:-} monitor.channel-volumes = true object.linger = true } }"; }
echo "context.objects = [ $(sink test-out 1000) $(sink test-other 500) $(sink test-phones 400 "device.form_factor = headphone") ]" >"$rig/conf/pipewire/pipewire.conf.d/outs.conf"
cat >"$rig/conf/wireplumber/wireplumber.conf.d/none.conf" <<'C'
wireplumber.profiles = { main = { hardware.audio = disabled, hardware.bluetooth = disabled, hardware.video-capture = disabled } }
C
# WirePlumber 0.4 (Ubuntu 24.04, Debian 12) is told in Lua, and ends where a part of it finds no bus: no devices, no portal.
mkdir -p "$rig/conf/wireplumber/"{main,bluetooth}.lua.d
echo "-- none" >"$rig/conf/wireplumber/bluetooth.lua.d/90-enable-all.lua"
cat >"$rig/conf/wireplumber/main.lua.d/90-enable-all.lua" <<'C'
load_module("metadata")
default_access.properties["enable-flatpak-portal"] = false
default_access.enable()
device_defaults.enable()
stream_defaults.enable()
C
export PIPEWIRE_RUNTIME_DIR="$rig/run" PULSE_RUNTIME_PATH="$rig/run/pulse" PULSE_SERVER="unix:$rig/run/pulse/native"
unset PIPEWIRE_REMOTE
rig_pids=()
rig_env=(env XDG_RUNTIME_DIR="$rig/run" XDG_CONFIG_HOME="$rig/conf" XDG_STATE_HOME="$rig/state" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent)
"${rig_env[@]}" pipewire >"$rig/pipewire.log" 2>&1 & rig_pids+=($!)
for _ in $(seq 50); do [ -S "$rig/run/pipewire-0" ] && break; sleep 0.1; done
"${rig_env[@]}" wireplumber >"$rig/wireplumber.log" 2>&1 & rig_pids+=($!)
# "$rig/wireplumber.sh stop|start": it goes and another comes, as for a person who is away and back (system/userswitch/devices.cpp).
{ echo '#!/bin/bash'; echo "p=$rig/wireplumber.pid"; echo '[ "$1" = stop ] && { kill "$(cat $p)"; while kill -0 "$(cat $p)" 2>/dev/null; do sleep 0.05; done; exit; }'
  printf '%q ' "${rig_env[@]}"; echo "setsid wireplumber >>$rig/wireplumber.log 2>&1 </dev/null &"; echo 'echo $! >$p'; } >"$rig/wireplumber.sh"
chmod +x "$rig/wireplumber.sh"; echo "${rig_pids[1]}" >"$rig/wireplumber.pid"
"${rig_env[@]}" pipewire-pulse >"$rig/pulse.log" 2>&1 & rig_pids+=($!)
trap 'kill "${rig_pids[@]}" 2>/dev/null' EXIT
sleep 1.5
