# The web agent

`stillwater-web-agent "find the opening hours of ..."`: a language model browses for the person, in a Google Chrome window of its own,
by words and by pictures of that one window. It is a prototype of an agent that works one window. The first use is a search and the page that answers it.
With `--app`, or from the command palette, it uses an app of the person's instead ("Your own apps", below).

## The parts

| Part | What it is | What it may do |
|---|---|---|
| `tools/web-agent` (`stillwater-web-agent`) | the loop: page -> model -> next act. The model is the `claude` command, started without any tools, or a server of the person's choice ("The model", below) | nothing by itself: it asks the interface, a line at a time |
| `glue/web_agent_glue.cpp`, `parts/web_agent.*` | the broker, in the interface: the card, the session, each act checked, done, and what came of it | reads one window (`window_read`), touches it (`window_input`, `window_scroll`) |
| `stillwater-capture`'s `look` (`crates/capture/src/look.rs`) | the eyes: a picture of the window in, lines of text out, and what changed since the last one | nothing: pictures come as files, text goes back |
| `window_input` (`crates/compositor/src/window_input.rs`) | the hands: pointer and keys for one window | that window only, past every shortcut and every other window |
| `tools/web-agent/browser.cpp` (`--browser URL`) | the one program: Chrome in a sandbox, started by the interface | the internet, its own window |

## Your own apps

In the command palette: `agent` (or `agnt`), Space; the app (Google Chrome first, then others of its family), Space; what it should do, Enter. For example: play MKBHD's latest video on YouTube.

- **That Enter is the yes.** The row says who gets what it reads: text, and pictures of that window unless the model takes none ("It can see pictures" in Settings). The interface starts the program itself, and only that process, with that app and task, goes without
  the card. `stillwater-web-agent --app google-chrome "TASK"` from anywhere else gets the card. A program outside can't put rows into the palette's "AI Agent".
- **Chrome** (and its family) is the person's own: signed in, with their extensions. The model first names an address near the goal (https, no address of this machine or network; else google.com),
  and Chrome opens it as a window of its own (`--app=ADDRESS`: no tabs, no address bar). The person's other windows are never read or touched.
- **Another app**: its window if one is open, else it is started. Its own dialogs count as part of it. Not offered: terminals, Files, Settings, password managers (`fitOf()`).
- **The pill** at the top says what it is doing, with Stop. It is not in captures.
- **The person goes on in other windows** meanwhile: types, drags, goes to another workspace ("Beside the person", below).
- **Its window is its own while it works.** A tinted sheet lies on it (`webAgentVeil`): the person sees what happens, but their clicks, scrolls and keys don't get in ("Press Stop to use its window", says the pill). The
  sheet goes with Stop and with the end, and while the person has something to do in the window ("Talking with it"). A titlebar of the shell's stays free: moved, minimized, closed as ever. Minimized, the agent waits up to two minutes.
- **At the end** a notification says what came of it. The window stays, a video plays on.

There is no sandbox round it, so more is asked (`Hands` in parts/web_agent.hpp): Enter anywhere but in a field that searches, Space on something reached with Tab, a click where nothing was read, and more
words (reply, comment, follow, share, install, save...). It types only into a field it clicked. An icon without words is pointed at first; if no tooltip names it the person is asked (the card's "All icons in this task" is a yes to
all of them), except for a menu's three lines or dots. The cross in its window's corner is refused.

## The page in front

"Find me one with 32 GB and 14 inches", said on a page of laptops. With a browser window in front the palette's `agent` begins with "This page"; from a terminal it is `--app google-chrome --here`. The agent works in that window, on that page.

- **It gets the page, not the browser.** A browser's window also has the titles of all tabs, the address, bookmarks and extensions. None of it is needed, and most of it is nobody's business. So the browser is told that it is full
  screen (ABI `window_page_only`) while its window stays where and as large as it is: it draws the page alone. Nothing is read before it has drawn itself so (`webAgentBare`), nor when it stops. At the end, and whenever the window is
  the person's in between, the browser is whole again: to sign in they need to see the address.
- **Tabs.** Nobody tells the interface of tabs. A link that opened one shows by this: another title, and "back" does nothing (`webagent::Tabs`). Only then may the agent close the tab in front (`close_tab`), and the person is asked: once, or
  for all such tabs in this task. It can't go to another tab.
