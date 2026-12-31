#!/usr/bin/env bash
# Styles that come with packages (docs/plugins.md "Styles"), headless: Mac-like's is asked about as its bar is chosen; no, then yes from
# Settings; the window buttons with it and back; an update, a broken one, turned off; a package of nothing but a style, by the installer.
#   scripts/probe/plugin_style.sh [PLUGIN.so]      DARK=1; pictures in /tmp/msc-plugin-style/ (cards too)
# Build it first: packages/maclike/build.sh
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
export MYSHELL_CORE_HEADLESS=1920x1080 STILLWATER_STYLES="$here/data/styles"
run="plugin-style${DARK:+-dark}"
[ -n "${MSC_BIN:-}" ] || { export MYSHELL_CORE_HEADLESS_SHOTS="/tmp/$run-shots"; rm -rf "/tmp/$run-shots"; mkdir -p "/tmp/$run-shots/quiet"
    # No wallpaper generator: its window comes over everything on a first start.
    printf '#!/bin/sh\n' >"/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"; chmod +x "/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"
    export PATH="/tmp/$run-shots/quiet:$PATH"; }
. "$here/scripts/probe/in_session.sh" "$run" 130 true "$@"
export PYTHONDONTWRITEBYTECODE=1
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
reg=$!
py=python3; "$py" -c "from gi.repository import GLib" 2>/dev/null || py=/usr/bin/python3.12  # the one the system's gi is for
PYTHONPATH="$here/scripts/probe" HERE="$here" "$py" - <<'P'
import glob, json, os, re, shutil, socket, subprocess as sp, time
from a11y import *
core, here = os.environ['MSC_BIN'], os.environ['HERE']
rt, shots = os.environ['XDG_RUNTIME_DIR'], os.environ['MYSHELL_CORE_HEADLESS_SHOTS']
out = os.path.dirname(rt) if os.path.exists(os.path.dirname(rt) + '/core.log') else rt
data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
state = os.environ.get('XDG_STATE_HOME') or os.path.expanduser('~/.local/state')
conf = os.environ['XDG_CONFIG_HOME'] + '/MyShell/TelemetryService.conf'
mac, bar = 'dev.example.maclike', 'ext-dev-example-maclike-dock'
style = f'ext-{mac}_mac-like'
copy = f'{state}/stillwater/package-styles/{style}.json'
def say(what, ok): print(('PASS ' if ok else 'FAIL ') + what, flush=True)
def msg(*a): return sp.run([core, 'msg', *map(str, a)], capture_output=True, text=True).stdout
def ask(line, secs=.4):
    s = socket.socket(socket.AF_UNIX); s.connect(rt + '/myshell-wm.sock'); s.sendall((line + '\n').encode()); s.settimeout(secs)
    got = b''
    try:
        while d := s.recv(65536): got += d
    except TimeoutError: pass
    return s, got.decode(errors='replace')
def key(section, k):
    now = ''
    for l in open(conf) if os.path.exists(conf) else ():
        if l.startswith('['): now = l.strip()[1:-1]
        elif now == section and l.startswith(k + '='): return l.split('=', 1)[1].strip().strip('"')
    return ''
name, buttons = lambda: key('Style', 'name'), lambda: key('WindowButtons', 'layout')
def card():
    m = re.search(r'modal at (-?\d+),(-?\d+) (\d+)x(\d+)', msg('plugin', 'overlay').replace('non-modal', 'other'))
    return tuple(map(int, m.groups())) if m else None
def click(x, y):
    msg('pointer', x, y); time.sleep(.15); msg('pointer', x, y, 'press'); time.sleep(.06); msg('pointer', x, y, 'release'); time.sleep(.3)
def shot(n):
    time.sleep(.6); open(shots + '/shot', 'w').close()
    for _ in range(80):
        if not os.path.exists(shots + '/shot'): break
        time.sleep(.03)
    time.sleep(.4)
    for g in glob.glob(shots + '/*.png'): shutil.move(g, f'{out}/{n}.png')
