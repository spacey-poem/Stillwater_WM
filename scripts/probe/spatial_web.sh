#!/usr/bin/env bash
# Sound follows its window, with a real Chrome: three web apps in its one process, two of them playing, which stream is whose
# (parts/sound_places.*: its media player tells), over a change of track, a window closed, a reload; and the overview: zoomed out, a
# window's stereo is as wide as its picture. On a PipeWire of the test's own.
#   [SPLIT=1] scripts/probe/spatial_web.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    command -v google-chrome >/dev/null || { echo "SKIP no chrome"; exit; }
    export STILLWATER_SPATIAL="$here/build/tools/spatial/stillwater-spatial"
    [ -x "$STILLWATER_SPATIAL" ] || { echo "no $STILLWATER_SPATIAL (cmake --build build --target stillwater-spatial)" >&2; exit 1; }
    rig=$(mktemp -d /tmp/spatial-XXXX)
    . "$here/scripts/probe/pipewire_rig.sh"
    trap 'kill "${rig_pids[@]}" 2>/dev/null; wait 2>/dev/null; rm -rf "$rig"' EXIT
fi
. "$here/scripts/probe/in_session.sh" "spatial-web${SPLIT:+-split}" 60 true "$@"
python3 -I - <<'P'
import json, math, os, re, struct, subprocess as sp, threading, time, wave
core, R, home = os.environ['MSC_BIN'], 48000, os.environ['HOME']
def check(what, good, saw): print(('PASS ' if good else 'FAIL ') + what + f' ({saw})', flush=True)
def msg(*a): return sp.run([core, 'msg', *a], capture_output=True, text=True).stdout.strip()
def until(f, sec=8):
    end = time.time() + sec
    while time.time() < end:
        if v := f(): return v
        time.sleep(.1)
    return f()