- **A page that comes by itself** (a link the person followed in another app opens here too): the agent isn't told of it, and nothing is pressed on it, until the person says yes on a card. It is known by a title the agent never had, with
  nothing it did before it (`Tabs::strange`), so a tab with the very title of a page it had passes for that page.
- **Private windows** aren't offered nor given where the browser says it in the title (Edge's InPrivate, Firefox's). **Chrome doesn't**: its Incognito windows look like any other from here, so there it is the person's yes alone, to a page
  named by its title. The card for a window that may be out of sight says so. What is read there goes into the history too.
- The browser's window isn't the agent's to close.
- Another window's page is given like any other window: `windows`, `switch`, a card with the title.

## More than one window

A task that began in an app of the person's own can go on to others: "work it out in the calculator and write it here". (`glue/web_agent_windows.cpp`.) The browser in its sandbox can't: it has nothing to do with the person's apps.

- **The person gives each window, on a card**: which app, which window (its title is on the card), and that what is read in one can be written in the other. No is no for the rest of the task. A yes lasts until the task ends, replies included.
- **The list** (`windows`) has the names of apps with a window open that it could have. A title is told only once the window is given. Left out: what `fitOf()` refuses, windows hidden from captures, browser windows whose title says they are private.
- **An app** (`launch`) goes by its name: its open window, or a new one. A browser is Google Chrome or its family, always in a new window at an address the card shows; the program cuts it to a site's front page or a search.
- **One at a time.** It sees and touches the window it is in, which is on the agent's workspace under the sheet. The one it leaves goes back into its place and is the person's until it returns. The view and the keyboard stay where the
  person is.
- **Closing**: what it opened itself, without a question; a window that was there before, after one; never its last. An app that asks something first ("Save changes?") stays, and the agent is told so. If the window it is in goes, it is back in the one before.
- The program asks once when the model says "done" in another app than the task began in: is something still to be written there?

## An app's keyboard shortcuts

In the palette over a running app: "Read Its Shortcuts…". The agent opens the app's menu, reads the keys beside the entries, goes through its shortcuts window if it has one, and what it found is in the palette's This App from then on
(`~/.config/stillwater/app-menus`, `generated_by: agent`). By hand: `stillwater-web-agent --app org.gnome.TextEditor --shortcuts "Find its keyboard shortcuts"`.

Nothing gets in from memory: a shortcut is kept only if its words and its keys stood in one row of the window (`tools/web-agent/shortcuts.hpp`). OCR often loses a single letter drawn as a key. Then the row must have the
label and the modifiers, and the letter is the model's word for the picture ("by the picture"); of two that clash the one that was read stays. `WEB_AGENT_FOUND` hands them over.

## What it sees

It works from the window, never from what the model knows of a site or an app: a start address is cut to the site's front page unless the task names it, and an answer whose evidence wasn't read on the window goes back to
the model, twice at most.

1. **Text and icons.** The window's picture is read here (Tesseract), with the menus and pop-ups open on it, also where they reach out of it (`window_read_open`). Each line, button (a line in an outline), field (an outline) and
   icon (something small drawn by itself, no words) gets a name
   (`t12`) that stays with it while it moves or the page scrolls, and is never used again for another. Signs everybody knows are told by their shape (`looks`: three lines, three dots, cross, plus); pointed at, an icon is called what its tooltip says.
2. **What changed.** After each act only the parts that look different are read again, so an answer comes in a fraction of a second. It says
   what is new, what is gone, which places changed without text, how far the page scrolled, and, for a hover, the cursor's shape (a hand is a link).
3. **A region read again** (`read`).
4. **A picture** of the window, icons and fields framed with their numbers, comes with an answer that asks for it (`"see":true`), or of one thing (`picture`). The model works from text and asks for one when it needs it; it gets one unasked only of a window without any text. Only with "Allow, pictures too", or from
   the palette.

Light words on a banner are read too: a large plate of one colour is turned round before it is read (`plates()` in look.rs).

## Reading on

The window is a part of a page, and it may stand anywhere in it. So the loop keeps what was read, by its place on the page, also what is out of view (`tools/web-agent/reading.*`; no interface, no model in it: `web_agent_reading_test`). Each
scroll's distance is measured in the picture, so every place is a number of px away and the way back to it is known. What stays while the page moves (a header, a list at the side) is told from what scrolls. A line keeps the first name it had, whatever the
interface calls it when it comes back.

