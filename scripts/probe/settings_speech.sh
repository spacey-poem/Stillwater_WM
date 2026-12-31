#!/usr/bin/env bash
# Settings > Input > Speech, headless, through the accessibility bus: the screen reader's switch, a voice of the language, the levels, Try it (a
# stand-in for Speech Dispatcher writes down what it is told), dictation's engine and model; what is in speech.conf.
# Pictures in /tmp/msc-settings-speech/.   [DARK=1] [SPLIT=1] scripts/probe/settings_speech.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
[ -n "${MSC_BIN:-}" ] || export SPEECHD_ADDRESS="unix_socket:/tmp/msc-settings-speech/said.sock" STILLWATER_SPEECH_DIR="$here/build/tools/speech"
export MYSHELL_CORE_HEADLESS="${MYSHELL_CORE_HEADLESS:-1300x1500}"  # tall: the page is long
. "$here/scripts/probe/in_session.sh" "settings-speech" 60 true "$@"
export PYTHONDONTWRITEBYTECODE=1 LANG=en_US.UTF-8
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
reg=$!
python3 "$here/scripts/probe/speech_service.py" /tmp/msc-settings-speech/said.sock /tmp/msc-settings-speech/said >/dev/null 2>&1 &
service=$!
py=python3; "$py" -c "from gi.repository import GLib" 2>/dev/null || py=/usr/bin/python3.12  # the one the system's gi is for
PYTHONPATH="$here/scripts/probe" HERE="$here" "$py" - <<'P'
import os, subprocess as sp, time
from a11y import *
here, run = os.environ['HERE'], '/tmp/msc-settings-speech'
conf = os.environ['XDG_CONFIG_HOME'] + '/stillwater/speech.conf'
sp.Popen([here + '/build/tools/settings/stillwater-settings', '--page', 'speech'], stdout=open(run + '/settings.log', 'w'), stderr=sp.STDOUT)
a = app('Settings'); get = lambda i: find(a, id=i)
do = lambda i: Atspi.Action.do_action(get(i), 0)
texts = lambda: ' | '.join(n.get_name() or '' for n, _ in walk(a))
def read(f): return open(f).read() if os.path.exists(f) else ''
def shot(n): time.sleep(.5); sp.run(['grim', f'{run}/{n}.png'], stderr=sp.DEVNULL)
def fill(i, t):
    do(i); time.sleep(.3)
    Atspi.EditableText.set_text_contents(get(i), t); time.sleep(.3)
until('the page', lambda: get('speech/reader') and get('speech/try'))
do('speech/try'); until('Try it says something', lambda: 'SAY This is how things are read out' in read(run + '/said'))
do('speech/voice'); until("the language's voices, no others", lambda: get('speech/voice/1') and 'Pier' in texts() and 'Leuchtturm' not in texts()); shot('1-voices')
do('speech/voice/1'); until('one chosen', lambda: 'voice=Pier' in read(conf))
Atspi.Value.set_current_value(get('speech/slider/rate'), 0.75 if get('speech/slider/rate').get_value_iface().get_maximum_value() <= 1 else 50)
until('faster', lambda: any(l.startswith('rate=') and int(l[5:]) >= 45 for l in read(conf).splitlines()))
do('speech/try'); until('so it is said', lambda: 'SET self SYNTHESIS_VOICE Pier' in read(run + '/said'))
until('what is missing for dictation is said', lambda: "isn't installed" in texts())
open(run + '/m.bin', 'w').write('m')
fill('speech/engine', '/bin/true'); fill('speech/model', run + '/m.bin'); do('speech/save')
until('saved, and ready', lambda: 'engine=/bin/true' in read(conf) and 'm.bin' in read(conf) and 'Ready.' in texts()); shot('2-dictation')
do('speech/agent'); until('the agent aloud', lambda: 'agent=1' in read(conf).splitlines()); do('speech/agent_listen'); until('and heard', lambda: 'agent_listen=1' in read(conf) and 'engine=/bin/true' in read(conf)); shot('2b-agent')
do('speech/reader'); until('the screen reader on, by the interface', lambda: 'reader=1' in read(conf) and 'SAY Screen reader on' in read(run + '/said'), 12); shot('3-on')
do('speech/reader'); until('and off', lambda: 'reader=0' in read(conf) and 'SAY Screen reader off' in read(run + '/said'), 12)
P
kill $reg $service; pkill -f "tools/settings/stillwater-settings --page speech"
echo finished
"$core" msg quit
