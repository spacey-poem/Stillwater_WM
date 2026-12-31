#!/usr/bin/env bash
# Mac-like's icons for the apps, headless (docs/plugins.md "App icons"): one it has, one it hasn't (on a tile), a picture that is broken,
# blank or gone, an app with no icon at all, the switch, another bar; the licence on its page; its window buttons on every kind of window.
#   scripts/probe/plugin_maclike_icons.sh [PLUGIN.so]      DARK=1; SIZE=1500x2300: a page whole; pictures in /tmp/msc-maclike-icons/
# Build it first: packages/maclike/build.sh
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
export MYSHELL_CORE_HEADLESS=${SIZE:-1920x1080} STILLWATER_STYLES="$here/data/styles"
run="maclike-icons${DARK:+-dark}"
[ -n "${MSC_BIN:-}" ] || { export MYSHELL_CORE_HEADLESS_SHOTS="/tmp/$run-shots"; rm -rf "/tmp/$run-shots"; mkdir -p "/tmp/$run-shots/quiet"
    printf '#!/bin/sh\n' >"/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"; chmod +x "/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"
    export PATH="/tmp/$run-shots/quiet:$PATH"; }
. "$here/scripts/probe/in_session.sh" "$run" 100 true "$@"
export PYTHONDONTWRITEBYTECODE=1
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
reg=$!
py=python3; "$py" -c "from gi.repository import GLib" 2>/dev/null || py=/usr/bin/python3.12
PYTHONPATH="$here/scripts/probe" HERE="$here" "$py" - <<'P'
import glob, json, os, re, shutil, socket, subprocess as sp, time
from a11y import *
core, here = os.environ['MSC_BIN'], os.environ['HERE']
rt, shots = os.environ['XDG_RUNTIME_DIR'], os.environ['MYSHELL_CORE_HEADLESS_SHOTS']
out = os.path.dirname(rt) if os.path.exists(os.path.dirname(rt) + '/core.log') else rt
data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
conf = os.environ['XDG_CONFIG_HOME'] + '/MyShell/TelemetryService.conf'
mac, bar = 'dev.example.maclike', 'ext-dev-example-maclike-dock'
def say(what, ok): print(('PASS ' if ok else 'FAIL ') + what, flush=True)
def msg(*a): return sp.run([core, 'msg', *map(str, a)], capture_output=True, text=True).stdout
def ask(line):
    s = socket.socket(socket.AF_UNIX); s.connect(rt + '/myshell-wm.sock'); s.sendall((line + '\n').encode()); s.settimeout(.4)
    try:
        while s.recv(65536): pass
    except TimeoutError: pass
def shot(n):
    time.sleep(.6); open(shots + '/shot', 'w').close()
    for _ in range(80):
        if not os.path.exists(shots + '/shot'): break
        time.sleep(.03)
    time.sleep(.4)
    for g in glob.glob(shots + '/*.png'): shutil.move(g, f'{out}/{n}.png')
def start(n, *a): return sp.Popen(a, stdout=open(f'{out}/{n}.log', 'w'), stderr=sp.STDOUT)
def icon(app):  # (what it shows, its own)
    a = msg('plugin', 'icons', app).split('\n')
    return a[0], a[1].removeprefix('own ')
def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + '.new', 'w') as f: f.write(text)
    os.replace(path + '.new', path)

svg = '<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64">%s</svg>'
apps = data + '/applications/'
own = data + '/own.svg'; write(own, svg % '<path d="M32 4 L60 60 L4 60 Z" fill="#8040c0"/>')
def entry(id, name, icon): write(apps + id + '.desktop', f'[Desktop Entry]\nType=Application\nName={name}\nExec=zenity --info --text={name}\n' + (f'Icon={icon}\n' if icon else ''))
entry('org.mozilla.firefox', 'Firefox', 'firefox'); entry('org.probe.Harbour', 'Harbour', own); entry('org.probe.Nameless', 'Nameless', 'no-such-icon')
entry('org.gimp.GIMP', 'GIMP', own); entry('com.spotify.Client', 'Spotify', own); entry('org.kde.krita', 'Krita', '')
hollow = data + '/hollow.svg'; write(hollow, svg % ''); entry('org.probe.Blank', 'Blank', hollow)

