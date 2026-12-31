#!/usr/bin/env bash
# Sound follows its window (parts/spatial_part.*, tools/spatial), headless, on a PipeWire of the test's own (pipewire_rig.sh): what
# each speaker gets as the window is tiled, on another workspace, minimized (muffled, and with the engine's slider at 0 untouched), low; over a reload; with the program killed; on
# headphones, off and on, and without the ears' file; the switches off; a stranger saying HELLO spatial. Nothing of this machine's sound is touched.
#   [SPLIT=1] scripts/probe/spatial.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${MSC_BIN:-}" ]; then
    export STILLWATER_SPATIAL="$here/build/tools/spatial/stillwater-spatial"
    for b in "$STILLWATER_SPATIAL" "$here/build/probe/window_probe"; do [ -x "$b" ] || { echo "no $b (cmake --build build --target stillwater-spatial, scripts/probe/build.sh)" >&2; exit 1; }; done
    rig=$(mktemp -d /tmp/spatial-XXXX); export SPATIAL_RIG="$rig" STILLWATER_EARS="$rig/ears.sofa"
    ln -s /usr/share/libmysofa/default.sofa "$STILLWATER_EARS"
    . "$here/scripts/probe/pipewire_rig.sh"
    trap 'kill "${rig_pids[@]}" 2>/dev/null; wait 2>/dev/null; rm -rf "$rig"' EXIT
fi
. "$here/scripts/probe/in_session.sh" "spatial${SPLIT:+-split}" 85 true "$@"
WIN="$here/build/probe/window_probe" python3 -I - <<'P'
import ctypes, json, math, os, re, signal, socket, struct, subprocess as sp, threading, time
core, win, R = os.environ['MSC_BIN'], os.environ['WIN'], 48000
def check(what, good, saw): print(('PASS ' if good else 'FAIL ') + what + f' ({saw})', flush=True)
def msg(*a): return sp.run([core, 'msg', *a], capture_output=True, text=True).stdout.strip()
def st(): return msg('plugin', 'spatial')
def until(f, sec=6):
    end = time.time() + sec
    while time.time() < end:
        if v := f(): return v
        time.sleep(.1)
    return f()
