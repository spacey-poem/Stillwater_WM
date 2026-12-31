#!/usr/bin/env bash
# Settings > Automation > Agent > History, headless: tasks of each outcome (made here, as stillwater-web-agent writes them), one opened, what it read,
# one going on, a broken file, one deleted, the switch, Clear. Pictures in /tmp/msc-agent-history/.   [DARK=1] scripts/probe/settings_agent_history.sh [PLUGIN.so]
set -uo pipefail
here="$(cd "$(dirname "$0")/../.." && pwd)"
export MYSHELL_CORE_HEADLESS="${MYSHELL_CORE_HEADLESS:-1300x1900}"  # tall: the page is long
. "$here/scripts/probe/in_session.sh" "agent-history" 55 true "$@"
export PYTHONDONTWRITEBYTECODE=1
[ -n "${DARK:-}" ] && "$core" msg plugin dark on >/dev/null
gdbus call --session -d org.a11y.Bus -o /org/a11y/bus -m org.a11y.Bus.GetAddress >/dev/null
/usr/libexec/at-spi2-registryd >/dev/null 2>&1 &
reg=$!
py=python3; "$py" -c "from gi.repository import GLib" 2>/dev/null || py=/usr/bin/python3.12  # the one the system's gi is for
PYTHONPATH="$here/scripts/probe" HERE="$here" "$py" - <<'P'
import json, os, subprocess as sp, time
from a11y import *
here, run = os.environ['HERE'], '/tmp/msc-agent-history'
d = os.environ['XDG_STATE_HOME'] + '/stillwater/agent'; os.makedirs(d, 0o700)
conf = os.environ['XDG_CONFIG_HOME'] + '/stillwater/agent.conf'
now = int(time.time() * 1000)
def task(ago, *lines, pid=4190001, name=None):
    f = name or f'{now - int(ago * 1000)}-{pid}.jsonl'
    open(f'{d}/{f}', 'w').write(''.join(l if isinstance(l, str) else json.dumps(l, separators=(',', ':')) + '\n' for l in lines)); return f
begin = lambda t, app='google-chrome.desktop': {'k': 'begin', 'at': now, 'task': t, 'app': app, 'model': 'Claude (haiku)'}
ready = {'k': 'ready', 'at': now, 'name': 'Google Chrome', 'start': 'https://www.youtube.com/@mkbhd/videos'}
end = lambda how, a, **m: {'k': 'end', 'at': now - 3600000 + 41000, 'how': how, 'answer': a, **m}
step = lambda act, **m: {'k': 'step', 'at': now, 'act': act, **m}
video = task(3600, begin('Play the latest video of MKBHD on YouTube'), ready,
    step('look', title='Marques Brownlee - YouTube', read=['Marques Brownlee', '@mkbhd', 'Latest', 'Popular', '', 'The Truth About Folding Phones']),
    step('click', on='Latest', note='Sort the videos, newest first', came='4 new things, 2 gone', title='Marques Brownlee - YouTube', read=['The Truth About Folding Phones', '2 hours ago']),
    step('click', on='Subscribe', note='Try the button', came='refused: the person said no to this', asked='press "Subscribe"', refused='the person said no to this'),
    step('scroll', pages=0.7, note='See the first row', came='scrolled by 400 px'),
    step('type', secret=True, asked='type into a page that asks for a password or a card'),
    step('picture', picture=True, note='Is it playing?', came='nothing changed'),
    step('click', on='The Truth About Folding Phones', note='The newest one', came='31 new things, 28 gone', title='The Truth About Folding Phones - YouTube', read=['The Truth About Folding Phones', 'Marques Brownlee']),
    end('done', 'It plays: "The Truth About Folding Phones", from 2 hours ago.', evidence='The Truth About Folding Phones'))
library = task(90000, begin('Find when the library opens', ''), {'k': 'ready', 'at': now, 'start': 'https://www.google.com/'}, step('ask', text='Which branch do you mean?', came='The one in town'),
    step('hand', text='Please sign in.', came='go on'), end('done', 'It opens at nine.'), step('reply', text='And on Sunday?'), end('person', 'The page wants to know whether a person is there.'))
