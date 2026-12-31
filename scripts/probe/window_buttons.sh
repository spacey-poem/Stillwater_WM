#!/usr/bin/env bash
# Window buttons at the end the person chose, headless: Settings > Appearance > Windows > Window buttons (its side, its switches, a button dragged
# to the other end) with Files, Settings, Music's frame and a bar of the shell's own following it live.
#   scripts/probe/window_buttons.sh [PLUGIN.so]      DARK=1, SPLIT=1, WIDE=WxH; pictures in /tmp/msc-winbuttons/
# Needs packages/music/build.sh for Music (left out without it).
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
export MYSHELL_CORE_HEADLESS="${WIDE:-2560x1080}"
. "$here/scripts/probe/in_session.sh" "winbuttons${DARK:+d}${SPLIT:+s}" 75 true "$@"
export PYTHONDONTWRITEBYTECODE=1
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
reg=$!
py=python3; "$py" -c "from gi.repository import GLib" 2>/dev/null || py=/usr/bin/python3.12  # the one the system's gi is for
PYTHONPATH="$here/scripts/probe" HERE="$here" "$py" - <<'P'
import json, os, shutil, subprocess as sp, time
from a11y import *
core, here = os.environ['MSC_BIN'], os.environ['HERE']
cfg = os.environ.get('XDG_CONFIG_HOME', os.path.expanduser('~/.config'))
out = os.path.dirname(os.environ['XDG_RUNTIME_DIR'])
out = out if os.path.exists(out + '/core.log') else os.environ['XDG_RUNTIME_DIR']
conf = cfg + '/MyShell/TelemetryService.conf'
def shot(n): time.sleep(.7); sp.run(['grim', f'{out}/{n}.png'], stderr=sp.DEVNULL)
def msg(*a): return sp.run([core, 'msg', *map(str, a)], capture_output=True, text=True).stdout
def start(name, *a): return sp.Popen(a, stdout=open(f'{out}/{name}.log', 'w'), stderr=sp.STDOUT)
def layout():
    for l in open(conf):
        if l.startswith('layout='): return l.strip()[7:].strip('"')
def windows():
    d = json.loads(msg('plugin', 'windows'))
    return {w.get('title') or w.get('app_id'): w for s in d['workspaces'] for w in s['windows']}
def box(n): r = n.get_extents(Atspi.CoordType.WINDOW); return r.x, r.y, r.width, r.height
def press(a, i): Atspi.Action.do_action(find(a, id=i), 0)
def ends(a, ids, width):
    """Which of the buttons are at the left end, which at the right, in order."""
    b = sorted((box(find(a, id=i))[0], i.split('/')[-1]) for i in ids if find(a, id=i))
    return [n for x, n in b if x < width / 2], [n for x, n in b if x >= width / 2]
BTN = ['minimize', 'maximize', 'close']

for d in ('Documents', 'Pictures', 'Music', 'Downloads', 'Projects/harbour'): os.makedirs(os.path.expanduser('~/' + d), exist_ok=True)
start('files', here + '/build/tools/files-neo/stillwater-files-neo', os.path.expanduser('~'))
time.sleep(3); shot('0-files')
start('settings', here + '/build/tools/settings/stillwater-settings', '--page', 'windows', '--section', 'buttons')
f, s = app('Files'), app('Settings')
W = {'f': 0, 's': 0}
def width(a): return box(a.get_child_at_index(0))[2]
until('as shipped at the right, in Files', lambda: ends(f, BTN, width(f)) == ([], ['minimize', 'maximize', 'close']))
until('and in Settings', lambda: ends(s, BTN, width(s)) == ([], ['minimize', 'maximize', 'close']))
until("the page's own controls", lambda: find(s, id='win/btnside/left') and find(s, id='win/btn/close'))
shot('1-right')
press(s, 'win/btnside/left')
until('Left: saved', lambda: layout() == 'close,maximize,minimize:' or layout() == 'minimize,maximize,close:' or layout() == 'close,minimize,maximize:')
print('layout', layout(), flush=True)
until('Settings has them at the left', lambda: ends(s, BTN, width(s))[1] == [] and len(ends(s, BTN, width(s))[0]) == 3)
until('Files too, live', lambda: ends(f, BTN, width(f))[1] == [] and len(ends(f, BTN, width(f))[0]) == 3)
shot('2-left')
press(s, 'sidebar/close'); shot('3-left-folded')
until("folded, nothing lies on another", lambda: (lambda m, t, b: m[0] + m[2] <= t[0] and t[0] + t[2] <= b[0])(
    box(find(s, id='maximize')), box(find(s, id='sidebar/close')), box(find(s, id='back'))))
press(s, 'sidebar/close')
press(s, 'win/btnshow/minimize')
until('no minimize button', lambda: 'minimize' not in layout() and not find(f, id='minimize'))
press(s, 'win/btnshow/minimize')
until('there again', lambda: 'minimize' in layout() and find(f, id='minimize'))
press(s, 'win/btnside/right')
until('Right: as they were', lambda: ends(f, BTN, width(f)) == ([], ['minimize', 'maximize', 'close']))

# Close by hand to the other end.
w = windows()['Settings']
bx, by, bw, bh = box(find(s, id='win/btn/close'))
lx = box(find(s, id='win/btn/minimize'))[0]
x0, y0 = w['x'] + bx + bw / 2, w['y'] + by + bh / 2
def ptr(x, y, *a): msg('pointer', int(x), int(y), *a)
ptr(x0, y0); ptr(x0, y0, 'press')
for i in range(1, 13): ptr(x0 - i * 26, y0 + i % 3); time.sleep(.03)
shot('4-drag')
ptr(x0 - 12 * 26, y0, 'release')
until('dragged: close alone at the left', lambda: layout() == 'close:minimize,maximize')
until('and so in Files', lambda: ends(f, BTN, width(f)) == (['close'], ['minimize', 'maximize']))
shot('5-both-ends')
press(f, 'close')
until('and it closes', lambda: 'Files' not in str(list(windows())) or not find(f, id='close'))

pkg = here + '/build/plugin-pkg/dev.stillwater.music'
if os.path.exists(pkg + '/app.wasm'):
    dst = os.path.expanduser('~/.local/share/stillwater/plugins'); os.makedirs(dst, exist_ok=True); shutil.copytree(pkg, dst + '/dev.stillwater.music', dirs_exist_ok=True)
    os.makedirs(cfg + '/stillwater', exist_ok=True)
    json.dump({'enabled': {'dev.stillwater.music': {'permissions': ['media.library']}}}, open(cfg + '/stillwater/plugins.json', 'w'))
    env = dict(os.environ, PROBE_SSD='1', PROBE_TITLE='Tides', PROBE_APP_ID='org.gnome.Ptyxis')
    sp.Popen([here + '/build/probe/window_probe', '300'], env=env, stdout=sp.DEVNULL, stderr=sp.DEVNULL)
    start('music', here + '/build/tools/app-host/stillwater-app', 'dev.stillwater.music', 'music')
    time.sleep(6); shot('6-music-and-tides')
    press(s, 'win/btnside/left'); time.sleep(2.5); shot('7-music-left')
P
kill $reg 2>/dev/null
echo finished; "$core" msg quit >/dev/null