pkg = f'{data}/stillwater/plugins/{mac}'
shutil.copytree(f'{here}/build/plugin-pkg/{mac}', pkg, dirs_exist_ok=True)
if os.path.exists(pkg + '/SIGNATURE'): os.remove(pkg + '/SIGNATURE')
listed = json.load(open(pkg + '/assets/icons/apps.json'))['icons']
def picture(name): return pkg + '/assets/icons/' + next(f for f, names in listed.items() if name in names)
write(picture('org.gimp.GIMP'), '<svg xmlns="http://www.w3.org/2000/svg"><rect')
write(picture('com.spotify.Client'), svg % '')
os.remove(picture('krita'))
until('Mac-like is there', lambda: mac in msg('plugin', 'pkg', 'list'))
until('no pack yet: its own', lambda: icon('org.probe.Harbour') == (own, own))
msg('plugin', 'pkg', 'enable', mac); time.sleep(1); ask('SET_BAR_STYLE ' + bar)
until('its bar: Firefox has its picture', lambda: icon('org.mozilla.firefox')[0] == picture('org.mozilla.firefox'))
tile = icon('org.probe.Harbour')[0]
say('an app it has none for: its own on a tile', '/app-icons/' in tile and icon('org.probe.Harbour')[1] == own)
say('a broken picture and a blank one: the same', '/app-icons/' in icon('org.gimp.GIMP')[0] and '/app-icons/' in icon('com.spotify.Client')[0])
say('one that is gone, or no icon anywhere: none, for a letter', icon('org.kde.krita') == ('', '') and icon('org.probe.Nameless') == ('', ''))
style = f'ext-{mac}_mac-like'
m = until('the card that asks about its style', lambda: re.search(r'(?<!non-)modal at (-?\d+),(-?\d+) (\d+)x(\d+)', msg('plugin', 'overlay')))
x, y, w, h = map(int, m.groups()); x, y = x + w - 70, y + h - 45
msg('pointer', x, y); time.sleep(.8); msg('pointer', x, y, 'press'); time.sleep(.06); msg('pointer', x, y, 'release')
until('yes: its style with it', lambda: 'name=' + style in open(conf).read().replace('"', ''))

start('files', here + '/build/tools/files-neo/stillwater-files-neo'); app('Files'); time.sleep(1.5)
start('settings', here + '/build/tools/settings/stillwater-settings', '--page', 'plugins'); a = app('Settings'); time.sleep(2.5)
W = int(os.environ['MYSHELL_CORE_HEADLESS'].split('x')[0])
msg('pointer', W // 2 + 40, 61); time.sleep(.3); msg('pointer', W // 2 + 51, 61); time.sleep(.6); shot('1-windows')
def press(n): n.get_action_iface().do_action(0)
row = until('Settings lists it', lambda: find(a, id='pkg/row/' + mac)); press(row); time.sleep(1.5)
get = lambda i: find(a, id=i)
row = until('its page says whose icons, and under what', lambda: get(f'pkg/credit/license/{mac}/1') or get(f'pkg/credit/license/{mac}/0'))
shot('2-page')
start('apps', here + '/build/probe/hosted_probe', '80', *[n + '@0' for n in ('org.probe.Harbour', 'org.mozilla.firefox', 'org.probe.Nameless', 'org.gnome.Terminal')]); time.sleep(3); shot('3-apps')
x, y, w, h = map(int, msg('plugin', 'skiabar', 'target', 'start').split()[:4]); x, y = x + w // 2, y + h // 2
msg('pointer', x, y); time.sleep(.2); msg('pointer', x, y, 'press'); msg('pointer', x, y, 'release'); time.sleep(1.5); shot('3-launcher'); msg('key', '0xff1b')

store = f"{os.environ['XDG_CONFIG_HOME']}/stillwater/plugins/{mac}.json"
now = json.load(open(store)) if os.path.exists(store) else {}
write(store, json.dumps({**now, 'app-icons': False}))
until('its switch off: its own again', lambda: icon('org.probe.Harbour')[0] == own and '/maclike' not in icon('org.mozilla.firefox')[0], 12); time.sleep(1); shot('4-off')
write(store, json.dumps({**now, 'app-icons': True}))
until('on: the tile, the same one', lambda: icon('org.probe.Harbour')[0] == tile, 12)
write(pkg + '/assets/icons/apps.json', '{"icons": ['); msg('plugin', 'pkg', 'reload', mac)
until('a broken list: their own', lambda: icon('org.probe.Harbour')[0] == own, 12)
write(pkg + '/assets/icons/apps.json', json.dumps({'format': 1, 'tile': {}, 'icons': listed})); msg('plugin', 'pkg', 'reload', mac)
until('mended', lambda: '/app-icons/' in icon('org.probe.Harbour')[0], 12)
msg('plugin', 'reload'); msg('plugin', 'barstyle')
until('there after a reload of the interface', lambda: '/app-icons/' in icon('org.probe.Harbour')[0], 12)
ask('SET_BAR_STYLE sidebar')
until('another bar: their own', lambda: icon('org.probe.Harbour')[0] == own)
P
[ $? = 0 ] || echo 'FAIL the script stopped'
kill $reg 2>/dev/null
echo finished; "$core" msg quit >/dev/null