task(200000, begin('Archive old notes', 'notes.desktop'), end('stopped', "You didn't allow it. (cancelled)"))
killed = task(300000, begin('Killed in the middle'), ready, step('look'), step('windows', came='w1 Google Chrome (you are in it)'), step('launch', on='Calculator', asked='use Calculator'), step('switch', on='Google Chrome'), step('close', on='Calculator'),
    step('launch', on='Mail', refused='the person said no to this'))
broken = task(400000, 'no json at all\n{"k":"step","act":\n', '\0\n')
old = task(40 * 86400, begin('Forty days ago'), end('done', 'x'))
task(0, begin('A stranger'), name='notes.txt')
for i in range(3): task(500000 + i, begin(f'Earlier {i}'), end('no', 'It is not there.'))
live = task(5, begin('Going on now'), ready, step('look'), pid=os.getpid())
def shot(n): time.sleep(.5); sp.run(['grim', f'{run}/{n}.png'], stderr=sp.DEVNULL)
sp.Popen([here + '/build/tools/settings/stillwater-settings', '--page', 'agent'], stdout=open(run + '/settings.log', 'w'), stderr=sp.STDOUT)
a = app('Settings'); get = lambda i: find(a, id=i)
do = lambda i: Atspi.Action.do_action(get(i), 0)
texts = lambda: ' | '.join((n.get_name() or '') + ' ~ ' + (n.get_description() or '') for n, _ in walk(a))
until('the tasks, newest first', lambda: (t := texts()).find('Going on now') > 0 and t.find('Going on now') < t.find('Play the latest') < t.find('Find when the library'))
until('how each went', lambda: all(w in texts() for w in ('Needed you', "Didn't start", 'Ended in the middle', 'Google Chrome', 'Chrome in a sandbox', '6 steps')))
until('older than 30 days: gone; what is no task: left alone', lambda: not os.path.exists(f'{d}/{old}') and 'A stranger' not in texts() and os.path.exists(d + '/notes.txt'))
shot('1-list')
do('agent/past/' + video)
until('opened: what it did, why, what came of it', lambda: all(w in texts() for w in ('from 2 hours ago', 'youtube.com/@mkbhd', 'Clicked “Latest”', 'Sort the videos', 'Wanted to click “Subscribe”', 'you said no', 'something, not kept', 'Scrolled down')))
shot('2-open')
until('what it read is folded', lambda: get('agent/read/0') and 'Popular' not in texts())
do('agent/read/0'); until('and unfolds', lambda: 'Popular' in texts() and 'without words' in texts())
shot('3-read')
do('agent/past/' + video); until('closed again', lambda: 'Sort the videos' not in texts())
do('agent/past/' + library); until('what was asked, answered and replied', lambda: all(w in texts() for w in ('Asked you: “Which branch do you mean?”', 'You answered: “The one in town”', 'Gave you the window: Please sign in.', 'You said: “And on Sunday?”')))
shot('3b-talk'); do('agent/past/' + library)
do('agent/past/' + killed); until('other windows and apps', lambda: all(w in texts() for w in ('Looked which windows are open', 'Opened “Calculator”', 'Went to “Google Chrome”', 'Closed “Calculator”', 'Wanted to open “Mail”')))
shot('3c-more'); do('agent/past/' + killed)
do('agent/all'); until('all of them', lambda: 'Earlier 2' in texts())
do('agent/past/' + broken); until('a broken file opens and harms nothing', lambda: get('agent/delete/' + broken))
do('agent/delete/' + broken); until('deleted', lambda: not os.path.exists(f'{d}/{broken}') and not get('agent/past/' + broken))
until('one is going on', lambda: 'Going on \u00b7' in texts())
open(f'{d}/{live}', 'a').write(json.dumps(end('done', 'There.'), separators=(',', ':')) + '\n')
until('it ends while it is looked at', lambda: 'Going on \u00b7' not in texts())
do('agent/history'); until('turned off', lambda: 'history=0' in open(conf).read())
do('agent/clear'); until('Clear asks once more', lambda: 'Delete all of it?' in texts() and os.path.exists(f'{d}/{video}'))
do('agent/clear'); until('all gone, a stranger\'s file left', lambda: os.listdir(d) == ['notes.txt'] and 'Nothing is kept' in texts())
shot('4-empty')
P
kill $reg
echo finished
"$core" msg quit >/dev/null
