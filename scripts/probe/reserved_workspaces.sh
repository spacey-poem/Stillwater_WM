#!/usr/bin/env bash
# Reserved numbered workspaces, headless (plugin roles/fixed_workspaces.cpp reservedAgainst,
# placeNewWindow in roles/tiling.cpp). A rule sends app id "probeA" to workspace 3, and 3 is
# reserved (workspace_reserved.json, seeded). window_probe clients stand in for apps.
#   a  on workspace 3, another app opens: outside 3, on the strip
#   b  on workspace 3, the assigned app opens: on 3
#   c  SET_WORKSPACE_RESERVED []: the reservation off, another app opens on 3 again
#   d  SET_WORKSPACE_RESERVED [3]; Super+Shift+3 moves a window in by hand all the same
# (a also checks that the view follows the window out, to its fresh workspace.)
# Answers in /tmp/msc-reserved-ws/answers.txt (PASS/FAIL lines).
#   scripts/probe/reserved_workspaces.sh [PLUGIN.so]
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
plugin="${1:-$root/build/plugin/stillwater/libstillwater-interface.so}"
probe="$root/build/probe/window_probe"
[ -x "$probe" ] || { echo "no $probe (scripts/probe/build.sh)" >&2; exit 1; }
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
mkdir -p "$seed/stillwater"
echo '[{"app_id":"probeA","label":"Probe A","title":"","workspace":3,"first_only":false,"enabled":true}]' \
    >"$seed/stillwater/workspace_assignments.json"
echo '[3]' >"$seed/stillwater/workspace_reserved.json"

cat >"$seed/drive.sh" <<EOS
#!/bin/bash
set -u
run=/tmp/msc-reserved-ws
sock() { python3 "$root/scripts/probe/sock.py" "\$@"; }
check() { local name=\$1; shift; if eval "\$@"; then echo "PASS \$name"; else echo "FAIL \$name (\$*)"; fi; }
# Each shown workspace as "<index>:<fixed>:<app ids>", and the active one.
layout() {
    python3 - <<'PY'
import json, os, socket, time
s = socket.socket(socket.AF_UNIX)
s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test 1\nGET_WINDOWS\n")
s.settimeout(0.3); buf = b""; end = time.time() + 1.0
while time.time() < end:
    try: buf += s.recv(1 << 20)
    except socket.timeout: pass
for line in buf.decode(errors="replace").splitlines():
    if line.startswith("{"):
        j = json.loads(line)
        print("active", j.get("active"))
        for w in j["workspaces"]:
            print("ws %s:%s:%s" % (w.get("id"), w.get("fixed", 0), ",".join(x.get("app_id", "") for x in w["windows"])))
        break
PY
}
on3() { grep -E "^ws [0-9]+:3:" "\$1" | cut -d: -f3; }
super() { "\$MSC_BIN" msg key "\$1" "\$2" >/dev/null; }
sleep 16
{
echo "--- reserved at start"
sock 0.5 GET_WORKSPACE_RESERVED | tee \$run/r0.txt
check reserved-loaded 'grep -q "EVENT:WORKSPACE_RESERVED \[3\]" \$run/r0.txt'

echo "--- a. another app, opened on workspace 3"
super 0x33 24; sleep 1
PROBE_APP_ID=probeOther "$probe" 120 >>\$run/other.log 2>&1 &
sleep 3
layout | tee \$run/a.txt
check a-not-on-3 '! on3 \$run/a.txt | grep -q probeOther'
check a-on-strip 'grep -E "^ws [0-9]+:0:.*probeOther" \$run/a.txt >/dev/null'
check a-view-follows 'grep -E "^ws \$(sed -n "s/^active //p" \$run/a.txt):0:.*probeOther" \$run/a.txt >/dev/null'

echo "--- b. the assigned app, opened anywhere"
PROBE_APP_ID=probeA "$probe" 120 >>\$run/a.log 2>&1 &
sleep 3
layout | tee \$run/b.txt
check b-on-3 'on3 \$run/b.txt | grep -q probeA'

echo "--- c. reservation off: another app opens on 3"
sock 0.5 "SET_WORKSPACE_RESERVED []" | tee \$run/c0.txt
check c-saved 'grep -q "\[\]" \$run/config/stillwater/workspace_reserved.json'
super 0x33 24; sleep 1
PROBE_APP_ID=probeThird "$probe" 120 >>\$run/third.log 2>&1 &
third=\$!
sleep 3
layout | tee \$run/c.txt
check c-on-3 'on3 \$run/c.txt | grep -q probeThird'

echo "--- d. reserved again; Super+Shift+3 moves a window in by hand"
kill \$third; sleep 1.5   # room on 3 (two windows a workspace by default)
sock 0.5 "SET_WORKSPACE_RESERVED [3]" >/dev/null
python3 - <<'PY'
import json, os, socket, time
s = socket.socket(socket.AF_UNIX)
s.connect(os.environ["XDG_RUNTIME_DIR"] + "/myshell-wm.sock")
s.sendall(b"HELLO test 1\nGET_WINDOWS\n")
s.settimeout(0.3); buf = b""; end = time.time() + 1.0
while time.time() < end:
    try: buf += s.recv(1 << 20)
    except socket.timeout: pass
for line in buf.decode(errors="replace").splitlines():
    if line.startswith("{"):
        for w in json.loads(line)["workspaces"]:
            for x in w["windows"]:
                if x.get("app_id") == "probeOther":
                    s.sendall(b"FOCUS_WINDOW %d\n" % x["id"]); time.sleep(0.3)
PY
sleep 0.5
super 0x33 25; sleep 1.5
layout | tee \$run/d.txt
check d-moved-in 'on3 \$run/d.txt | grep -q probeOther'
} >\$run/answers.txt 2>&1
EOS
chmod +x "$seed/drive.sh"
"$root/scripts/headless-shell.sh" -s true -t 60 -p "$plugin" -n reserved-ws -C "$seed" -- "$seed/drive.sh" >/dev/null 2>&1 || true
cat /tmp/msc-reserved-ws/answers.txt
