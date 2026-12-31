#!/usr/bin/env bash
# Settings > Sound > Sound follows windows, and the media card's toggle, headless with a real Chrome playing on a PipeWire of the test's
# own: a switch for speakers and one for headphones, the engine's own page (its sliders), another engine, and the app's switch pressed through the accessibility bus, each checked in the file and in what the
# speakers' program is told; the card's toggle by the pointer; Settings following it. Pictures in /tmp/msc-settings-spatial/.
#   [DARK=1] scripts/probe/settings_spatial.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    command -v google-chrome >/dev/null || { echo "SKIP no chrome"; exit; }
    export STILLWATER_SPATIAL="$here/build/tools/spatial/stillwater-spatial"
    export MYSHELL_CORE_HEADLESS=1920x1080
    rig=$(mktemp -d /tmp/spatial-XXXX)
    starter="$here/sdk/examples/spatial-starter/out/org.example.spatial-starter"
    [ -d "$starter" ] || { echo "no $starter (its build.sh)" >&2; exit 1; }
    . "$here/scripts/probe/pipewire_rig.sh"
    trap 'kill "${rig_pids[@]}" 2>/dev/null; wait 2>/dev/null; rm -rf "$rig"' EXIT
fi
. "$here/scripts/probe/in_session.sh" "settings-spatial${SPLIT:+-split}" 80 true "$@"
trap 'kill $(jobs -p) 2>/dev/null' EXIT
export PYTHONDONTWRITEBYTECODE=1
data="${XDG_DATA_HOME:-$HOME/.local/share}/stillwater/plugins"; mkdir -p "$data"; cp -r "$here/sdk/examples/spatial-starter/out/org.example.spatial-starter" "$data/"  # a third party's
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
sleep 0.3
PYTHONPATH="$here/scripts/probe" SETTINGS="$here/build/tools/settings/stillwater-settings" python3 - <<'P'
import json, math, os, re, struct, subprocess as sp, time, wave
from a11y import *
core, home, run = os.environ['MSC_BIN'], os.environ['HOME'], os.environ['XDG_RUNTIME_DIR']
conf = os.environ['XDG_CONFIG_HOME'] + '/MyShell/TelemetryService.conf'
def msg(*a): return sp.run([core, 'msg', *a], capture_output=True, text=True).stdout.strip()
def shot(n): time.sleep(.5); sp.run(['grim', f'{run}/{n}.png'], stderr=sp.DEVNULL)
def file(): 
    m = re.search(r'\[Spatial\]\n((?:[^\[].*\n?)*)', open(conf).read()); return dict(l.split('=', 1) for l in m[1].splitlines() if '=' in l) if m else {}
