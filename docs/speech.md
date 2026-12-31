# Speech: reading out and dictation

Two programs beside the core, and what the interface does with them. This is a first version to build on: "What is missing" is a long list.

## What Linux has

- **Text to speech: yes.** Speech Dispatcher (`speech-dispatcher`) is the service everybody uses, GNOME's screen reader Orca too. A program sends text over a socket
  (`$XDG_RUNTIME_DIR/speech-dispatcher/speechd.sock`, the protocol is SSIP); the service speaks it with the engine and voice the person set up (espeak-ng as shipped nearly everywhere, Piper and
  others by a module). It queues, interrupts, and ends by itself. So we have none of our own.
- **What is on the screen, as words: yes.** AT-SPI2, the accessibility bus. Our own apps are on it (libs/ui/ui/a11y).
- **Speech to text: no.** There are engines (whisper.cpp, Vosk), but no service or common protocol. That part is ours.

## The parts

| Part | What it does |
|---|---|
| `libs/speech` (`sw::speech`) | `speech.conf` (`config.hpp`), SSIP (`ssip.*`), and `Speaker`: says a text, now, after the others, or as a note; on a thread, as the service may be slow |
| `tools/speech/reader.cpp` (`stillwater-reader`) | the screen reader: AT-SPI's focus, caret and state events of the program in front, as words (`reader_rules.*`); and texts the interface wants read. `--say TEXT`, `--voices` by hand |
| `tools/speech/dictate.cpp` (`stillwater-dictate`) | the microphone (`pw-record`, else `parecord`), cut where the speaker pauses (`listen.*`), each piece to an `Engine` (`engine.*`), out as text. One process a dictation |
| `parts/speech_part.*` | starts them, talks to them on myshell-wm.sock, tells of what fails, types what was said |
| `glue/speech_glue.cpp` | the shortcuts, the pill (what is read, "Listening", Stop), a window's text |
| Settings > Input > Speech (`pages/speech.cpp`) | the reader's switch, voice, speed, pitch, loudness; dictation's engine, model, language. Settings > System > Accessibility has the switch too, and a way to give the two actions a key |

## Using it

