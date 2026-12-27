#!/bin/bash
# stillwater-spatial by itself, on a PipeWire of the test's own (pipewire_rig.sh): what each speaker gets, moved, let go,
# killed, a stream sent elsewhere by hand. No session, nothing of this machine's sound.  [BIN=PROGRAM]
here="$(cd "$(dirname "$0")/../.." && pwd)"
rig=$(mktemp -d /tmp/spatial-XXXX)
. "$here/scripts/probe/pipewire_rig.sh"
BIN="${BIN:-$(ls -t "$here"/build/spatial/stillwater-spatial "$here"/build/tools/spatial/stillwater-spatial 2>/dev/null | head -1)}" RIG="$rig" timeout 80 python3 -I - <<'P'
import json, math, os, signal, struct, subprocess as sp, time, wave, threading
rig, exe = os.environ['RIG'], os.environ['BIN']
ok = True
def check(what, good, saw):
    global ok; ok &= bool(good); print(('PASS ' if good else 'FAIL ') + what + f' ({saw})', flush=True)
R = 48000
w = wave.open(rig + '/lr.wav', 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(R)  # 400 Hz left, 1000 Hz right
w.writeframes(b''.join(struct.pack('<hh', int(8000 * math.sin(2 * math.pi * 400 * i / R)), int(8000 * math.sin(2 * math.pi * 1000 * i / R))) for i in range(R * 70))); w.close()
def nodes(): return [(o['id'], o['info']['props']) for o in json.loads(sp.run(['pw-dump'], capture_output=True).stdout) if o['type'].endswith('Node')]
def node(name): return next((i for i, p in nodes() if p.get('node.name') == name), None)
class Rec:  # what an output plays, as it comes
    def __init__(s, out):
        s.p = sp.Popen(['pw-record', '-P', '{ stream.capture.sink = true node.name = rec }', '--target', out, '--rate', '48000', '--channels', '2', '--format', 'f32', '--raw', '-'], stdout=sp.PIPE)
        s.b = bytearray(); threading.Thread(target=s.read, daemon=True).start()
    def read(s):
        while d := s.p.stdout.read1(65536): s.b += d
    def last(s, sec): 
        n = int(sec * R) * 8; b = bytes(s.b[len(s.b) // 8 * 8 - n:len(s.b) // 8 * 8]); v = struct.unpack(f'<{len(b)//4}f', b); return v[::2], v[1::2]
def tone(x, hz):
    n = len(x); a = sum(v * math.cos(2 * math.pi * hz * i / R) for i, v in enumerate(x)); b = sum(v * math.sin(2 * math.pi * hz * i / R) for i, v in enumerate(x))
    return 2 * math.hypot(a, b) / n / (8000 / 32768)
def heard(r):  # left's part in each speaker, right's part in each
    l, rt = r.last(0.2); return [round(tone(l, 400), 2), round(tone(rt, 400), 2), round(tone(l, 1000), 2), round(tone(rt, 1000), 2)]
near = lambda a, b, e=.02: all(abs(x - y) < e for x, y in zip(a, b))
rec, other = Rec('test-out'), Rec('test-other')
play = sp.Popen(['pw-play', '-P', '{ node.name = app }', rig + '/lr.wav']); time.sleep(1.2)
app = node('app')
class Prog:
    def __init__(s): s.p = sp.Popen([exe, '--stdin'], stdin=sp.PIPE, stdout=sp.PIPE, text=True); s.said = []; threading.Thread(target=lambda: [s.said.append(l.strip()) for l in s.p.stdout], daemon=True).start(); time.sleep(.5)
    def tell(s, l): s.p.stdin.write(l + '\n'); s.p.stdin.flush()
h = heard(rec); check('an app as it is', near(h, [1, 0, 0, 1]), h)
g = Prog()
mark = len(rec.b); g.tell(f'EVENT:SPATIAL {app} -1 1 0'); time.sleep(1)
h = heard(rec); check('placed over the whole screen: the same', near(h, [1, 0, 0, 1]), h)
check('and through our sink', any(p.get('node.name', '').endswith('.out') for _, p in nodes()) and f'SPATIAL_STATE {app} placed' in g.said, g.said)
def gap(buf):
    v = struct.unpack(f'<{len(buf)//4}f', buf); most = run = 0
    for i in range(0, len(v) - 1, 2):
        run = run + 1 if abs(v[i]) + abs(v[i + 1]) < 1e-4 else 0; most = max(most, run)
    return most * 1000 / R
ms = gap(bytes(rec.b[mark // 8 * 8:len(rec.b) // 8 * 8])); check('taking a stream over is short', ms < 90, f'{ms:.0f} ms silent')
g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(.6)
h = heard(rec); check('the left half: right comes from between', near(h, [.67, 0, .33, .33]), h)
g.tell(f'EVENT:SPATIAL {app} 0 1 0'); time.sleep(.6)
h = heard(rec); check('the right half', near(h, [.33, .33, 0, .67]), h)
g.tell(f'EVENT:SPATIAL {app} 1 1 6'); time.sleep(.6)
h = heard(rec); check('off to the right: all there, half as loud', near(h, [0, .25, 0, .25]), h)
mark = len(rec.b)
for i in range(60): x = math.sin(i / 6) * .5; g.tell(f'EVENT:SPATIAL {app} {x-.5:.3f} {x+.5:.3f} 0'); time.sleep(.016)
time.sleep(.2); b = bytes(rec.b[mark // 8 * 8:len(rec.b) // 8 * 8]); v = struct.unpack(f'<{len(b)//4}f', b)
jump = max(abs(v[i] - 2 * v[i + 2] + v[i + 4]) for i in range(0, len(v) - 5)); still = (8000 / 32768) * (2 * math.pi * 1000 / R) ** 2 * 1.4
check('moving makes no clicks', jump < still, f'{jump:.4f}, a tone alone up to {still:.4f}')
mark = len(rec.b); g.tell(f'EVENT:SPATIAL_FREE {app}'); time.sleep(1.4)
h = heard(rec); check('let go: as the app made it', near(h, [1, 0, 0, 1]) and f'SPATIAL_STATE {app} free' in g.said and not any('stillwater' in p.get('node.name', '') for _, p in nodes()), h)
print('     letting go:', f"{gap(bytes(rec.b[mark // 8 * 8:len(rec.b) // 8 * 8])):.0f} ms silent")
g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(.9)
g.p.send_signal(signal.SIGKILL); mark = len(rec.b); time.sleep(1.2)
h = heard(rec); check('killed: the app plays on, on the usual output', near(h, [1, 0, 0, 1]), f"{h}, {gap(bytes(rec.b[mark // 8 * 8:len(rec.b) // 8 * 8])):.0f} ms silent")
g = Prog(); g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(1)
h = heard(rec); check('a new one takes it up', near(h, [.67, 0, .33, .33]), h)
sp.run(['pw-metadata', str(app), 'target.object', 'test-other', 'Spa:String'], stdout=sp.DEVNULL); time.sleep(1.3)
h, o = heard(rec), heard(other); check('sent to another output by hand: left to it', near(h, [0] * 4) and near(o, [1, 0, 0, 1]) and f'SPATIAL_STATE {app} taken' in g.said, f'{h} {o}')
g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(.5); o = heard(other); check('and not taken again', near(o, [1, 0, 0, 1]) and g.said.count(f'SPATIAL_STATE {app} taken') == 2, g.said[-1])
sp.run(['pw-metadata', '-d', str(app), 'target.object'], stdout=sp.DEVNULL); time.sleep(.6)
g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(1)
sp.run(['pw-metadata', '0', 'default.configured.audio.sink', '{ "name": "test-other" }', 'Spa:String:JSON'], stdout=sp.DEVNULL); time.sleep(1.2)
o = heard(other); check('another output chosen: it goes along, still placed', near(o, [.67, 0, .33, .33]), o)
# Headphones: by the ears' filters.
def lead(l, r, hz):  # us by which the left ear hears it first
    p = [math.atan2(sum(v * math.cos(2 * math.pi * hz * i / R) for i, v in enumerate(x)), sum(v * math.sin(2 * math.pi * hz * i / R) for i, v in enumerate(x))) for x in (l, r)]
    return round(math.remainder(p[0] - p[1], 2 * math.pi) / (2 * math.pi * hz) * 1e6)
def two(): v = other.last(.3); return [lead(*v, 400), lead(*v, 1000)]  # its left's, its right's
def jumps(since, until): v = struct.unpack(f'<{(until - since) // 4}f', bytes(other.b[since:until])); return max(abs(v[i] - 2 * v[i + 2] + v[i + 4]) for i in range(0, len(v) - 5))
mark = lambda: len(other.b) // 8 * 8
m = mark(); g.tell('EVENT:SPATIAL_MODE headphones 0'); g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(2)
d = two(); check('headphones: the left half is heard left, both sides in both ears', 'SPATIAL_PHONES ok' in g.said and d[0] > 100 and abs(d[1]) < 40 and min(heard(other)) > .2, f'{d} us first in the left ear')
check('from speakers to headphones without a click', (j := jumps(m, mark())) < still * 1.6 and gap(bytes(other.b[m:mark()])) < 5, f'{j:.4f}, a tone alone up to {still:.4f}')
g.tell(f'EVENT:SPATIAL {app} 0 1 0'); time.sleep(.6); e = two(); check('the right half: to the right of that', abs(e[0]) < 40 and e[1] < -100, f'{e} us')
g.tell(f'EVENT:SPATIAL_PLAIN {app} 0'); time.sleep(.6); o = heard(other); check('as it is: to the bit as the app made it', near(o, [1, 0, 0, 1]), o)
m = mark(); g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(.4); g.tell('EVENT:SPATIAL_MODE speakers 0'); time.sleep(.6); o = heard(other)
check('speakers again: panned', near(o, [.67, 0, .33, .33]) and jumps(m, mark()) < still * 1.6, o)
cpu = lambda: sum(int(x) for x in open(f'/proc/{g.p.pid}/stat').read().rsplit(')', 1)[1].split()[11:13])
g.tell('EVENT:SPATIAL_MODE headphones 60'); g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(1); a0, t0 = cpu(), time.time()
while time.time() - t0 < 4: x = math.sin(time.time()) * .5; g.tell(f'EVENT:SPATIAL {app} {x-.5:.3f} {x+.5:.3f} 0'); time.sleep(.033)
use = (cpu() - a0) / os.sysconf('SC_CLK_TCK') / (time.time() - t0) * 100; check('a moving window on headphones is cheap', use < 5, f'{use:.1f}% of a core')
g.tell('EVENT:SPATIAL_MODE speakers 60'); g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(.6)
g.p.send_signal(signal.SIGTERM); time.sleep(.8)
o = heard(other); check('told to end: let go first', g.p.poll() == 0 and near(o, [1, 0, 0, 1]), f'exit {g.p.poll()} {o}')
g = Prog(); g.tell(f'EVENT:SPATIAL {app} -1 0 0'); time.sleep(.7); play.kill(); play.wait(); time.sleep(.6)
check('the app gone: so is its sink', f'SPATIAL_STATE {app} gone' in g.said and not any('stillwater' in p.get('node.name', '') for _, p in nodes()), g.said)
st = open(rig + '/state/wireplumber/stream-properties').read() if os.path.exists(rig + '/state/wireplumber/stream-properties') else ''
check('nothing of ours is remembered', 'stillwater' not in st, f'{len(st)} bytes kept')
os.environ['STILLWATER_EARS'] = '/nonexistent.sofa'; x = Prog(); x.tell('EVENT:SPATIAL_MODE headphones 60'); time.sleep(.4)
check('no ears to go by: it says so', any(l.startswith('SPATIAL_PHONES ') and 'ok' not in l for l in x.said), x.said); x.p.stdin.close()
g.p.stdin.close(); time.sleep(.5); check('nobody to follow: it ends', g.p.poll() == 0, g.p.poll())
for r in (rec, other): r.p.kill()
print('all passed' if ok else 'FAILED')
raise SystemExit(not ok)
P
code=$?
[ $code = 0 ] && rm -rf "$rig" || echo "see $rig"
exit $code
