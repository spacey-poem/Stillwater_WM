#!/usr/bin/env bash
# Menus' glass and motion (a style's `menu`, docs/styles.md; window-motion.popout-look, docs/plugins.md), headless: the desktop's menu in
# the built-in style, then in Mac-like's, its control centre, and both with its "Glass menus" switched off.
#   [DARK=1] scripts/probe/menu_glass.sh [PLUGIN.so]      PASS/FAIL lines; pictures in /tmp/msc-menu-glass/: *-way.png is a sheet of the
#                                                         opening's frames, half size
# Build it first: packages/maclike/build.sh
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
run="menu-glass${DARK:+-dark}" size=1280x800
export MYSHELL_CORE_HEADLESS=$size STILLWATER_STYLES="$here/data/styles" MYSHELL_CORE_HEADLESS_RECORD="/tmp/$run-rec"
[ -n "${MSC_BIN:-}" ] || { export MYSHELL_CORE_HEADLESS_SHOTS="/tmp/$run-shots"; rm -rf "/tmp/$run-shots" "/tmp/$run-rec"; mkdir -p "/tmp/$run-shots/quiet" "/tmp/$run-rec"
    printf '#!/bin/sh\n' >"/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"; chmod +x "/tmp/$run-shots/quiet/stillwater-wallpaper-viewer"
    export PATH="/tmp/$run-shots/quiet:$PATH"; }
. "$here/scripts/probe/in_session.sh" "$run" 75 true "$@"
HERE="$here" python3 - <<'P'
import glob, json, os, re, shutil, socket, subprocess as sp, time
from PIL import Image, ImageChops, ImageDraw, ImageStat
core, here = os.environ['MSC_BIN'], os.environ['HERE']
rt, shots, rec = os.environ['XDG_RUNTIME_DIR'], os.environ['MYSHELL_CORE_HEADLESS_SHOTS'], os.environ['MYSHELL_CORE_HEADLESS_RECORD']
out = os.path.dirname(rt) if os.path.exists(os.path.dirname(rt) + '/core.log') else rt
data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
state = os.environ.get('XDG_STATE_HOME') or os.path.expanduser('~/.local/state')
mac = 'dev.example.maclike'; bar, style = 'ext-dev-example-maclike-dock', f'ext-{mac}_mac-like'
copy = f'{state}/stillwater/package-styles/{style}.json'
setting = os.environ['XDG_CONFIG_HOME'] + f'/stillwater/plugins/{mac}.json'
def say(what, ok, more=''): print(('PASS ' if ok else 'FAIL ') + what + (f': {more}' if more != '' and not ok else ''), flush=True)
def msg(*a): return sp.run([core, 'msg', *map(str, a)], capture_output=True, text=True).stdout
def ask(line):
    s = socket.socket(socket.AF_UNIX); s.connect(rt + '/myshell-wm.sock'); s.sendall((line + '\n').encode()); s.settimeout(.3)
    try:
        while s.recv(65536): pass
    except TimeoutError: pass
def until(what, f, secs=12):
    end = time.time() + secs
    while time.time() < end:
        if f(): return say(what, True)
        time.sleep(.15)
    say(what, False)
def click(x, y, button=()):
    msg('pointer', x, y); time.sleep(.15); msg('pointer', x, y, 'press', *button); time.sleep(.05); msg('pointer', x, y, 'release', *button)
def shot(n):
    open(shots + '/shot', 'w').close()
    for _ in range(80):
        if not os.path.exists(shots + '/shot'): break
        time.sleep(.03)
    time.sleep(.3)
    for g in glob.glob(shots + '/*.png'): shutil.move(g, f'{out}/{n}.png')
    return Image.open(f'{out}/{n}.png').convert('RGB')