These acts are the loop's own, made of the interface's short scrolls. They work in any window that scrolls, not only in a browser's:

| Act | |
|---|---|
| `find` + text | looks through what was read, from the window on; then reads on down, eight windows at most, then up; goes to the place and reads it there. The same words again: the next place. Not found: back where it was, and how far it looked |
| `find` + id | back to a thing read before (an act on one that is out of view goes there first by itself) |
| `scroll` + pages | up to four windows. All on the way is read: a step is never more than three quarters of what scrolls |
| `can_scroll` | is there more above, below? A short scroll there and back where nobody knows. With an id: in the part of the window that thing is in; later scrolls stay in it |

- One scroll that went too far to be measured is made up for: by lines that were read before, else back by less until some are seen again.
- An end is where a scroll moved nothing. It is said with each turn (`POSITION`), as is how much was read beyond the window.
- In a window the person had open, the first "done" of a model that never looked further goes back once, if there is more: did the task need that?

## Turns

It is one conversation: the `claude` command runs once for a task, and each turn tells it only what is new. (When that fails, or it is in another app, it begins anew with all of it in one piece; a server gets that each time.) 40 turns a task, and
one act is a turn, however far it scrolls. The model is told each time (`TURN 3 of 40`), with the last five that it is to answer with what it has. The interface has limits of its own, below.

## What it can do

`WEB_AGENT_DO <n> {...}`, one at a time (`parse()` in parts/web_agent.cpp is the whole list; anything else is refused):

| Act | |
|---|---|
| `{"act":"look"}` | |
| `{"act":"read","id":"t4"}`, `{"act":"read","at":[x,y,w,h]}` | that part again |
| `{"act":"picture"}`, with `id` or `at` | needs the permission |
| `{"act":"hover","id":"t4"}` | point at it, press nothing |
| `{"act":"click","id":"t4"}`, `{"act":"click","at":[x,y]}` | a place where nothing was read only with pictures; in the person's own app it asks first |
| `{"act":"type","text":"..."}` | 200 bytes, one line |
| `{"act":"key","key":"enter"}` | enter escape tab backspace space page_down page_up up down left right home end back select_all close_tab ("The page in front") |
| `{"act":"scroll","pages":0.7}` | -0.7 to 0.7 windows, so that nothing is passed by unseen (longer ones: "Reading on") |
| `{"act":"wait","ms":1000}` | |
| `{"act":"windows"}` | the windows it could be in: `w1`, `w2`... ("More than one window") |
| `{"act":"switch","id":"w2"}` | one it hasn't had is asked about |
| `{"act":"launch","text":"Calculator"}`, a browser with `"url"` | asked about, unless it has that app's window |
| `{"act":"close","id":"w2"}` | one of its own; asked about if it was open before |

Clicks reach open menus too; one beside an open menu closes it first, as a person's does. There is no act that opens a file, or an address but with a new browser window. (In the person's Chrome the first address is the model's, before it has seen any page. A link that opens a second window gets
Chrome's full one, with an address bar it can click and type into: Chrome's policy, below, holds there too.)

## The model