st = lambda: msg('plugin', 'spatial')
w = wave.open(home + '/t.wav', 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
w.writeframes(b''.join(struct.pack('<hh', *[int(4000 * math.sin(6.2832 * f * i / 48000)) for f in (400, 1000)]) for i in range(48000 * 12))); w.close()
open(home + '/p.html', 'w').write('<title>Night Ferry - Tide</title><audio id=a src=t.wav loop></audio><script>navigator.mediaSession.metadata=new MediaMetadata({title:"Night Ferry",artist:"Mira Vale"});a.play()</script>')
sp.Popen(['google-chrome', f'--user-data-dir={home}/chrome', '--no-first-run', '--no-default-browser-check', '--ozone-platform=wayland', '--autoplay-policy=no-user-gesture-required', '--password-store=basic',
          f'--app=file://{home}/p.html'], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
time.sleep(4)
sp.Popen([os.environ['SETTINGS'], '--page', 'sound/sound_windows'], stdout=open(run + '/settings.log', 'w'), stderr=sp.STDOUT)
a = app('Settings'); get = lambda i: find(a, id=i)
do = lambda i: Atspi.Action.do_action(get(i), 0)
ENG = os.environ['XDG_CONFIG_HOME'] + '/stillwater/plugins/dev.stillwater.spatial.json'
def eng():
    try: return json.load(open(ENG))
    except (OSError, ValueError): return {}
def knob(k): return next((n for n, _ in walk(a) if rid(n).split('|')[-1] == k and Atspi.Accessible.get_value_iface(n)), None)
turn = lambda k, v: Atspi.Value.set_current_value(knob(k), v / (20 if k == 'away' else 100))  # (a drawn slider is 0..1)
SP, HP = 'sound/spatial/speakers', 'sound/spatial/headphones'
until('the section is there: speakers on, headphones off as shipped', lambda: get(SP) and on(get(SP), S.CHECKED) and get(HP) and not on(get(HP), S.CHECKED) and get('sound/spatial/engine/inuse'))
until('the engine\'s own page is under it', lambda: knob('strength') and knob('minimized'))
shot('1-shipped'); open(run + '/tree.txt', 'w').write(dump(a))
until('and the app is placed beside Settings', lambda: 'placed' in st() and (' at -1 0' in st() or ' at -1 -0' in st()))
apps = lambda: [rid(n) for n, _ in walk(a) if rid(n).startswith('sound/spatial/app/')]
until('the app that plays is listed, following', lambda: len(apps()) == 1 and on(get(apps()[0]), S.CHECKED))
sw = apps()[0]; key = sw[len('sound/spatial/app/'):]
shot('2-on')
turn('strength', 50); until('strength 50: the engine\'s own setting', lambda: eng().get('strength') == 50)
turn('away', 12); until('quieter out of sight: 12 dB', lambda: eng().get('away') == 12)
turn('height', 30); turn('minimized', 0); until('up and down, and minimized windows left as they are', lambda: eng().get('height') == 30 and eng().get('minimized') == 0); shot('2b-knobs')
turn('strength', 100)
until('ours is in use', lambda: 'engine=dev.stillwater.spatial ' in st())
do('sound/spatial/engine/use/org.example.spatial-starter'); time.sleep(1); shot('2c-asked')
until('another engine: what it hears is asked about first', lambda: get('pkg/consent/ok/org.example.spatial-starter') and 'org.example' not in st())
yes = next((n for n, _ in walk(a) if rid(n).startswith('pkg/consent/ok/')), None); open(run + '/consent.txt', 'w').write(dump(a))
if yes: Atspi.Action.do_action(yes, 0)
until('allowed: it is in use', lambda: 'engine=org.example.spatial-starter' in st(), 8)
sp.Popen([os.environ['SETTINGS'], '--page', 'sound/sound_windows']); time.sleep(1.5); a = app('Settings')
until('its settings are drawn for it', lambda: any('tilt' in rid(n) for n, _ in walk(a))); shot('2d-other')
do('sound/spatial/engine/use/dev.stillwater.spatial'); until('and ours again', lambda: file().get('engine') == 'dev.stillwater.spatial' and 'engine=dev.stillwater.spatial ' in st() and knob('strength'))
do(sw)
until('the app left out: in the file, let go', lambda: key in file().get('leftOut', '') and 'taken out' in st() and ' at ' not in st())
until('and its switch is off', lambda: not on(get(sw), S.CHECKED))
shot('3-out')
# The media card
def target(k): return [int(v) for v in msg('plugin', 'skiabar', 'target', k).split()[:4]]
def at(x, y, press=False):
    msg('pointer', str(int(x)), str(int(y))); time.sleep(.25)
    if press: msg('pointer', str(int(x)), str(int(y)), 'press'); time.sleep(.08); msg('pointer', str(int(x)), str(int(y)), 'release'); time.sleep(.3)
try: x, y, w_, h = target('media'); at(x + w_ / 2, y + h / 2, True)
except ValueError: print('FAIL the bar shows what plays', msg('plugin', 'skiabar', 'target', 'media'))
time.sleep(1)
try:
    x, y, w_, h = target('card:media'); fx, fy = x + w_ - 14 - 12 - 32 + 6 - 32 + 16, y + 60 + 24  # the toggle, left of "open"
    at(fx, fy); shot('4-card-out')
    at(fx, fy, True); until('the card\'s toggle: the app follows again', lambda: key not in file().get('leftOut', '') and 'placed' in st() and ' at -1' in st())
    until('Settings shows it', lambda: on(get(sw), S.CHECKED)); shot('5-card-on')
    at(fx, fy, True); until('pressed again: left out', lambda: key in file().get('leftOut', '') and 'taken out' in st()); until('Settings too', lambda: not on(get(sw), S.CHECKED))
    at(fx, fy, True); time.sleep(.5)
    sp.run(['pw-metadata', '0', 'default.configured.audio.sink', '{ "name": "test-phones" }', 'Spa:String:JSON'], stdout=sp.DEVNULL); time.sleep(1.5)
    was = file(); at(fx, fy, True); time.sleep(.4); print(('PASS' if file() == was else 'FAIL') + ' headphones, off there: the card has no toggle'); shot('6-card-phones')
    msg('pointer', '960', '20')
except ValueError: print('FAIL the card is up', msg('plugin', 'skiabar', 'target', 'card:media'))
do(HP); until('headphones on: in the file, the app placed', lambda: file().get('headphones') == 'true' and 'placed' in st())
shot('7-phones')
turn('room', 20); until('the room: 20', lambda: eng().get('room') == 20)
do(HP); until('off again: let go', lambda: file().get('headphones') == 'false' and 'program=no' in st())
do(SP); until('speakers off too: no engines, no sliders', lambda: file().get('speakers') == 'false' and not get('sound/spatial/engine/inuse') and not knob('strength')); shot('8-off')
P
echo finished
