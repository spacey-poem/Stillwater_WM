#!/usr/bin/env bash
# Styles (docs/styles.md), headless: one chosen while Settings and Files run, a person's own written, changed, broken and gone; a card
# that asks for something looks the same in all of them; Settings' picker.
#   scripts/probe/styles.sh [PLUGIN.so]      DARK=1, SPLIT=1 (with a GPU: without one the interface's process draws nothing); pictures in /tmp/msc-styles/
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
export MYSHELL_CORE_HEADLESS="${WIDE:-2560x1080}" STILLWATER_STYLES="$here/data/styles"
run="styles${DARK:+d}${SPLIT:+s}"
[ -n "${MSC_BIN:-}" ] || { export MYSHELL_CORE_HEADLESS_SHOTS="/tmp/$run-shots"; rm -rf "/tmp/$run-shots"; mkdir -p "/tmp/$run-shots/quiet"
    # No wallpaper generator: its window comes over everything on a first start.
    printf '#!/bin/sh\n' >"/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"; chmod +x "/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"
    export PATH="/tmp/$run-shots/quiet:$PATH"; }
. "$here/scripts/probe/in_session.sh" "$run" 85 true "$@"
export PYTHONDONTWRITEBYTECODE=1
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
reg=$!
py=python3; "$py" -c "from gi.repository import GLib" 2>/dev/null || py=/usr/bin/python3.12  # the one the system's gi is for
PYTHONPATH="$here/scripts/probe" HERE="$here" "$py" - <<'P'
import json, os, subprocess as sp, time
from a11y import *
core, here = os.environ['MSC_BIN'], os.environ['HERE']
out = os.path.dirname(os.environ['XDG_RUNTIME_DIR'])
out = out if os.path.exists(out + '/core.log') else os.environ['XDG_RUNTIME_DIR']
tool = here + '/build/tools/style/stillwater-style'
def say(what, ok): print(('PASS ' if ok else 'FAIL ') + what, flush=True)
def msg(*a): return sp.run([core, 'msg', *map(str, a)], capture_output=True, text=True).stdout
def use(n): sp.run([tool, '--use', n], check=True)
def grab(x, y, w, h):
    """The pixels of a part of the screen (PPM's bytes)."""
    d = sp.run(['grim', '-t', 'ppm', '-g', f'{int(x)},{int(y)} {int(w)}x{int(h)}', '-'], capture_output=True).stdout
    return d.split(b'\n', 3)[-1]
def shot(n): sp.run(['grim', f'{out}/{n}.png'], stderr=sp.DEVNULL)
def windows():
    d = json.loads(msg('plugin', 'windows'))
    return {w.get('title') or w.get('app_id'): w for s in d['workspaces'] for w in s['windows']}
def box(a, i): r = find(a, id=i).get_extents(Atspi.CoordType.WINDOW); return r.x, r.y, r.width, r.height
def start(name, *a): return sp.Popen(a, stdout=open(f'{out}/{name}.log', 'w'), stderr=sp.STDOUT)
os.makedirs(os.path.expanduser('~/Documents'), exist_ok=True)
start('files', here + '/build/tools/files-neo/stillwater-files-neo', os.path.expanduser('~')); time.sleep(3)
old = start('settings', here + '/build/tools/settings/stillwater-settings', '--page', 'windows', '--section', 'buttons')
apps = {'Files': app('Files'), 'Settings': app('Settings')}
until('both are there', lambda: find(apps['Files'], id='close') and find(apps['Settings'], id='win/btnside/left'))
time.sleep(2)
def place(n, i):
    w, b = windows()[n], box(apps[n], i)
    return w['x'] + b[0], w['y'] + b[1], b[2], b[3]
closes = {n: place(n, 'close') for n in apps}
left = place('Settings', 'win/btnside/left')
def look():
    """Each window's close button, away from the pointer."""
    return {n: grab(*c) for n, c in closes.items()}
def hover(at):
    msg('pointer', int(at[0] + at[2] * .3), int(at[1] + at[3] / 2)); time.sleep(1.2)
    return grab(*at)
def away(): msg('pointer', 1280, 1); time.sleep(.6)
use('stillwater')  # (light or dark comes to the apps once there is a settings file)
away(); time.sleep(4); first = look(); lit = hover(left); shot('0-built-in'); away()