Settings > Automation > Agent (`tools/settings/pages/agent.cpp`, `util/agent_model.hpp`; the sealed setting `agent`, docs/storage.md "Sealed settings": another program can't point it at another server):

- **Claude**: Haiku by the `claude` command and its sign-in. As shipped.
- **OpenAI-compatible** (`tools/web-agent/openai.cpp`): any server with `/chat/completions`: its base address, a model's name, a key. The same words, the same
  form for the answer (`response_format`, less strictly where the server doesn't know it), pictures as `image_url`. For Google AI Studio's native API
  (`https://generativelanguage.googleapis.com/v1beta`, without `/openai`), it uses `models/<model>:generateContent` with `x-goog-api-key` and `inlineData`
  pictures so Gemma 4 (`gemma-4-26b-a4b-it`) works directly. Gemma requests on Google AI Studio are spaced by 4 s, and HTTP 429 responses honor `Retry-After` / `retryDelay` (failing immediately on daily quotas). For a local server it clears idle llama.cpp
  slots (`/slots`, `action=erase`) and sends `cache_prompt: false` on the first turn (falling back if rejected) so a lingering KV cache from an earlier task doesn't fill the context. "It can see pictures" off: the
  card doesn't offer them.

`https://`, or `http://` on this computer and in the local network. The key is sealed too, by the server's origin (without the storage service: in the keyring): another address never gets it, and a redirect isn't
followed. Only `stillwater-web-agent` reads it (`--key set|has|forget URL`). Requests go through the network broker as `agent.model`, so they can be switched off and are in its log. The card names the server.
"Try it" is `stillwater-web-agent --check`: two small questions, one with a picture.

## Talking with it

`WEB_AGENT_SAY <n> {"kind":...,"text":...,"choices":[...]}` puts its words on a card at the top (`glue/web_agent_talk.cpp`, `shell_ui/prompts/agent_card.*`), `EVENT:WEB_AGENT_HEARD <n>` brings the answer. Three kinds:

- **ask**: it can't know what the person wants. Up to four answers to choose from, or one's own in the field. Closed without an answer, it decides by itself or gives up. After five minutes it ends, as before.
- **hand**: something only the person can do in the window, a captcha or a sign-in. The sheet is lifted, it reads and does nothing, until **Go on**. The arrow folds the card into the pill. Three times in a task at most.
- **done**: how it went, in the pill, for a minute, with **Reply** (only for tasks from the palette). The window is the person's again and back in its place. A reply begins a new round in it, with the limits anew and all that was said so far. A new
  task ends the old one.

The card takes no keyboard from anybody: what the person types goes on into their window. Only when the agent's own window is in front, whose keys go nowhere, the card has them; so Super+= is the way there without a pointer, or the palette's "Answer the agent".
The arrows go over the answers, Enter sends, Escape closes; Super's keys and Alt+Tab work on. "stop" as an answer is Stop.

Aloud (Settings > Input > Speech > The agent, both off as shipped; `agent`, `agent_listen` in speech.conf): what it says is read out, with the screen reader on in any case; and after a question the microphone goes on by itself. What was said is sent after 2.5 s of
silence, unless the person touched the card; 20 s without a word and the microphone is off. The card's microphone button only writes into the field. It needs dictation set up (docs/speech.md).

- Its words can come from a page that fooled it. So the title is ours, a question for a password, a code or a card number is refused (English words, as `risky()`), and the hand-over card says to look at the page before typing a password.
- An answer goes to the model like the task, and into the history. No program can read it on the way or give one: the card's keys and clicks are secure input.
- 8 questions and hand-overs a task. The time the person takes doesn't count toward the 15 minutes.

## The history

Settings > Automation > Agent > History: each task with how it went, which app it was in, where it began, who decided, and step by step what it did, why (the model's own words), what was
refused, what the person was asked, and the text it read. `stillwater-web-agent` writes it as it goes (`util/agent_history.hpp`: the format), a sealed setting a task (without the storage service files in `~/.local/state/stillwater/agent`),
for Settings and the agent only. The last 50 tasks, 30 days at most; one can be deleted, or all (Clear), and the switch stops it (`history=0`).

- It is what was on the window, so in the person's own Chrome it can hold private things. It stays on this computer.
- Of a page that asks for a password or a card neither the text nor what was typed is kept (`secret` in the interface's answer; found by words, as `risky()` is). The task is kept as it was typed: a password
  belongs in no task.
- Pictures aren't kept, only that it was given one.

## Beside the person

Its window has a workspace to itself while it works, the strip's last (number 12, the agent's icon in the bars, Super+=; `roles/agent_workspace.cpp`), or a window that
opens beside it would change its size under the agent's hands. Nothing else opens there or can be dragged or sent there, and its window can't leave, float or go into a container; it can be minimized or closed. A window
that was open before goes back into its tile at the end. Over it lies a tinted sheet that takes the person's clicks and keys until Stop.

The seat's focus is never asked for. The core tells the window's client that the pointer came in, pressed and left, or that it got the keyboard, some keys, and lost it (`window_apart.rs`; `MS_WINDOW_INPUT_APART`); nobody else
hears of it. What such a click opens gets no focus either.

Two windows of one browser share a pointer and a keyboard. The keyboard is lent to the agent's window for its keys and given back within one turn of the core's loop, so no key of the person's falls in between. While they hold a mouse button
in another window of that browser the agent waits ("Waiting for your mouse"). And for 4 s after its click no window of that browser can take the focus by itself, one the person clicked a link for neither.

## What guards it

- **The person says yes, each time.** A card with the task, where it starts and who gets what it reads. Enter, Escape and a minute's wait mean no.
  Only the installed program can ask (by the kernel's word for its executable), only for the account on screen.
- **"Hide from screen capture"** in the window's menu ends its sight and touch at once. The broker refuses every act, and the core refuses by itself
  both the reading and the input. Shown again, it goes on.
- **One window at a time,** each given by the person. Windows count as the browser's by whose process they are. The core sends its input to that window's surfaces and its own open menus only: no
  other window, no card, no shortcut. The person's pointer doesn't move, and their keyboard stays where it is, so it never types into what the
  person is using.
- **It presses what it was told of.** Before a click the place is compared with the picture its words came from. A button that became another isn't pressed.
- **Asked first**: buttons that buy, pay, send, post, delete, sign in, agree (`risky()`), and typing or Enter on a page that asks for a password or
  a card. This is a list of English words: it catches a helper that goes too far, not a page that lies about its buttons.
- **The browser's sandbox**: an empty home that goes with it, no session bus, no keyring, no sign-ins, no saved passwords; a display connection the core treats as
  sandboxed (no capture, no clipboard manager, no layers, no made-up input). By Chrome's policy no downloads, no uploads, no file: pages, no
  addresses of this machine or the local network, no camera, microphone or location.
- **The model has no tools.** It gets words and gives one choice in a fixed form. What a page says is fenced off as data, and told to be that.
  If a page fools it all the same, it still has only the acts above, in that window.
- **A captcha is the person's.** The program hands the window over by itself, before the model is asked anything.
- **Limits**: 400 acts of the interface's (a long scroll is several), 15 minutes. It ends with the lock, a change of account, a reload of the interface. The bar's privacy indicator shows it, with Stop.

## What isn't solved

- What it read in one app it can write into another: that is what it is for, and what a page that fooled it would use. The card for each window is the guard, and the person's own judgement of which two belong together.
- **In the person's own Chrome it acts as them.** A page that talks the model into something can only use that one window, but in there everything the person is signed in to is a link away. What is asked first is
  found by English words and by Enter: a button with an icon alone, another language, or a harmless name isn't. Stay near it for anything that matters.
- Media keys and a video's hover controls are out of its reach.
- A shortcut's key taken from the picture can be misread (an I for an l).
- What it reads goes to the model's maker, or the server chosen in Settings (the card says so). It is what is on that window, nothing else.
- The browser needs the network, so a Chrome that a page has taken over could reach what this machine reaches, abstract sockets too. A
  network of its own would close that.
- A page can still talk the model into a wrong answer. The program checks that the words it gives as evidence were on a page it read, and says if
  not; it can't tell whether they mean what the answer says. (Seen: a table's "Last updated" date given as the end of life.) The page stays open for that.
- The sheet covers the window, not the part of an open menu that reaches out of it: a click of the person's there gets in.
- What is drawn without an outline isn't known for a button or field; two things that touch are one icon.
- OCR reads English only as shipped (`eng`).
- Search sites may take a browser without any history for a robot. That comes to a captcha, so to the person.

## What comes next

1. Seeing and using controls: built (above).
2. A conversation: built ("Talking with it").
3. More than one window: built (above).
4. The person's own full browser, on the page in front of them: built ("The page in front").

## Trying it

```bash
stillwater-web-agent "When does Node.js 24 reach its end of life? Open the page that says so."
```

`--manual` puts a program in the model's place: acts as JSON lines in, answers out. Tests: `cargo test -p stillwater-capture`, `web_agent_test`, `tools/web-agent/tests/model.py` (stand-in servers), `scripts/probe/settings_agent.sh`, `settings_agent_history.sh`,
`scripts/probe/web_agent.sh` (a real Chrome, pages of its own; `ONLY="palette own closed menu"`: the person's own apps; `"more"`: other windows and apps; `"page"`: the page in front; `"talk reply voice"`: questions and answers; `menu` needs GNOME Text Editor). `scripts/probe/web_agent_live.sh "TASK"` runs the real thing headless (`REPLY=` answers its questions, `THEN=` replies to its answer, `HERE=URL`: on that page, open in an everyday Chrome).