def yes():
    x, y, w, h = card(); time.sleep(.8); click(x + w - 70, y + h - 45)
def write(path, text):
    with open(path + '.new', 'w') as f: f.write(text)
    os.replace(path + '.new', path)
def start(n, *a): return sp.Popen(a, stdout=open(f'{out}/{n}.log', 'w'), stderr=sp.STDOUT)

os.makedirs(data + '/stillwater/plugins', exist_ok=True)
pkg = f'{data}/stillwater/plugins/{mac}'
shutil.copytree(f'{here}/build/plugin-pkg/{mac}', pkg, dirs_exist_ok=True)
if os.path.exists(pkg + '/SIGNATURE'): os.remove(pkg + '/SIGNATURE')
until('Mac-like is there', lambda: mac in msg('plugin', 'pkg', 'list'))
s, got = ask('STYLE_ASK ' + style); say('turned off: nothing to ask', 'NOT_CHOSEN' in got and not card())
msg('plugin', 'pkg', 'enable', mac); time.sleep(2)
say('turned on: no style by itself', not card() and name() in ('', 'stillwater'))
for bad in ('frost', 'ext-../../x', 'ext-dev.example.maclike_none', 'ext-dev.example.maclike-mac-like'):
    s, got = ask('STYLE_ASK ' + bad); say(f'{bad}: refused', 'NOT_CHOSEN' in got and not card())

before = buttons()
ask('SET_BAR_STYLE ' + bar)
until('its bar chosen: the system asks', card); time.sleep(1.5); shot('1-card')
say('nothing is on before the answer', name() in ('', 'stillwater') and buttons() == before and not os.path.exists(copy))
s, got = ask('STYLE_ASK ' + style); say('one question at a time', 'NOT_CHOSEN' in got)
msg('key', '0xff1b'); until('Escape: no', lambda: not card())
time.sleep(1); say('and it is no', name() in ('', 'stillwater') and buttons() == before)
say('the bar is Mac-like all the same', bar in msg('plugin', 'barstyle'))
ask('SET_BAR_STYLE ' + bar); time.sleep(.5); say('the same bar again: not asked again', not card())

start('settings', here + '/build/tools/settings/stillwater-settings', '--page', 'appearance', '--section', 'style'); a = app('Settings')
get = lambda i: find(a, id=i)
until('Settings lists it', lambda: get('appear/style/use/' + style)); time.sleep(1.5); shot('2-settings')
s, got = ask('STYLE_ASK ' + style, .1); msg('key', '0xff0d')
time.sleep(.3); say('a key meant for something else is no yes', card() and name() in ('', 'stillwater'))
s.settimeout(3); yes()
try: told = s.recv(4096).decode()
except TimeoutError: told = ''
until('yes: in force', lambda: name() == style); say('who asked is told', 'STYLE_CHOSEN ' + style in told)
say('window buttons on the left', buttons() == 'close,minimize,maximize:')
say('the checked copy', os.path.exists(copy) and json.load(open(copy))['name'] == 'Mac-like')
until('Settings says it is in use', lambda: not on(get('appear/style/use/' + style), S.SENSITIVE)); time.sleep(2.5); shot('3-in-force')

src = pkg + '/assets/styles/mac-like.json'; text = open(src).read()
write(src, text.replace('"button": 7', '"button": 12')); msg('plugin', 'pkg', 'reload', mac)
until('an update: the copy follows', lambda: '"button": 12' in open(copy).read())
write(src, '{"format": 1, "name": "x", "script": 1}'); msg('plugin', 'pkg', 'reload', mac); time.sleep(2)
say('a broken update: the last good one meanwhile', '"button": 12' in open(copy).read())
write(src, text); msg('plugin', 'pkg', 'reload', mac); time.sleep(8)
say('mended: still in force', name() == style and '"button": 7' in open(copy).read() and not card())
msg('plugin', 'pkg', 'disable', mac)
until('turned off: the built-in style', lambda: name() == 'stillwater', 12)
say('and the window buttons where they were', buttons() in (before, 'minimize,maximize,close') or buttons() == ':minimize,maximize,close')
say('the copy is gone', not os.path.exists(copy))
until('Settings has it no more', lambda: not get('appear/style/use/' + style))

