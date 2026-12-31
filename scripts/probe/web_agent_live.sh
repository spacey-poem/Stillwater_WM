#!/usr/bin/env bash
# The web agent for real, in a headless session: a real model (the `claude` command), a real Chrome, the internet. Not a test (pages change, and
# all.sh leaves it out): to see how it does. The card is answered here, as nobody else is there to.
#   [APP=google-chrome]: an everyday Chrome (a new profile of the run's, nobody signed in), where the model names the site itself
#   [APP=org.gnome.TextEditor [SHORTCUTS=1]]: that app as it is installed; its keyboard shortcuts, and what is kept of them
#   [HERE=URL]: an everyday Chrome with that page open, among other tabs: the task is about the page in front ("This page")
#   [REPLY="what to answer its questions"] [THEN="what to say after its answer"]
#   [ALLOW=text] [LATER=allow|icons|deny: what it asks about on the way] [MODEL=haiku] [START=https://www.google.com/] scripts/probe/web_agent_live.sh "TASK" [PLUGIN.so]
# What it did: /tmp/msc-web-agent-live/run.txt (NAME=: another folder), a picture of the end beside it.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
task="${1:?what should it find?}"
plugin="${2:-$root/build/plugin/stillwater/libstillwater-interface.so}"
agent="${AGENT:-$root/build/tools/web-agent/stillwater-web-agent}"
run="/tmp/msc-web-agent-${NAME:-live}"
seed="$(mktemp -d)"
trap 'rm -rf "$seed"' EXIT
printf '%s' "$task" >"$seed/task"
cat >"$seed/drive.py" <<'P'
import os, subprocess, sys, time
run, msc, agent, allow, start, model, home = sys.argv[1:8]
msg = lambda *a: subprocess.run([msc, "msg", *map(str, a)], capture_output=True, text=True).stdout
out = open(run + "/run.txt", "w")
app = os.environ.get("AGENT_APP")
if app:
    d = os.environ["HOME"] + "/.local/share/applications"; os.makedirs(d, exist_ok=True)
    open(f"{d}/google-chrome.desktop", "w").write(f"[Desktop Entry]\nType=Application\nName=Google Chrome\nCategories=WebBrowser;\nExec=google-chrome --user-data-dir={run}/prof --no-first-run --no-default-browser-check --ozone-platform=wayland --password-store=basic {os.environ.get('STILLWATER_WEB_AGENT_TEST_ARGS', '')} %U\n")
here = os.environ.get("AGENT_HERE")
if here:
    os.environ["CHROME_DESKTOP"] = "google-chrome.desktop"
    chrome = ["google-chrome", f"--user-data-dir={run}/prof", "--no-first-run", "--no-default-browser-check", "--ozone-platform=wayland", "--password-store=basic", *os.environ.get("STILLWATER_WEB_AGENT_TEST_ARGS", "").split()]
    subprocess.Popen([*chrome, "about:blank", here], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); time.sleep(9)
    subprocess.run([*chrome, here], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20); time.sleep(5)
p = subprocess.Popen([agent, *(["--app", app, "--here"] if here else ["--app", app] if app else ["--start", start]), "--model", model, "--keep-pictures", run, *(["--shortcuts"] if os.environ.get("AGENT_SHORTCUTS") else []), *(["--notify"] if os.environ.get("AGENT_THEN") else []), open(run + "/config/task").read()], stdout=out, stderr=out, env={**os.environ, "HOME": home})
end = time.time() + float(os.environ.get("AGENT_SECONDS", 200))
first = True
while p.poll() is None and time.time() < end:
    s = msg("plugin", "webagent")
    if s.startswith("asking") or "asking about an act" in s:
        time.sleep(.8)  # (a yes at once is taken for a slip)
        yes = allow if first else os.environ.get("AGENT_LATER", "deny")
        if not first: out.write(f"      (asked about an act: {yes})\n"); out.flush()
        msg("plugin", "webagent", "answer", yes)
        first = False
    elif "talking: ask" in s: time.sleep(1); msg("plugin", "webagent", "talk", "reply", os.environ.get("AGENT_REPLY") or "Whatever you think is best")
    elif "talking: hand" in s: time.sleep(1); msg("plugin", "webagent", "talk", "close")
    elif "talking: done" in s:
        time.sleep(1); then = os.environ.pop("AGENT_THEN", ""); msg("plugin", "webagent", "talk", *(["reply", then] if then else ["close"]))
    time.sleep(.3)
if p.poll() is None: p.terminate()
out.write("(exit status %s)\n" % p.wait()); out.flush()
open(run + "/shots/shot", "w").close(); time.sleep(1.5)
for f in os.listdir(run + "/shots"):
    if f.endswith(".png"): os.replace(run + "/shots/" + f, run + "/end.png")
kept = (os.environ.get("XDG_CONFIG_HOME") or os.environ["HOME"] + "/.config") + "/stillwater/app-menus"
if os.path.isdir(kept):
    for f in os.listdir(kept): out.write(f"--- {f}\n" + open(f"{kept}/{f}").read())
out.flush()
subprocess.run([msc, "msg", "quit"])
P
AGENT_APP="${APP:-${HERE:+google-chrome}}" AGENT_HERE="${HERE:-}" AGENT_REPLY="${REPLY:-}" AGENT_THEN="${THEN:-}" AGENT_LATER="${LATER:-deny}" AGENT_SHORTCUTS="${SHORTCUTS:-}" MYSHELL_WEB_AGENT_EXE="$agent" MYSHELL_CORE_HEADLESS_SHOTS=$run/shots "$root/scripts/headless-shell.sh" -t "${SECONDS_RUN:-250}" -s true -p "$plugin" -n "web-agent-${NAME:-live}" -C "$seed" -- \
    "mkdir -p $run/shots; sleep 6; python3 $run/config/drive.py $run \"\$MSC_BIN\" '$agent' '${ALLOW:-pictures}' '${START:-https://www.google.com/}' '${MODEL:-haiku}' '$HOME'" >"$run.out" 2>&1 || true
cat "$run/run.txt"