tones = {'one': (400, 1000), 'two': (650, 1550)}
for n, (l, r) in tones.items():
    w = wave.open(f'{home}/{n}.wav', 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(R)
    w.writeframes(b''.join(struct.pack('<hh', int(8192 * math.sin(2 * math.pi * l * i / R)), int(8192 * math.sin(2 * math.pi * r * i / R))) for i in range(R * 12))); w.close()  # (under 5 s Chrome gives it no player)
def page(n, title, sound=True):
    open(f'{home}/{n}.html', 'w').write(f'<title>{title} - {n}</title><h1>{n}</h1>' + (f'''<audio id=a src={n}.wav loop></audio><script>
let t="{title}"; const say=()=>{{document.title=t+" - {n}";navigator.mediaSession.metadata=new MediaMetadata({{title:t,artist:"Someone"}})}};
say();a.play();setInterval(()=>{{const x=new XMLHttpRequest();x.open("GET","{n}.track");x.onload=()=>{{const v=x.responseText.trim();if(v&&v!=t){{t=v;say()}}}};x.send()}},500)</script>''' if sound else ''))
    open(f'{home}/{n}.track', 'w').write(title)
    sp.Popen(['google-chrome', f'--user-data-dir={home}/chrome', '--no-first-run', '--no-default-browser-check', '--ozone-platform=wayland', '--autoplay-policy=no-user-gesture-required',
              '--allow-file-access-from-files', '--password-store=basic', f'--app=file://{home}/{n}.html'], stdout=sp.DEVNULL, stderr=sp.DEVNULL)
def windows():
    j = json.loads(msg('plugin', 'windows')); return {w['title'].rsplit(' - ', 1)[-1]: w for s in j['workspaces'] for w in s['windows']} | {w['title'].rsplit(' - ', 1)[-1]: w for w in j['minimized']}
def streams():  # node -> (window, why, left, right, away)
    out = {}
    for l in msg('plugin', 'spatial').splitlines()[1:]:
        m = re.search(r'node=(\d+).* window=(\d+) \((.*?)\)(?: at (\S+) (\S+) up \S+ \S+ away (\S+))?', l.replace(' (a parent process))', ' [a parent process])'))
        out[int(m[1])] = (int(m[2]), m[3], *(float(v) if v else None for v in m.groups()[3:]))
    return out
buf = bytearray()
rec = sp.Popen(['pw-record', '-P', '{ stream.capture.sink = true node.name = rec }', '--target', 'test-out', '--rate', '48000', '--channels', '2', '--format', 'f32', '--raw', '-'], stdout=sp.PIPE)
def read():
    while d := rec.stdout.read1(65536): buf.extend(d)
threading.Thread(target=read, daemon=True).start()
def heard(n):  # the page's left in each speaker, its right in each
    e = len(buf) // 8 * 8; v = struct.unpack(f'<{R // 5 * 2}f', bytes(buf[e - R // 5 * 8:e]))
    def tone(x, hz): return 2 * math.hypot(sum(s * math.cos(2 * math.pi * hz * i / R) for i, s in enumerate(x)), sum(s * math.sin(2 * math.pi * hz * i / R) for i, s in enumerate(x))) / len(x) / .25
    return [round(tone(v[c::2], hz), 2) for hz in tones[n] for c in (0, 1)]
def want(l, r, away=0):  # tools/spatial/pan.hpp's law: linear from side to side
    l, r = (max(-1, min(1, v if abs(v) < .98 else math.copysign(1, v))) for v in (l, r))
    g = 10 ** (-6 * away / 20) ; return [g * (1 - l) / 2 * k(l, r), g * (1 + l) / 2 * k(l, r), g * (1 - r) / 2 * k(l, r), g * (1 + r) / 2 * k(l, r)]
def k(l, r): return 1 / max(1, (1 - l) / 2 + (1 - r) / 2, (1 + l) / 2 + (1 + r) / 2)
def hears(what, n, of):
    p = streams().get(of); h = until(lambda: (lambda h: h if p and p[2] is not None and all(abs(a - b) < .05 for a, b in zip(h, want(*p[2:5]))) else None)(heard(n)), 3)
    check(what, h, f'{h or heard(n)}, at {p and p[2:]}')
def whose(n, node, why): 
    w = windows().get(n, {}).get('id'); s = until(lambda: (lambda x: x if x and x[0] == w else None)(streams().get(node))) ; check(why, s and w, f'window {w}, {s or streams()}'); return s
msg('plugin', 'spatial', 'on')
page('mail', 'Inbox', False); until(lambda: 'mail' in windows(), 15)
page('one', 'Night Ferry'); until(streams); one = next(iter(streams()), 0)
s = whose('one', one, 'two web apps, one plays: its window\'s'); check('by what Chrome\'s player says', s and 'player' in s[1], s and s[1])
hears('and heard at its place', 'one', one)
page('two', 'Harbour Lights'); until(lambda: len(streams()) == 2); two = next((n for n in streams() if n != one), 0)
whose('two', two, 'another plays too: that one\'s window\'s'); whose('one', one, 'and the first keeps its own')
time.sleep(1); hears('both at once: the first at its place', 'one', one); hears('the second at its own', 'two', two)
a, b = streams().get(one), streams().get(two); check('two different places', a and b and a[2:4] != b[2:4], f'{a} {b}')
open(f'{home}/two.track', 'w').write('Slack Water'); until(lambda: 'Slack' in msg('plugin', 'windows'), 4); time.sleep(1.2)
whose('two', two, 'the next track, another title: still its window\'s'); whose('one', one, 'and so is the other')
# The overview, from what each had at 1:1
one_was, two_was = streams()[one], streams()[two]; msg('plugin', 'overview', 'toggle'); time.sleep(1.5)
z = streams()[two]; check('zoomed out: the window in front, that had the whole screen, has its picture\'s part', two_was[2] < -.98 and two_was[3] > .98 and -.95 < z[2] < 0 < z[3] < .95, f'{two_was[2:]} -> {z[2:]}'); hears('and is heard so', 'two', two)
z = streams()[one]; check('and the one on the next workspace: as narrow as its picture, and louder for being in view', 0 < z[3] - z[2] < (one_was[3] - one_was[2]) * .95 and z[4] < one_was[4], f'{one_was[2:]} -> {z[2:]}'); hears('and heard so', 'one', one)
msg('plugin', 'overview', 'toggle'); check('and wide again after', until(lambda: streams()[one] == one_was, 4), streams()[one])
msg('plugin', 'reload'); time.sleep(3.5); whose('one', one, 'after a reload: the same'); whose('two', two, 'both')
import socket
c = socket.socket(socket.AF_UNIX); c.connect(os.environ['XDG_RUNTIME_DIR'] + '/myshell-wm.sock'); c.sendall(f"CLOSE_WINDOW {windows()['one']['id']}\n".encode())
until(lambda: one not in streams(), 6); check('its window closed: its stream is gone, the other stays', one not in streams() and streams().get(two, (0,))[0] == windows()['two']['id'], streams())
rec.kill()
P
echo finished