# Every frame of what `do` starts; a sheet of eight of them.
def filmed(name, do, box):
    for f in glob.glob(rec + '/*.rgb'): os.remove(f)
    open(rec + '/on', 'w').close(); do(); time.sleep(1.3); os.remove(rec + '/on')
    w, h = map(int, open(rec + '/size').read().split())
    all_ = [Image.frombytes('RGB', (w, h), open(f, 'rb').read()).crop([v // 2 for v in box]) for f in sorted(glob.glob(rec + '/*.rgb'))]
    pick = [all_[i * (len(all_) - 1) // 7] for i in range(8)] if len(all_) > 7 else all_
    if pick:
        a, b = pick[0].size; sheet = Image.new('RGB', (a * 4, b * 2))
        for i, p in enumerate(pick): sheet.paste(p, (i % 4 * a, i // 4 * b))
        sheet.save(f'{out}/{name}-way.png')
    return all_
# How much of the wallpaper's lines is seen in a box: the spread of its rows' light.
def lines(im, box):
    g = im.crop(box).convert('L').resize((box[2] - box[0], 1), Image.BOX); v = list(g.getdata()); return max(v) - min(v)

wall = Image.new('RGB', (1280, 800), (38, 92, 140)); d = ImageDraw.Draw(wall)
for x in range(0, 1280, 64): d.rectangle((x, 0, x + 25, 799), fill=(236, 170, 92))
for y in range(40, 800, 80): d.line((0, y, 1279, y), fill=(250, 246, 235), width=3)
wall.save(rt + '/wall.png')
# The shipped look, with that wallpaper.
conf = os.environ['XDG_CONFIG_HOME'] + '/MyShell/TelemetryService.conf'; os.makedirs(os.path.dirname(conf), exist_ok=True)
text = open(here + '/data/defaults/TelemetryService.conf').read(); keys = f'wallpaperPath={rt}/wall.png\ndarkWallpaperPath={rt}/wall.png\n'
open(conf, 'w').write(text.replace('[Desktop]\n', '[Desktop]\n' + keys) if '[Desktop]' in text else text + '\n[Desktop]\n' + keys)
msg('plugin', 'reload'); time.sleep(4); os.environ.get('DARK') and msg('plugin', 'dark', 'on'); time.sleep(2)

right = ('right',)
box, inside = (560, 260, 860, 460), (640, 392, 800, 397)  # round the menu; its lower edge, under the last row
filmed('1-builtin', lambda: click(600, 280, right), box); time.sleep(.4); msg('pointer', 1100, 700); time.sleep(.3)
plain = shot('1-builtin'); say('the built-in style: a plain ground', lines(plain, inside) < 4, lines(plain, inside))
msg('key', '0xff1b'); click(1100, 700); time.sleep(1)

pkg = f'{data}/stillwater/plugins/{mac}'; os.makedirs(os.path.dirname(pkg), exist_ok=True)
shutil.copytree(f'{here}/build/plugin-pkg/{mac}', pkg, dirs_exist_ok=True)
until('Mac-like is there', lambda: mac in msg('plugin', 'pkg', 'list')); msg('plugin', 'pkg', 'enable', mac); time.sleep(1.5)
ask('SET_BAR_STYLE ' + bar)
card = lambda: re.search(r'(?<!non-)modal at (-?\d+),(-?\d+) (\d+)x(\d+)', msg('plugin', 'overlay'))
until('its style is asked about', card); time.sleep(1.2)
x, y, w, h = map(int, card().groups()); click(x + w - 70, y + h - 45)
until('and on, with its glass', lambda: os.path.exists(copy) and 'glass' in json.load(open(copy))['menu']); time.sleep(3)

seen = filmed('2-glass', lambda: click(600, 280, right), box); time.sleep(.3); msg('pointer', 1100, 640); time.sleep(.3)
glass = shot('2-glass'); say('the desktop\'s menu is glass: the wallpaper\'s lines, soft', 6 < lines(glass, inside) < 90, lines(glass, inside))
say('it grew out of the pointer', len({f.tobytes() for f in seen}) >= 3, len(seen))  # none, on the way, there: software drawing makes few
msg('pointer', 640, 300); time.sleep(.6); shot('2-hover')
click(1100, 640); time.sleep(1); away = shot('2-after')
say('closed: nothing of it is left', not ImageChops.difference(away.crop(box), shot('2-again').crop(box)).getbbox() and lines(away, inside) > 90, lines(away, inside))

def centre(key):
    v = msg('plugin', 'skiabar', 'target', key).split(); v = list(map(int, v[:4])); return v[0] + v[2] // 2, v[1] + v[3] // 2
def control(n):
    # Its button (whichever status icon there is).
    k = next(k for k in ('status:audio', 'status:battery', 'status:network', 'clock') if re.match(r'\d+ \d+ [1-9]', msg('plugin', 'skiabar', 'target', k)))
    f = filmed(n, lambda: click(*centre(k)), (840, 0, 1280, 640)); time.sleep(.4); im = shot(n)
    m = re.search(r'(\d+)x(\d+) at (\d+),(\d+)|at (\d+),(\d+) (\d+)x(\d+)', msg('plugin', 'pkg', 'popout')); v = list(map(int, filter(None, m.groups()))) if m else None
    if m and m.group(1): v = [v[2], v[3], v[0], v[1]]
    msg('key', '0xff1b'); time.sleep(.8)
    return im, f, v
im, seen, v = control('3-popout'); say('Mac-like\'s own opens', bool(v))
low = (v[0] + 24, v[1] + v[3] - 7, v[0] + v[2] - 24, v[1] + v[3] - 4); g3 = lines(im, low)
say('and is glass', g3 > 6, g3)
rest = im.resize((640, 400), Image.BOX).crop((420, 0, 640, 320)); last = seen[-1]
diff = max(ImageStat.Stat(ImageChops.difference(last, rest)).mean); say('it ends as it stays: no jump', diff < 4, round(diff, 1))

os.makedirs(os.path.dirname(setting), exist_ok=True); open(setting, 'w').write('{"glass-menus": false}')
until('switched off: the style has none', lambda: 'glass' not in json.load(open(copy))['menu']); time.sleep(2.5)
filmed('4-off', lambda: click(600, 280, right), box); time.sleep(.3); msg('pointer', 1100, 640); time.sleep(.3)
off = shot('4-off'); say('the desktop\'s menu is plain, in its shape still', lines(off, inside) < 4, lines(off, inside)); click(1100, 640); time.sleep(.8)
im, seen, v = control('5-popout-off'); g5 = lines(im, low); print('spread of the lines: glass', g3, 'off', g5)
say('Mac-like\'s own has the theme\'s glass again', g5 < g3, g5)
os.remove(setting)
until('and back on', lambda: 'glass' in json.load(open(copy))['menu'])
P
echo finished; "$core" msg quit >/dev/null