- **Screen reader**: Super+Alt+S (GNOME's key) or Settings. It says a window's name as it comes to the front, the control that has the keyboard (name, what it is, whether it's ticked, what is in it), and the
  letter or line the text cursor goes to. It sets `ScreenReaderEnabled`, so browsers and Electron apps build their trees; a window of theirs is asked once, which wakes them.
- **Read a window aloud** (action `read_window`, no key as shipped: Settings > Keyboard > Shortcuts): the words of the window in front, read off its picture by `stillwater-capture look`, as the web agent sees
  it. So it works in any app. Again, or Stop: quiet.
- **Dictation** (action `dictate`, no key as shipped): what is said is typed into the window it was begun in, also when the person goes to another meanwhile. Again, or Stop: the microphone is off, and what was said is still written.
  It needs an engine and a model, which aren't shipped: `whisper-cli` of whisper.cpp and a model file (`ggml-base.bin`), both named in Settings.
- **The agent** (Settings > Input > Speech > The agent): its questions and answers read out, and yours by voice: docs/web-agent.md "Talking with it".
- `msg plugin speech` tells how it stands. On a live session only `stop` does anything: no other program can turn on the microphone or have a window read.

## What guards it

- The microphone is on only while `stillwater-dictate` runs, which only the person starts, or, if they turned that on, a question of the agent's; the pill or its card says so all that time. A lock or another person on screen ends it at once.
- Sound is kept in memory, and goes to the engine as a descriptor. It is in no file and not sent anywhere. (An engine is a program the person chose; what it does is its own.)
- What is dictated is typed as characters only. A line break or a tab in it becomes a space: nothing dictated can send or submit.
- **The on-screen keyboard** with the reader on (`Mood::speaks`, tools/lock/keyboard.*): a finger on it looks for a key, each said as the finger comes to it, and types the one it lifts from; beside the keys it types none.
  Shift and its like say whether they are on. In a password's field characters are only "Key" (Backspace, Enter and Shift keep their names) and one is told so as it opens; `osk_secret` (Settings > Input > Keyboard, and
  Accessibility) has them said and shown.
- A password's text is never asked for by the reader. What is typed into the lock or a card isn't said either, nor how much of it: the words are made by code that isn't given it.
  A window hidden from captures isn't read aloud. While locked only the lock itself is heard, no app.
- Only the installed programs are talked to (by the kernel's word for the executable).

## Another engine

An engine is a class with `fault()` (why it can't work now) and `hear(sound, why)` (16 kHz mono in, words out): see `Whisper` in `engine.cpp`. It starts `EXE -m MODEL -l LANGUAGE -nt -np -f FILE`, so any
program or script that takes these and prints the words works without a line of code. One that keeps its model in memory between pieces would be faster, and is the first thing to add.

## The palette and Alt+Tab

They are the interface's own and on no accessibility bus, so it gives the reader their words itself (`parts/shell_words.*`, `speechShell` in
`glue/speech_glue.cpp`), only while the reader is on: the row that Enter would take, what it is, whether it opens a list, which of how many;
a Tab menu's entries, a sum's answer, "Nothing found"; for Alt+Tab the window, its app, its workspace if it is another, which of how many. Typed letters
aren't said. `EVENT:READER_SHELL on` keeps the apps silent meanwhile; `off` lets the one in front say where it is, `told` the same without its
window's name (just said).

## The Control menu, the notifications, the shortcuts

While the keyboard is in one of them (Super+A, Super+N, Super+X, or Tab after a click opened it): its name, what stands before the first control, and the control: name, what it says, on or off, a level in percent. The same control changed says
only what changed ("50 percent"). The words come from the kit's access nodes (`PopoutWords`, `controlWords` in `parts/shell_words.*`; `PopoutKeys::held()`). Opened by the pointer they are silent.

## The lock and the password cards

- **The lock** has its words from itself (`tools/lock/lock_words.*`: `LOCK_SAYS now|after <words>`, only while `EVENT:READER on`): locked, the time and date, a password or a PIN, Caps Lock; what was wrong; "Empty" when
  all was taken back; whether the eye shows what was typed; the power menu's entries and that Restart and Shut down want Enter twice. Escape in the empty field says it all again, as does the key that lights a dark screen.
  Super+Alt+S turns the reader on or off there too. Unlocked: "Unlocked" and the window in front. A lock screen theme has no say in it.
- **Cards that ask** (`OverlayContent::words()`, told by `CardTeller` in `parts/shell_words.*`): the system's password prompt with what it is for and whose password, each miss of a finger or a password; every question of the shell's
  with what Enter does; the power menu and the end of a session. Of a program's card it says first who asked, and of one that wants a password "not the system". A new card must say its words (the function has no default).

## What is missing

- The login screen: who sees it has no session yet, so neither a speech service nor sound. A card's other buttons, whose password polkit asks for and its details are reached by the pointer only, and a card that takes no keyboard is silent.

- The shell's own bar, launcher, the calendar, media and widgets popouts (a timer's card in the palette too) aren't read, nor a plugin's bar and its popouts. The shell isn't on the accessibility bus.
- The reader has no commands of its own yet: reading on from here, by heading or link, a table's cells, what is under the pointer. Typed letters aren't echoed. Orca does all that and works beside this one (turn one of them off).
- A window read aloud is what is visible, by OCR: English as shipped, no icons, and small, tight buttons are sometimes missed.
- Dictation types what the keyboard's layout has; other characters are dropped. No "new line", "delete that" or punctuation by voice beyond what the model writes.
- Words come after a pause, not as they are spoken.
- Only tried with stand-ins for the microphone and the engine, and with espeak-ng into a null output.

Tests: `ssip_test`, `speech_test`, `scripts/probe/speech.sh`, `scripts/probe/settings_speech.sh`.