def names(): return [o['info']['props'].get('node.name', '') for o in json.loads(sp.run(['pw-dump'], capture_output=True).stdout) if o['type'].endswith('Node')]
class Rec:
    def __init__(s, out):
        s.p = sp.Popen(['pw-record', '-P', '{ stream.capture.sink = true node.name = rec }', '--target', out, '--rate', '48000', '--channels', '2', '--format', 'f32', '--raw', '-'], stdout=sp.PIPE)
        s.b = bytearray(); threading.Thread(target=s.read, daemon=True).start()
    def read(s):
        while d := s.p.stdout.read1(65536): s.b += d
    def cut(s, frm): return struct.unpack(f'<{(len(s.b) - frm) // 8 * 2}f', bytes(s.b[frm:frm + (len(s.b) - frm) // 8 * 8]))
    def mark(s): return len(s.b) // 8 * 8
def tone(x, hz):
    n = len(x) or 1; a = sum(v * math.cos(2 * math.pi * hz * i / R) for i, v in enumerate(x)); b = sum(v * math.sin(2 * math.pi * hz * i / R) for i, v in enumerate(x))
    return 2 * math.hypot(a, b) / n / .25
def heard(r):  # left's part in each speaker, right's part in each
    v = r.cut(max(0, r.mark() - R // 5 * 8)); l, rt = v[::2], v[1::2]
    return [round(tone(l, 400), 2), round(tone(rt, 400), 2), round(tone(l, 1000), 2), round(tone(rt, 1000), 2)]
near = lambda a, b, e=.03: all(abs(x - y) < e for x, y in zip(a, b))
def hears(what, want, r=None, sec=4):
    h = until(lambda: (lambda h: h if near(h, want) else None)(heard(r or rec)), sec) or heard(r or rec)
    check(what, near(h, want), f'{h}, wanted {want}' if not near(h, want) else h)
def silent(v):
    most = run = 0
    for i in range(0, len(v) - 1, 2):
        run = run + 1 if abs(v[i]) + abs(v[i + 1]) < 1e-4 else 0; most = max(most, run)
    return most * 1000 / R
PLAY = '''
import ctypes, math, struct, sys
P = ctypes.CDLL("libpulse-simple.so.0"); P.pa_simple_new.restype = ctypes.c_void_p
s = P.pa_simple_new(None, b"tone", 1, None, b"Tone", bytes(struct.pack("=iIB", 3, 48000, 2)), None, None, None)
b = b"".join(struct.pack("<hh", int(8192 * math.sin(2 * math.pi * 400 * i / 48000)), int(8192 * math.sin(2 * math.pi * 1000 * i / 48000))) for i in range(4800))
while P.pa_simple_write(ctypes.c_void_p(s), b, ctypes.c_size_t(len(b)), None) == 0: pass
'''
def app(name, sound=True):  # a window, whose child process plays
    def child():
        if sound and os.fork() == 0:
            os.execvp('python3', ['python3', '-I', '-c', PLAY])
    return sp.Popen([win, '80'], env=dict(os.environ, PROBE_APP_ID=name, PROBE_TITLE=name), preexec_fn=child, stdout=sp.DEVNULL, start_new_session=True)
def wid(name):
    m = re.search(r'window=(\d+)', next((l for l in st().splitlines() if l.startswith('tone')), '')); return m and m[1]
def say(line):
    k = socket.socket(socket.AF_UNIX); k.connect(os.environ['XDG_RUNTIME_DIR'] + '/myshell-wm.sock'); k.sendall(line.encode() + b'\n'); time.sleep(.1); return k
plain = [1, 0, 0, 1]
def sets(**k):  # the engine's own settings, as its page writes them
    f = os.environ['XDG_CONFIG_HOME'] + '/stillwater/plugins/dev.stillwater.spatial.json'; os.makedirs(os.path.dirname(f), exist_ok=True); open(f + '.new', 'w').write(json.dumps(k)); os.rename(f + '.new', f); time.sleep(.6)
rec, phones = Rec('test-out'), Rec('test-phones')
time.sleep(3)
a = app('org.probe.tone'); until(lambda: 'tone' in st(), 10); time.sleep(.5)
s = until(lambda: ' placed' in st() and st(), 8) or st(); check('as shipped: on speakers, not on headphones', 'speakers=on headphones=off' in s, s.splitlines()[0])
check('the stream is its window\'s, though a child process plays it', ' placed' in s and 'a parent process' in s, s.replace('\n', ' | '))
check('our engine does it', until(lambda: 'engine=dev.stillwater.spatial ' in st()), s.splitlines()[0]); hears('a window filling the screen: exactly as the app made it', plain)
dump = msg('plugin', 'uiservice', 'dump'); check('our own sink and stream are not among the sounds listed', 'ollows its window' not in dump and 'stillwater-spatial' not in dump, len(dump))
b = app('org.probe.quiet', False); time.sleep(1.5)
hears('another window beside it: the left half', [.67, 0, .33, .33]); left = heard(rec)
w = wid('tone')
msg('plugin', 'fixed', 'show', '5'); until(lambda: ' away 0' not in st()); time.sleep(.6); s = st(); h = heard(rec); check('from another workspace: quieter', sum(h) < sum(left) * .8 and sum(h) > .2, f'{h} | {s.splitlines()[1]}')
k = say(f'FOCUS_WINDOW {w}'); time.sleep(1.2); hears('back: as before', left)
k = say(f'MINIMIZE_WINDOW {w}'); until(lambda: 'minimized' in st()); time.sleep(.7); h = heard(rec); check('minimized: in the middle, quieter and duller', h[0] < .8 and h[3] < h[0] and h[1] + h[2] < .03, h)
sets(minimized=0); hears('its slider at 0: as the app made it', plain); sets(); check('and not let go', any('.out' in n for n in names()), st().splitlines()[1])
k = say(f'RESTORE_WINDOW {w}'); time.sleep(1); hears('restored: at its side again', left)
pid = lambda: sp.run(['pgrep', '-x', '-s', '0', 'stw-spatial'], capture_output=True, text=True).stdout.split() or [p for p in os.listdir('/proc') if p.isdigit() and mine(p)]
def mine(p):
    try: return open(f'/proc/{p}/comm').read().strip() == 'stw-spatial' and f"XDG_RUNTIME_DIR={os.environ['XDG_RUNTIME_DIR']}\0".encode() in open(f'/proc/{p}/environ', 'rb').read()
    except OSError: return False
was, m = pid(), rec.mark(); msg('plugin', 'reload'); time.sleep(3.5)
check('a reload is not heard', silent(rec.cut(m)) < 5 and pid() == was, f'{silent(rec.cut(m)):.0f} ms silent, program {was} {pid()}'); hears('and it is where it was', left)
stranger = say('HELLO spatial 1'); stranger.settimeout(1); b.terminate(); time.sleep(1.2); got = b''
try: got = stranger.recv(65536)
except OSError: pass
check('a stranger is told nothing', b'EVENT:SPATIAL ' not in got, f'{len(got)} bytes'); hears('the other window closed: the whole screen again', plain)
b = app('org.probe.quiet', False); time.sleep(1.5); hears('and beside it again', left)
os.kill(int(pid()[0]), signal.SIGKILL); time.sleep(.6); hears('the program killed: the app plays on', plain, sec=1); hears('and it is taken up again', left, sec=6)
sp.run(['pw-metadata', '0', 'default.configured.audio.sink', '{ "name": "test-phones" }', 'Spa:String:JSON'], stdout=sp.DEVNULL); time.sleep(2)
s = st(); hears('headphones: as the app made it', plain, phones); check('and nothing of ours', s.startswith('off output=headphones') and not any('stillwater-spatial' in n for n in names()), s.splitlines()[0])
msg('plugin', 'spatial', 'headphones', 'on'); sets(room=0); until(lambda: ' placed' in st(), 6); time.sleep(1.5); was = pid()
def lead(l, r, hz):  # us by which the left ear hears it first
    p = [math.atan2(sum(v * math.cos(2 * math.pi * hz * i / R) for i, v in enumerate(x)), sum(v * math.sin(2 * math.pi * hz * i / R) for i, v in enumerate(x))) for x in (l, r)]
    return round(math.remainder(p[0] - p[1], 2 * math.pi) / (2 * math.pi * hz) * 1e6)
def ear(): v = phones.cut(max(0, phones.mark() - R // 4 * 8)); return [lead(v[::2], v[1::2], 400), lead(v[::2], v[1::2], 1000)]
d = ear(); check('switched on for headphones: left of ahead, each side in both ears', d[0] > 100 and abs(d[1]) < 40 and min(heard(phones)) > .2, f'{d} us first in the left ear')
sets(room=0, minimized=0); k = say(f'MINIMIZE_WINDOW {w}'); hears('minimized, that at 0: as the app made it', plain, phones); k = say(f'RESTORE_WINDOW {w}'); e = until(lambda: (lambda v: v if near(v, d, 15) else None)(ear()), 5) or ear(); check('restored: left again', near(e, d, 15), f'{e} us')
sp.run(['pw-metadata', '0', 'default.configured.audio.sink', '{ "name": "test-out" }', 'Spa:String:JSON'], stdout=sp.DEVNULL); hears('to speakers: panned, by the same program', left, sec=6); check('(the same)', pid() == was, was)
sp.run(['pw-metadata', '0', 'default.configured.audio.sink', '{ "name": "test-phones" }', 'Spa:String:JSON'], stdout=sp.DEVNULL); time.sleep(2); e = ear(); check('and to headphones again', near(e, d, 15), f'{e} us')
msg('plugin', 'spatial', 'headphones', 'off'); time.sleep(1.5); os.unlink(os.environ['STILLWATER_EARS']); msg('plugin', 'spatial', 'headphones', 'on'); s = until(lambda: 'not a SOFA' in st() and 'program=no' in st() and st(), 6) or st()
check('no ears to go by: said, and nothing is placed', 'not a SOFA' in s and 'program=no' in s, s.splitlines()[0]); hears('the app plays on as it is', plain, phones)
sp.run(['pw-metadata', '0', 'default.configured.audio.sink', '{ "name": "test-out" }', 'Spa:String:JSON'], stdout=sp.DEVNULL); hears('speakers again: at its side', left, sec=6)
msg('plugin', 'spatial', 'off'); time.sleep(1.2); hears('off: as the app made it', plain)
check('and the program is gone', not pid() and not any('stillwater-spatial' in n for n in names()) and 'program=no' in st(), st().splitlines()[0])
conf, own = os.environ['XDG_CONFIG_HOME'] + '/MyShell/TelemetryService.conf', os.environ['XDG_CONFIG_HOME'] + '/stillwater/plugins/dev.stillwater.spatial.json'
os.unlink(own); t = open(conf).read(); open(conf, 'w').write(t.replace('[Spatial]\n', '[Spatial]\nstrength=40\nroom=20\n')); msg('plugin', 'reload')
check('what was set before the engine was a plugin is its own now', until(lambda: os.path.exists(own) and json.load(open(own)) == {'strength': 40, 'room': 20}), os.path.exists(own) and open(own).read())
for r in (rec, phones): r.p.kill()
for p in (a, b): os.killpg(p.pid, signal.SIGKILL)
P
echo finished
