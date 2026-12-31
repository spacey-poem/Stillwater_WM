#!/usr/bin/env bash
# Settings > Automation > Agent, headless, by keyboard and pointer, with a keyring of the run's own and a stand-in for an OpenAI-compatible
# server: choosing it, typing its address, model and key, Save, Try it, a wrong key, Forget; what is in agent.conf, and that the key isn't. (SETTINGS_BIN=, SEALED_READ=: installed ones, on sealed settings.)
# Pictures in /tmp/msc-settings-agent/.   [DARK=1] [SPLIT=1] scripts/probe/settings_agent.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
command -v gnome-keyring-daemon >/dev/null || { echo "SKIP no gnome-keyring-daemon"; exit; }
. "$here/scripts/probe/in_session.sh" "settings-agent" 60 true "$@"
export PYTHONDONTWRITEBYTECODE=1
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
printf 'test' | gnome-keyring-daemon --unlock --components=secrets >/dev/null 2>&1
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
reg=$!
py=python3; "$py" -c "from gi.repository import GLib" 2>/dev/null || py=/usr/bin/python3.12  # the one the system's gi is for
PYTHONPATH="$here/scripts/probe" HERE="$here" "$py" - <<'P'
import http.server, json, os, subprocess as sp, threading, time
from a11y import *
core, here, run = os.environ['MSC_BIN'], os.environ['HERE'], os.environ['XDG_RUNTIME_DIR']
conf = os.environ.get('XDG_CONFIG_HOME', os.path.expanduser('~/.config')) + '/stillwater/agent.conf'
seen, KEY = [], 'sk-Right.1'
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        b = json.loads(self.rfile.read(int(self.headers['Content-Length']))); seen.append((self.headers.get('Authorization'), b['model']))
        ok = self.headers.get('Authorization') == 'Bearer ' + KEY
        t = json.dumps({'note': '', 'act': 'done', 'answer': 'red' if isinstance(b['messages'][1]['content'], list) else 'harbour'})
        d = json.dumps({'choices': [{'message': {'content': t}}]} if ok else {'error': {'message': 'Incorrect API key'}}).encode()
        self.send_response(200 if ok else 401); self.send_header('Content-Length', str(len(d))); self.end_headers(); self.wfile.write(d)
    def log_message(self, *a): pass
web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H); threading.Thread(target=web.serve_forever, daemon=True).start()
url = f'http://127.0.0.1:{web.server_port}/v1'
def shot(n): time.sleep(.5); sp.run(['grim', f'/tmp/msc-settings-agent/{n}.png'], stderr=sp.DEVNULL)
env = {k: v for k, v in os.environ.items() if k.lower() not in ('http_proxy', 'https_proxy', 'all_proxy')}
sp.Popen([os.environ.get('SETTINGS_BIN') or here + '/build/tools/settings/stillwater-settings', '--page', 'agent'], stdout=open('/tmp/msc-settings-agent/settings.log', 'w'), stderr=sp.STDOUT, env=env)
a = app('Settings'); get = lambda i: find(a, id=i)
do = lambda i: Atspi.Action.do_action(get(i), 0)
texts = lambda: ' | '.join(n.get_name() or '' for n, _ in walk(a))
sealed = os.environ.get('SEALED_READ')  # with the storage service: what says the setting (the installed programs, system/storage/tests/fake_app.cpp for the interface)
file = lambda: sp.run([sealed, 'conf', 'read', 'agent'], capture_output=True, text=True).stdout if sealed else open(conf).read() if os.path.exists(conf) else ''
def fill(i, t):
    do(i); time.sleep(.3)
    Atspi.EditableText.set_text_contents(get(i), t); time.sleep(.3)
until('the page, Claude as shipped', lambda: get('agent/provider/claude') and not get('agent/url'))
shot('1-claude')
do('agent/provider/openai')
until('the other one: its fields, kept', lambda: get('agent/url') and get('agent/key') and 'provider=openai' in file())
shot('2-empty')
fill('agent/url', 'http://api.example.com/v1'); fill('agent/model', 'tide-7b')
do('agent/save'); until('an address without encryption is refused', lambda: 'needs https' in texts() and 'example.com' not in file())
fill('agent/url', url); fill('agent/key', 'sk-Wrong.1'); shot('3-typed')
until('the key is dots to who reads the screen', lambda: 'sk-Wrong' not in dump(a))
do('agent/save'); until('saved', lambda: 'Saved.' in texts() and url in file() and 'model=tide-7b' in file() and get('agent/forget'))
do('agent/check'); until('a wrong key is said', lambda: "doesn't take the key" in texts() and seen and seen[-1] == ('Bearer sk-Wrong.1', 'tide-7b'), 10); shot('4-wrong')
fill('agent/key', KEY); do('agent/save'); until('another key', lambda: 'Saved.' in texts())
do('agent/check'); until('it works', lambda: 'Works, with text and pictures.' in texts(), 10); shot('5-works')
until('the key is in no file of ours', lambda: sp.run(['grep', '-rqsF', KEY, os.path.dirname(conf), '/tmp/msc-settings-agent/settings.log']).returncode == 1)
do('agent/pictures'); until('no pictures', lambda: 'pictures=0' in file())
n = len(seen); do('agent/check'); until('then only text is tried', lambda: 'Works, with text.' in texts() and len(seen) == n + 1, 10)
do('agent/forget'); until('the key forgotten', lambda: not get('agent/forget'))
do('agent/provider/claude'); until('and back to Claude, the server remembered', lambda: 'provider=claude' in file() and url in file() and not get('agent/url'))
open('/tmp/msc-settings-agent/tree.txt', 'w').write(dump(a))
P
kill $reg
echo finished
"$core" msg quit >/dev/null