SHOTS = os.environ['MYSHELL_CORE_HEADLESS_SHOTS']
from PIL import Image
def card():
    """The test card's buttons (captures show a box in its place, so the core's own picture)."""
    sp.Popen([core, 'msg', 'plugin', 'overlay', 'test', 'opaque'], stdout=sp.DEVNULL); time.sleep(1.5)
    open(SHOTS + '/shot', 'w').close(); time.sleep(1)
    f = [SHOTS + '/' + n for n in os.listdir(SHOTS) if n.endswith('.png')]
    im = Image.open(f[0]).convert('RGB'); im.save(f'{out}/card-{len(os.listdir(out))}.png'); os.remove(f[0])
    msg('plugin', 'overlay', 'close'); time.sleep(.8)
    w, h = im.size
    return im.crop((w // 2 - 215, h // 2 - 40, w // 2 + 215, h // 2 + 115)).tobytes()
plain = card()

use('glow')
until('Glow: Files follows', lambda: look()['Files'] != first['Files'])
until('and Settings', lambda: look()['Settings'] != first['Settings'])
until('hovered it is another too', lambda: hover(left) != lit)
shot('1-glow'); a = hover(left)
msg('pointer', int(left[0] + left[2] * .8), int(left[1] + left[3] / 2)); time.sleep(.5)
say('the light goes with the pointer', grab(*left) != a)
away()
say('a card that asks looks as it did', card() == plain)

mine = os.path.expanduser('~/.local/share/stillwater/styles'); os.makedirs(mine, exist_ok=True)
def write(t): open(mine + '/mine.json', 'w').write(t)
write('{"format": 1, "name": "Mine", "corners": {"tools": 0}, "hover": {"effect": "none"}}'); use('mine'); time.sleep(3)
until("a person's own", lambda: look()['Files'] not in (first['Files'], b''))
square = look()
say('none: nothing under the pointer', (lambda r: hover(left) == r)(grab(*left))); away()
write('{"format": 1, "name": "Mine", "corners": {"tools": 6}}')
until('changed: seen', lambda: look()['Files'] not in (first['Files'], square['Files']) and look()['Settings'] != square['Settings'])
write('{"format": 1, "name": "Mine", "corners": {"tools": "round"}}')
until('broken: the built-in one', lambda: look() == first)
until('and why is in the log', lambda: 'corners.tools' in open(out + '/files.log').read())
write('{"format": 1, "name": "Mine", "corners": {"tools": 0}}')
until('mended', lambda: look() == square)
write('{"format": 1, "name": "Mine", "corners": {"tools": "round"}}'); use('stillwater'); old.terminate(); old.wait(); time.sleep(1)
start('picker', here + '/build/tools/settings/stillwater-settings', '--page', 'appearance', '--section', 'style'); a = app('Settings')
get = lambda i: find(a, id=i)
name = lambda: next((l.split('=')[1].strip().strip('"') for l in open(os.environ['XDG_CONFIG_HOME'] + '/MyShell/TelemetryService.conf') if l.startswith('name=')), '')
press = lambda i: Atspi.Action.do_action(get(i), 0)
until('Settings lists them', lambda: all(get('appear/style/use/' + n) for n in ('stillwater', 'frost', 'glow', 'quiet')))
until("a broken one is there, can't be used", lambda: get('appear/style/row/mine') and not get('appear/style/use/mine')); time.sleep(1); shot('2-picker')
sw = 'appear/style/try/glow/switch'; was = on(get(sw), S.CHECKED); press(sw)
until('a sample can be tried', lambda: on(get(sw), S.CHECKED) != was)
say('and changes nothing', name() == 'stillwater')
press('appear/style/use/frost')
until('Use: in the file', lambda: name() == 'frost')
until('Files follows', lambda: look()['Files'] != b'' and not on(get('appear/style/use/frost'), S.SENSITIVE)); time.sleep(2.5); shot('3-frost')
write('{"format": 1, "name": "Mended"}')
until('mended: it can be used', lambda: get('appear/style/use/mine'))
use('mine'); time.sleep(3); first = {'Files': first['Files']}; look = lambda: {'Files': grab(*closes['Files'])}
os.remove(mine + '/mine.json')
until('gone: the built-in one', lambda: look() == first)
P
kill $reg 2>/dev/null
echo finished; "$core" msg quit >/dev/null
