# Sourced: a PipeWire, WirePlumber and pipewire-pulse of the test's own in $rig, with three made-up outputs ("test-out", the
# usual one, "test-other" and "test-phones", headphones) and no device of this machine. Ends with the script.
#   rig=DIR; . pipewire_rig.sh
mkdir -p "$rig/run" "$rig/conf/pipewire/pipewire.conf.d" "$rig/conf/wireplumber/wireplumber.conf.d" "$rig/state"
chmod 700 "$rig/run"
sink() { echo "{ factory = adapter args = { factory.name = support.null-audio-sink node.name = $1 media.class = Audio/Sink audio.position = [ FL FR ] priority.session = $2 ${3:-} monitor.channel-volumes = true object.linger = true } }"; }
echo "context.objects = [ $(sink test-out 1000) $(sink test-other 500) $(sink test-phones 400 "device.form_factor = headphone") ]" >"$rig/conf/pipewire/pipewire.conf.d/outs.conf"
cat >"$rig/conf/wireplumber/wireplumber.conf.d/none.conf" <<'C'
wireplumber.profiles = { main = { hardware.audio = disabled, hardware.bluetooth = disabled, hardware.video-capture = disabled } }
C
export PIPEWIRE_RUNTIME_DIR="$rig/run" PULSE_RUNTIME_PATH="$rig/run/pulse" PULSE_SERVER="unix:$rig/run/pulse/native"
unset PIPEWIRE_REMOTE
rig_pids=()
rig_env=(env XDG_RUNTIME_DIR="$rig/run" XDG_CONFIG_HOME="$rig/conf" XDG_STATE_HOME="$rig/state" DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent)
"${rig_env[@]}" pipewire >"$rig/pipewire.log" 2>&1 & rig_pids+=($!)
for _ in $(seq 50); do [ -S "$rig/run/pipewire-0" ] && break; sleep 0.1; done
"${rig_env[@]}" wireplumber >"$rig/wireplumber.log" 2>&1 & rig_pids+=($!)
"${rig_env[@]}" pipewire-pulse >"$rig/pulse.log" 2>&1 & rig_pids+=($!)
trap 'kill "${rig_pids[@]}" 2>/dev/null' EXIT
sleep 1.5