# Nothing but a style, through the installer.
tool, d = here + '/build/libs/plugins/stillwater-pkg', os.path.expanduser('~/looks')
os.makedirs(d + '/assets', exist_ok=True)
json.dump({'id': 'dev.probe.looks', 'name': 'Harbour looks', 'version': '1.0.0', 'sdk': '^1.0', 'author': 'Probe',
           'contributes': {'styles': [{'id': 'calm', 'title': 'Calm', 'file': 'assets/calm.json'}]}}, open(d + '/manifest.json', 'w'))
write(d + '/assets/calm.json', '{"format": 1, "name": "Calm", "hover": {"effect": "explode"}}')
r = sp.run([tool, 'pack', '--unsigned', d, d + '.swplugin'], capture_output=True, text=True)
say('packing one that is no style: refused', r.returncode != 0 and 'hover.effect' in r.stderr)
write(d + '/assets/calm.json', '{"format": 1, "name": "Calm", "hover": {"effect": "fade"}, "corners": {"button": 4}}')
r = sp.run([tool, 'pack', '--unsigned', d, d + '.swplugin'], capture_output=True, text=True)
say('packed, and info names it', r.returncode == 0 and 'style: Calm' in sp.run([tool, 'info', d + '.swplugin'], capture_output=True, text=True).stdout)
start('installer', here + '/build/tools/app-host/stillwater-app', '--install', d + '.swplugin')
def window():
    q = [json.loads(msg('plugin', 'windows'))]
    while q:
        o = q.pop()
        if isinstance(o, dict):
            if o.get('app_id') == 'myshell-dialog:stillwater-installer': return o
            q += o.values()
        elif isinstance(o, list): q += o
until('the installer', window); time.sleep(2); shot('4-installer')
def press():
    w = window(); click(w['x'] + w['width'] - 70, w['y'] + w['height'] - 38)
press(); time.sleep(2); shot('5-installed')
say('installed: not used by itself', name() == 'stillwater' and not card())
press(); until('Use this style: the system asks', card); shot('6-asked'); yes()
until('yes: Calm is on', lambda: name() == 'ext-dev.probe.looks_calm')
say('it says nothing of window buttons: they stay', buttons() in (before, ':minimize,maximize,close'))
image = glob.glob(os.path.expanduser('~/Plugins/*.swplugin'))
for f in image: os.remove(f)
until('its package thrown away: the built-in one', lambda: bool(image) and name() == 'stillwater', 20)

# A bar with its style, through the installer: "Use this bar" is not yet a yes to the style.
d = os.path.expanduser('~/mac'); shutil.copytree(pkg, d)
m = json.load(open(d + '/manifest.json')); m['id'], m['name'] = 'dev.probe.mac', 'Harbour dock'; json.dump(m, open(d + '/manifest.json', 'w'))
sp.run([tool, 'pack', '--unsigned', d, d + '.swplugin'], capture_output=True)
start('installer2', here + '/build/tools/app-host/stillwater-app', '--install', d + '.swplugin')
until('the installer again', window); time.sleep(2); shot('7-installer-bar'); press(); time.sleep(3); press()
until('Use this bar: the bar comes, and the system asks', lambda: 'dev-probe-mac-dock' in msg('plugin', 'barstyle') and card(), 15)
say('nothing on before the answer', name() == 'stillwater' and 'close,minimize' not in buttons()); yes()
until('yes: its style is on', lambda: name() == 'ext-dev.probe.mac_mac-like' and buttons() == 'close,minimize,maximize:')
P
kill $reg 2>/dev/null
echo finished; "$core" msg quit >/dev/null
