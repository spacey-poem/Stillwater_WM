# Moving the interface out of the compositor: the plan

Written 2026-12-23. **Where it stands** (2026-12-26): stages 0 to 7 are built, the core as the display manager is
turned on by hand (section 16). Stage 8, the last, takes the old way out: section 17 has its steps and what must be
true before it starts. Its first two steps can be done now; the rest waits for weeks of daily use.
Of stage 9 (a core that comes back) steps 1 to 4 of 6 are built (section 18).

**The goal.** The core (smithay, Rust) runs in its own account and loads nobody's code. The whole
interface layer (`plugin/stillwater`) runs as one process per signed-in person, as that person. If it
crashes, the apps and the screen stay. Switching people never shows GDM.

**The approach.** Eight stages. Each one can be merged to `main` switched off, and today's in-process way
stays the default until stage 6. After stage 5 you have crash isolation on your own account, with no account
changes. That is a good place to stop if the rest turns out not to be worth it.

## 1. What we know, and what we don't

| Question | Answer | From |
|---|---|---|
| Can another process paint bars and popouts in time? | Yes: as good as today's raster thread at 60 and 120 Hz, 0.2-0.3 ms more a frame; under half the core's CPU | `tools/split-lab` |
| Can another process place windows without a visible delay? | Yes: usually 0.1-0.6 ms; the core never waits for it | prototype, 45 checks |
| Do apps survive its crash, hang or nonsense? | Yes; the test plugin is back in 20-50 ms | prototype |
| Can two people share GPU, sound and camera? | Yes: sound moves in ~90 ms, the camera within a second; a root helper is needed | `two_accounts.sh`, 23 checks |
| How long does the real interface take to start? | 0.23-0.26 s from loading it to its first picture being asked for; the first paint of everything comes on top | stage 0 |
| How many messages in a busy frame? | At most 125, 15 KB; 47 or fewer in 99% of frames that have any. A socket is enough | stage 0 |
| Do Bluetooth headphones follow the person? | **Unknown.** Needs real headphones, before stage 7 | |
| Do the overview, swipes and window flights feel the same? | **Unknown.** The biggest risk; stage 4 | |

## 2. What changes at the boundary

The core offers the plugin 156 functions, and 97 of them return something on the spot. Of the 49 callbacks, 11
want an answer from the plugin on the spot. Every one of them has its treatment in `plugin/split/abi.def`. In a process of its own nobody may wait, so each gets one of these
treatments. The plugin's code calls the C++ `Host` class nearly everywhere, so most of the change stays
inside that class.

| Kind | Examples | Becomes |
|---|---|---|
| Returns a handle | `node_create`, `timer_start`, `process_spawn` | The interface picks the number itself and sends it along |
| Returns "it worked" | `node_set`, `item_set`, `canvas_size` | One-way; a refusal is logged. Callers that act on the 0 are changed |
| Asks for state | `session_locked`, `window_min_size`, `key_char`, `pid_uid` | Told in advance, answered from the interface's own copy |
| Asks what is at a point | `pointer_focus`, `pointer_node`, `space_at` | Sent with the pointer event it is about |
| Wants pixels | `surface_capture`, `window_read`, `node_texture` | Asked for; the picture comes later as a shared buffer |
| The core's GL context | `gl_proc`, `gl_make_current`, `canvas_paint` | The process has its own; canvases are buffers the core owns and shares |
| Belongs to the process itself | timers, `fd_watch`, child processes, sockets | Done in the process, no message at all |
| The core asks | `key`, `gesture`, `axis`, `move_request`, `resize_request`, `decoration`, `closing`, `dnd_over`, `window_activation` | Rules given in advance; the core decides from them |
| Draws inside the core's frame | `canvas_compose` | An effect in the core (stage 3) |

The prototype's rules stay (`plugin/split/wire.h`): everything a batch asks for shows at once, one batch is out
at a time, a silent interface is restarted after 1 s, and nothing it sends can crash the core.

Three new rules are needed:

1. **Typing right after a shortcut.** Super, then "fir", must put all three letters in the launcher even if it
   opens late. A shortcut can be marked "the keys after this are mine", and the core keeps them until the
   interface says who has the keyboard.
2. **Following a finger.** For drags, swipes, the overview and dividers the interface says once what follows the
   pointer and how. The core then moves it every frame by itself.
3. **Buffers outlive the painter.** The core owns them, so the last picture of a bar stays up during a restart.

## 3. The stages

### Stage 0: count (small)
Count host calls and callbacks per second and per frame while the existing probes run (overview, drags, popouts,
minimize), and measure a cold start of the real interface. Mark every one of the 156 functions and every callback
with its treatment from section 2.
**Done when** the table is in this folder and the busiest frame is known.
**Could change the plan:** a frame with thousands of messages needs shared memory instead of a socket for them. (It
didn't: section 8.)

### Stage 1: same process, new rules (large)
The real interface stays in the core's process but lives by the rules above: it picks its own handles, reads state
from its copy, and gives its key and gesture rules in advance. A strict mode logs every call that still expects an
answer. You'd notice no difference; bugs from this stage show up in today's setup, where they are easy to debug.
**Done when** strict mode logs nothing over all probes, apart from drawing, pixels and motion (stages 3 and 4).

### Stage 2: the real interface in its own process, undrawn (medium)
Headless, same account. Its sockets, child processes, D-Bus and threads come up in the new process. The core keeps
Wayland objects and passes requests on; it reads protocol XML only from root-owned files. The core also keeps
copies of the interface's open sockets and hands them back after a crash, so clients stay connected.
**Done when** the tiling, keys, dialogs, launches and game workspace probes pass both ways.

### Stage 3: drawing (large)
Canvases become shared buffers with fences, as in the lab. Order: the volume OSD, the bar, popouts, the launcher
(text input), notifications, desktop, video, then plugins' bars. Two effects were
thought to read the screen behind them inside the frame (`libs/shell_ui/shell_ui/bar/water.cpp`, which turned out not to, and the
experimental full-Skia bar, since removed).
**Done when** pictures match today's and late frames at 60, 120 and 165 Hz are no worse than the lab's.
**Fallback:** if an effect can't be moved cleanly, it gets the core's ordinary glass.

### Stage 4: motion (large, the riskiest)
One at a time: tile drags, dividers, the workspace swipe, the overview, minimize and restore into the bar icon,
dragging over the bar, extra monitors' previews. Springs already run in the core, so this is about what
*steers* them. The overview comes last, as it uses everything before it.
**Done when** the overview, preview and motion probes pass, a drag stays under the pointer with the interface
stopped, and you've tried it by hand and can't tell it from today's.
**Stop and talk** if the overview needs an answer every frame: then the core has to learn the overview itself,
which means more Rust than you may want.

### Stage 5: daily use on your account (small, then time)
A line in the session's settings picks the new way; taking it out brings back the old one at the next sign-in. Hot reload
becomes: start the new version beside the old one, hand over the stash, swap when it's ready. Test on hardware:
suspend, monitors plugged in and out, both GPUs, full-screen games, low memory.
**Done when** you've used it daily and stopped thinking about it, and `kill -9` on the interface is a blink.
**You now have crash isolation.** Decide here whether to go on.

### Stage 6: the core in its own account (large)
*As it was built: sections 15 and 16 (no keeper process; GDM or SDDM signs the core's account in once the person turns it on).*
A small **keeper** process (C++, root-owned, the core's account) takes what belongs to nobody in particular: the
login screen's needs, sign-in tokens and switching (`roles/user_switch.cpp`, 623 lines), what the lock needs, and
hardware the person's process can no longer open. The core still loads nothing.

- **Starting an interface.** `myshell-userswitchd` starts it as the person: a root-owned program with a clean
  environment, not through the person's own systemd files. Otherwise any program of theirs could put code into it.
  Other programs can't read its memory; they can kill it, and then it restarts.
- **Hardware.** Backlight, keyboard lights and monitors' DDC work today because the session has the seat. Each
  gets a keeper command that only the person on screen may use.
- **Permissions.** "The compositor's own account" in `users.rs` becomes "the person on screen" for the lock,
  clipboard managers, output power and input methods. Each one is reviewed; none is loosened.
- **X11.** There is one Xwayland today, in the core's account. Each person needs their own.
- **Boot.** GDM signs in the core's account automatically and is never seen. `userswitchd.cpp` writes
  `/etc/gdm/custom.conf`, but this machine uses `/etc/gdm3`: fixed here. Doing without GDM can come later.

**Done when** the machine boots to our own login screen, you sign in, and everything you use daily works.

### Stage 7: two people (medium)
Everyone's interface keeps running; the core listens to the one on screen, and the others' windows stay parked as
now. A switch: lock, check the password, move sound and camera, send the camera a device event, end programs that still
hold a device, show the other person's screen. Each interface reads its own person's files, so the account agent and its file mirror
aren't needed there (they stay for switching in a session started from GDM or SDDM: section 17).
**Done when** 100 switches in a row leave nothing behind, nobody off screen can hear, film, read the clipboard or
see a window of the other, and one person's crash isn't noticed by the other.
**Before starting:** the Bluetooth test.
What it looks like, and the order it is built in: section 16.

### Stage 8: take the old way out (medium)
The interface can no longer run inside the core: `interface=core` and the code that only served it go. What stays: the loader
itself, as the core's own side (`relay.cpp`) comes in through it, and both ways of starting: as you, from GDM or SDDM, with the
switching between users that has, and the display.
**Done when** there is one way to run the interface, every probe runs that way, and a sign-in with a broken interface still ends
in a usable desktop.
**Before starting:** weeks of daily use without going back to the old way. Steps, conditions, decisions: section 17.

### Stage 9: a core that comes back (large)
A core that crashes or hangs is replaced by a new one, and what can stay of the session stays: first the programs themselves, then the
windows of those that can connect again, then X11 programs (games). It doesn't need stage 8.
**Done when**, with the display on, a killed core brings back the login screen, and after the password a Qt 6 window, an X11 window and a
running terminal job are still there.
**Built:** steps 1 to 4: the watchdog, the session stays, Qt's windows come back to their places, a card opens the rest again. **Not yet:** X11 windows
and everything else the person really uses (step 5) and the real machine (step 6). Steps, limits, decisions: section 18.

## 4. Working on it while the shell keeps changing

- Merge each stage to `main` when it's done, switched off. A long-lived branch would drift from daily work.
- From stage 1 on, new plugin features follow the new rules; strict mode catches the ones that don't.
- From stage 2 on, probes run both ways, and a feature isn't finished until both pass.
- New Rust stays limited to: the socket (mostly written), shared buffers, following a pointer, two effects, per-person
  permissions. Policy stays in C++.
- Every stage is reversible until stage 6 changes accounts. Stage 6 ships with an undo script, tested first.

## 5. What it costs

- **Memory:** the lab's process took about 135 MB; the real interface will take more, for every person signed in.
- **Drawing:** 0.2-0.3 ms more a frame; it only showed at 165 Hz with a busy GPU.
- **Debugging:** two processes instead of one. In return a debugger can stop the interface without freezing the screen
  (the 1 s limit gets an off switch for that).
- **Not included:** updating the core itself without losing apps. What stage 9 keeps over a crash would help there too.

## 6. Decisions

| Decision | Needed by | Recommendation |
|---|---|---|
| Merge the prototype to `main`, switched off? | stage 0 | Yes, so it doesn't drift |
| Is a separate keeper process fine? | stage 6 | **Decided**: no new root process. What decides is in the core's side (`relay.cpp`, C++); `stillwater-person` runs as the person and only does as it is told; root keeps `myshell-userswitchd`, for what only root can do |
| Does each person get their own PipeWire? | stage 7 | Yes. Music and calls stop when you switch away |
| A program still filming at a switch | stage 7 | End it, after telling the person who is leaving. The alternative is refusing the switch |
| The interface of someone off screen | stage 7 | Keep it running; stop it only when memory is short |
| Who starts the display | stage 6 | **Decided**: the person, in Settings > Login screen. GDM or SDDM signs the core's account in. Until then the core and the interface are two programs of the person's own, the way it is as shipped |
| What others see of somebody's desktop on the login screen | stage 7 | **Decided**: left unlocked, the whole desktop, sharp; locked, their lock screen |
| Getting back into a desktop that was left unlocked | stage 7 | Taken from the decision above, to be confirmed: straight in. Unlocked is unlocked, as one person may keep two accounts (work and private). Super+L or the idle lock, which goes on for a parked desktop, asks for the password as ever |

## 7. Problems found on the way

Ticked off here as they are solved. "Where" is the code that has to change, or that shows the problem.

| # | Problem | Where | Solved in |
|---|---|---|---|
| 1 | Screen backlight, keyboard lights and monitors' DDC work only because the session has the seat. The person's process won't have it | `glue/brightness_glue.cpp`, `policy/keys.cpp`, `libs/display/display/ddc.cpp`, `libs/util/util/kbd_backlight.cpp` | **solved**, stage 7: the core asks logind for who is on screen (`msg backlight`); the monitors' control lines are given by root. Not on hardware yet |
| 2 | One Xwayland for everyone, started by the core as its own account: people would share X11, where any app can read the others' keys and windows | `start_xwayland_satellite` in `crates/compositor/src/main.rs` | **solved**, stage 6: `stillwater-person` starts theirs |
| 3 | A program that has the sound card or camera open keeps it after a switch, and goes on filming | seen with `two_accounts.sh` | **solved**: what still has a camera or the sound card 2 s after somebody else came is ended (`system/userswitch/devices.cpp`). Not said to its owner yet |
| 4 | PipeWire's camera part doesn't notice a changed access list. It looks again on a udev event of the camera or a logind session event; both work | PipeWire 1.6.8 `v4l2-udev.c`; `two_accounts.sh` | **solved**: each person's WirePlumber runs only while they have the devices, and looks at all of them as it starts |
| 5 | Any udev event of a device gives it back to the seat's account | `two_accounts.sh` | not needed: devices come from logind by a tag of our own (`xaccess-stillwater`), which any udev event gives again (stage 6) |
| 6 | Two WirePlumbers would both reach for Bluetooth headphones, we thought. The opposite: nobody on the display has a logind seat, and WirePlumber then leaves Bluetooth sound alone (`br-connection-unknown` on connecting) | the user's machine, 2026-12-24 | **Fixed**: the one who is away runs none (as 4); the one on screen gets `system/userswitch/person/wireplumber/`, which doesn't ask for a seat. To be confirmed with headphones |
| 7 | An interface started through the person's own systemd could be given foreign code (`LD_PRELOAD`, a changed unit) | `system/userswitch` | **solved**, stage 6: started inside their PAM session with that session's environment and nothing else, by a path only root writes |
| 8 | GDM's autologin is written to `/etc/gdm/custom.conf`; Ubuntu uses `/etc/gdm3` | `system/userswitch/userswitchd.cpp` | fixed (stage 6) |
| 9 | `data/myshell-display-account` still names the old `myshell` session and folders | that script | replaced by `stillwater-system-setup display` (stage 6); the old script goes with the old way |
| 10 | AppArmor keeps `unix_chkpwd` from reading accounts in `/run/userdb` (Ubuntu). Real accounts in `/etc/passwd` aren't affected | `two_accounts.sh` | worked around in the script |
| 11 | The core opens files the interface names by path: icons, wallpapers. In its own account it can't read a person's home, and shouldn't open any path a person's process names | `h_wallpaper_set`, `h_app_icon`, `render/icons.rs` | **solved**: the interface reads icons and wallpapers and sends a sealed copy in memory (`copyOf` in `process.cpp`, `handed` in `relay.cpp`). Not the open file, as at first (stage 6): opening `/proc/self/fd/N` is held to the file's own mode, so one that is 0600 stayed closed (the icons Chrome gives web apps). A path without a copy is refused in the core's own account |
| 12 | The core knows programs by `/proc/<pid>/exe`, which it may read only for its own account. In an account of its own it can't tell which program is asking to capture the screen or be the input method: both lists would stop working, or trust a name anyone can fake | `crates/compositor/src/users.rs` (`INPUT_TOOLS`, the capture list) | **solved**, stage 6: `stillwater-person`, which may, looks it up as it takes the connection; its word counts for that person's programs only. What has closed its `/proc` stays unknown |
| 13 | A window flying past a bar asks for its picture (`node_texture`) again for every frame. As a question that would be a round trip a frame | `ext/ext_bar.cpp`, `roles/glass_stills.cpp` | **solved**, stage 3: the picture is shared once, when it is taken (`node_share`) |
| 14 | Dragging a tile in the overview scans the screen with `space_at`, a pixel at a time: 76,000 calls in the probes | `dragGapAt` in `roles/tile_drag.cpp` | **solved**, stage 1: `Host::spaceAt` works it out from the strip the core tells of (`ms_now.strip`) |
| 15 | Nine probe scripts still call the old binary name `myshell-core`; `palette_ui.sh` can't run at all. `palette_controls.sh` fails 11 of its Chrome checks and `plugin_tidebar_popouts.sh` runs out of time, with today's code too. They are the safety net for every stage | `scripts/probe/` | **solved**, stage 1: repaired, and `scripts/probe/all.sh` runs every probe |
| 16 | A workspace is taken away only when empty. Today the interface and the core see the same windows at that moment. As two processes a window can open there just then: the core refuses, and the two number the workspaces differently from there on | `cleanupWorkspaces` in `roles/tiling.cpp`, `Wm::remove_workspace` | **solved**, stage 2: the core no longer refuses. A window that opened there goes to the workspace before, and the interface hears where it is |
| 17 | What is under the pointer is told with each pointer, button and scroll event. When something opens or closes under a pointer that rests, the interface knows at its next move. (Today's code asks only in those events, too) | `plugin_now_pointer` in `plugin/mod.rs` | not seen in stage 2: again after stage 5, if it shows |
| 18 | The interface hears of every key that goes past it, and every release: it needs to know that Super was tapped alone and that typing moved on. In a process of its own that sends all typing through a second program (the person's own) | `key` with `pressed` 3 and 0 in `plugin.h`; `onKeyPassed` in `policy/key_rules.cpp` | **solved**, stage 2: `relay.cpp` tells only modifiers by name, every other passing key as "a key" |
| 19 | A key's answer waits for what the key opened, a click's doesn't: a key typed within the few milliseconds after a click that opens a card still goes to the window | `key_rules.rs` | open: takes a key within a few ms of a click, or an interface that is slow. Before stage 6 (password cards) |
| 20 | An interface that hangs costs a second for each key a rule names, until it is ended | `NO_ANSWER` in `key_rules.rs` | **solved**, stage 2: silent for 3 s, it is killed and started again; its last rules stay, and a shortcut pressed meanwhile goes to the next one |
| 21 | Keys from a remote control session are known by a flag that holds only while the core handles them. A key that waits in the queue would have lost it, and could have typed into a password card | `State::remote.now` | **solved**, stage 1: the flag stays with the key |
| 22 | A few host functions still ask and wait (making a socket or a process, a window's picture for a screenshot, `request_json`). Only the interface waits, never the core, but each costs it a round trip | `isCall` in `plugin/split/wire.hpp` | fine as they are |
| 23 | Bars and popouts tell the core the shape of their glass while they paint. Unpainted, the glass covers the whole rectangle | `canvas_paint` in `libs/ui` | **solved**, stage 3, by itself |
| 24 | Code that asks `/proc/self/exe` or its own GPU time means the core and now finds the interface's process | `policy/shortcuts.cpp`, `glue/remote_desktop_glue.cpp`, `ipc/server.cpp` | fixed (stage 5): the process is installed beside the core (`besideCore`); the GPU time comes from the core (`ms_host.gpu_time`) |
| 25 | Text from the interface could end the core: a protocol error's message was used as a `printf` format, and a NUL in a keymap's name was a panic. Any plugin could do it, today too | `plugin/bridge.rs`, `plugin/abi.rs` | **solved**, stage 2, found by `hostile` |
| 26 | `two_accounts.sh` ran on the prototype, which is gone | git history, `497663b` | **solved**, stage 7, headless: the `often` part of `display.sh` (100 switches, two people, one account), with `people` for windows, keys, clipboard and crashes; sound and cameras: `system/userswitch/tests/daemon.sh`. Two real accounts: by hand, `display try` |
| 27 | What the interface shows costs the core graphics memory and time, without any limit: huge shadows filled the machine's memory within a second, and held every frame up for many | `render/blur.rs`, `render/shadow_cache.rs`, `render::snapshot` | **solved**, stage 3: limits in the core, and the relay ends an interface the core can't keep up with |
| 28 | The interface's process can fill graphics memory by itself: its own buffers count against no limit | `plugin/split/canvas.cpp` | open. Stage 6: the root helper starts it in a group with a limit on device memory, where the kernel's driver has one |
| 29 | Leaving painted a freed plugin: the process's last commit, after `unload()`, still painted canvases that were due and called into the plugin just freed: it crashed at a reload or the session's end, and what it said last was lost. It draws nothing after `unload()`. | `plugin/split/process.cpp`, `leave()` | fixed |
| 30 | Compiling a plugin looked like a hang: `pkg enable` compiles before it answers, longer than 3 s on a busy machine, and the process was killed for it. The relay gives that one command 30 s. Settings turns plugins on through the file, compiled on another thread. | `plugin/split/relay.cpp`, `compiling` | fixed |
| 31 | `msg axis` told nobody: the test command called `ms_module.axis`, which is asked by `ask` now. It goes the way of a real scroll. Real scrolls were never affected. | `crates/compositor/src/ipc.rs` | fixed |
| 32 | The bar's first frame after a restart lacks the battery: the system's readings come from threads a moment after the bar draws, so its status block is a row shorter for a frame and the middle block shifts: 0.8 to 2.4 % of the pixels `split.sh` compares (its limit is 2), so the crash part fails now and then. Fixed: the last readings are in the stash (`status`), the services start from them (`UiService::seed`). Left: a frame with both bars' faint shadows. | `interface.cpp`, `services/ui_service.hpp` | fixed (stage 4) |
| 33 | A build that doesn't load ended the running interface first, and an update replaced the program a restart would start: one half new, the other old. The new one now loads beside the old one, which goes only then; the program is kept open as it was at sign-in, and both sides compare what they were built from (`kBuild`) | `plugin/split/relay.cpp`, `wire.hpp` | fixed (stage 5) |
| 34 | The interface's process ran at normal priority under an urgent core | `plugin/split/process.cpp`, `hurry()` | fixed (stage 5): it asks rtkit for the core's |
| 35 | At sign-in the desktop shows its built-in background for about half a second, until the interface is up. In the core it was loaded before the first frame | `relay.cpp`, first start | open: look at it on the real screen; the core could hold its first frame |
| 36 | An update could leave a dead entry (a zombie) under the core until sign-out: the relay that goes cleared up only its current process, not the new build it had started and dropped | `relay.cpp`, `unload()` | fixed (stage 5), checked by `split_session.sh` (`update`: only one is left) |
| 37 | A window that draws anew while it grows back: its glass is pictured again a little later than in the core. A page jumping every 250 ms was caught in between in 2 to 5 of about 20 pictures, 1 to 2 in the core, so `plugin_maclike:flight redraw` (at most 3) fails now and then with `SPLIT=1` | `roles/glass_stills.cpp` over the relay | open: small; see whether it shows on the real screen |
| 38 | Two desktops of one account at once share a runtime folder, a systemd manager and a D-Bus, and end each other | `userswitchd.cpp`, `desktopElsewhere` | **solved**, stage 6: signing in on the display is refused while they have a desktop elsewhere (GDM's), and says so |
| 39 | Closing a second session of somebody would have stopped `myshell-session.target` and removed `myshell-wm.sock` in the first one | `userswitchd.cpp`, `LOGOUT` | **solved**, stage 6: only what was started here is ended |
| 40 | Devices without a seat need systemd 260 (`XDG_SESSION_EXTRA_DEVICE_ACCESS`). With an older one: no sound card, camera or gamepad on the display | `userswitchd.cpp`, `72-stillwater-person.rules` | mostly gone: the devices are given by root with access lists (`74-stillwater-person.rules`), systemd 260 or not; only the render node is asked of logind |
| 41 | On Fedora the session would start in the helper's SELinux domain, not the person's: `myshell-switch` has no `pam_selinux` | `myshell-switch.pam` | open: before `display on` on Fedora |
| 42 | xwayland-satellite ends with a panic of its own when the display goes; it only looks bad in a log | xwayland-satellite 0.8.3 | not ours |
| 43 | Started by GDM or SDDM the core's session has no `InaccessiblePaths`: homes are closed to it only by their own permissions (0750 or 0700 on every distribution we install on; an older account may have 0755) | `system/display/stillwater-display` | open: `display on` could say so |
| 44 | With the display on there is no way to another desktop (GNOME, Plasma): GDM's list doesn't show | the login screen's power menu | open: `display off` and a restart for now |
| 45 | The core's account has a session on the screen, so its own PipeWire would have held the sound card and Bluetooth headphones of whoever is signed in | `display_ready` in `system/setup.sh` | **solved**: masked for that account |
| 46 | A probe's `pkill` of `myshell-autocorrect` (by account) ended the live session's too, and with the interface apart it came late and hit the next one started | `policy/languages.cpp`, `scripts/headless-shell.sh` | **solved** for the probes: `pkill`/`pgrep` there see only their own run. The split display has the same rule by account, which is right there |
| 47 | The probes took `MYSHELL_NO_SHELL` from the live session they were started in: started from elsewhere there was no bar, and 34 failed | `scripts/headless-shell.sh` | **solved**: it sets it |
| 48 | `plugin_tidebar` ("at rest nothing is painted", "permission taken back") fails now and then on a busy machine, both ways | the probe | open: not the split's |
| 49 | The keyboard's light went out as somebody else signed in: each account sets it to what it last had (0 for a new one). It is the machine's, not a person's; so is the screen's brightness | `kbd_idle.cpp`, `data/kbd-backlight` | **solved**: whoever comes takes the lights as they are; who leaves puts them back up (`coming_going.cpp`; test: `scripts/probe/person_lights.sh`) |
| 50 | A clipboard manager left running by who is away could read, and replace, what the one on screen copies; the window list told it their windows' titles | smithay's data control, `foreign_toplevel_list` | **solved**, stage 7: both are only for whose desk is on screen (`users::sees_screen`) |
| 51 | The clipboard is emptied at every switch: coming back, what you had copied is gone (the history has it) | `owner_arrived` in `users.rs` | open: kept with the desk, later |
| 52 | The login screen is a program that always waits behind: memory for as long as the computer runs | `stillwater-lock --greeter` | open: to be measured with step 3 |
| 53 | The monitors' arrangement is the machine's, set by whoever is on screen, but each person's settings remember one of their own | `monitors.json` | open: step 3 |
| 54 | A program of who is away that waits for idleness hears of the input of who is on screen (when, not what) | ext-idle-notify | open |
| 55 | Descriptions of a person's own protocols stay in the core's memory when they sign out: a few KB each time | `bridge.rs` | open: small |
| 56 | An interface isn't told that it is away: its idle timer rolls the keyboard's light down while somebody else types, and what else it does to the machine (screen brightness, media keys' OSD, the idle programs of its session) would happen too | `kbd_idle.cpp`, `brightness_glue.cpp`, `data/stillwater-session` | **solved**: `desk_shown` reaches the interface; its idle timer stops, the light scripts and the idle suspend do nothing for who is away, nor does `wlopm` |
| 57 | A gamepad (or another raw HID device) that a program of who is away holds open goes on being read by it: only sound and cameras are ended | `devices.cpp` | open: the core could take evdev ones back; hidraw can't be |
| 58 | The login screen doesn't turn the screen off, nor suspend, when nobody is there | `stillwater-lock --greeter` | open: step 3 |
| 59 | Adaptive brightness writes the panel itself, which only a udev rule allows (the Chromebook's): elsewhere it does nothing, with one person too | `adaptive_brightness.cpp` | as before |
| 60 | An interface that shows a lot of overlapping glass froze the core (seen in one run of five of `ONLY=big scripts/probe/split.sh`; possible without the split too): glasses that share one blur each gave its working textures back to the pool, which then handed one out twice, and a pass that reads the texture it draws into waits for itself | `LiveBlur::view` in `render/blur.rs` | **Fixed**: only the group's own blur has them, and the pool refuses a texture it has. `STILLWATER_HOSTILE_SEED=3` was one that froze |
| 61 | The apps and root's services were installed by two scripts, so an app could ask a daemon that didn't know the question yet (app storage: `unknown request`, nothing saved) | `system/services-current.sh` | **Fixed**: `./install.sh` brings every root service that is on the machine up to date with the rest |
| 62 | Plugins' bars and widgets couldn't save anything once saved values were encrypted: the storage daemon knew stillwater-app and Files only, and the interface's process, whose code comes from the core's side, had nothing to prove itself with | `prove()` in `plugin/split/process.cpp`, docs/storage.md "Saved values, and the interface" | **Fixed**: a pass for keys only, kept only while it runs root's installed interface layer. In the core (`interface=core`) plugins still can't save |
| 63 | A process with a storage pass (Files, `stillwater-app`, now the interface) can be made to load a library of the person's: mpv's ALSA output reads `~/.asoundrc`, which may name one. Only where neither PipeWire nor PulseAudio answers, and any program of theirs could write that file | `libs/video`, `tools/app-host/media.cpp` | open: older than the split; not tried out |
| 64 | `display try` left an empty screen that took no keys (on the user's machine, 2026-12-24): the start script asked whether it could *read* the interface program, which is closed to readers since problem 62, and ended; the terminal had been switched to it already and nothing switched back. The tests' files are their own account's, which may read them | `system/display`, `system/setup.sh` | **Fixed**: programs are only run; `try` and `on` ask as the display's account before the screen changes; `try` waits to see it stay up; a display that ends for good gives the screen back (`stillwater-display-back.service`). `tests/setup.sh` has files as install.sh leaves them |
| 65 | GDM's new login screen took no keys or mouse after the terminal was switched away and back while it was starting (same evening: `Spurious call to meta_seat_native_reclaim_devices`); Ctrl+Alt+F-keys go with it | GNOME's, from its log; not reproduced | open: not ours. Back to a running session is its own terminal (`try` says which), not GDM's |
| 66 | A person's session had no login shell's environment (GDM gives one): no snaps (Firefox, App Center), nothing `/etc/profile.d` or their own profile sets | `data/stillwater-session`; the user's machine, 2026-12-24 | **Fixed**: with `--person` it goes through their login shell once |
| 67 | USB disks asked for a password: without a seat udisks asks polkit for its `...-other-seat` actions | same evening | **Fixed, not yet seen on hardware** (the disks were still mounted from before): `myshell-polkit-rules` takes them as the plain ones, for who is on screen only. Test: `system/userswitch/tests/polkit.sh` |
| 68 | The login screen, which takes everybody's password, reads a file each person's interface wrote (their theme) with our own C++ readers | `tools/lock` `wearLook`, `util/login_look.*` | accepted: text of a limited size, parts by fixed names only, never read in the core; the package runs in the shut-off view. A reader's bug would still be one before sign-in |
| 69 | A disk one person mounted stays mounted after they sign out, and is theirs: the next one can't open it (as with GDM) | udisks | open |
| 70 | `plugin_lock.sh`'s `install` part fails where Backlit is preinstalled at the same version: the installer refuses it, as it should | the probe | open: the test's |
| 71 | Somebody who isn't signed in has the built-in lock screen in their colours on their card, also when theirs is a plugin's: a view for each card would be a process for each | `tools/lock/main.cpp`, `miniFor` | accepted |
| 72 | A desktop left unlocked shows on its card to whoever stands there, windows hidden from captures too. They could open it as well: unlocked is unlocked, and the idle lock goes on | `desk_pictures.rs` | as decided |
| 73 | Behind the page an app gets frame callbacks four times a second, behind somebody's desktop none: a video there stands still in its window (its sound goes, as root moves the sound card) | `desk_pictures.rs` | accepted |
| 74 | A sign-in whose interface never came up is followed by one in the old way. Without the old way nothing is left to fall back on: windows would open and tile, with no bar, launcher or shortcuts | `data/stillwater-session` (the mark), `relay.cpp` | open: stage 8, step 1 |
| 75 | A hung core left only the power button (the user's machine, 2026-12-24, 20:28: a lock taken twice at the first EGL window; docs/frames-plan.md) | `crates/compositor/src/watchdog.rs` | **Fixed**: ended after 15 s, with where it stood in `stuck.log`. The apps still go with it: stage 9 |
| 76 | `scripts/probe/display.sh`, started from a terminal of a running session, asked that session's core instead of its own (`MYSHELL_CORE_SOCKET`): made-up keys are refused there, but its `quit` would have ended the session | the scripts that start a core themselves | **Fixed**: they forget the variable |
| 77 | One input method slot for the whole screen: the first person's autocorrect was told what the second one typed, and the second one had none (theirs was turned away and ended). Who was away could also make keys with a virtual keyboard | `on_input_method`, `input_methods_trade` in `protocols.rs`; `input_method/`, `text_input/` in `vendor/smithay` | **Fixed**: a slot for each person, traded with the desk. Test: `ONLY=typing scripts/probe/display.sh` |
| 78 | A count of workspaces the core had sent before it heard of the interface's latest inserts cut the interface's list of them short: numbered workspaces lost their number, windows went next door. Any insert that met an update on its way could do it, with the interface in a process of its own | `syncWorkspaceUids` in `ipc/windows_json.cpp` | **Fixed**: its own changes are known when they are told back. Test: `ONLY=places scripts/probe/display.sh` |
| 79 | A window that isn't placed in time (100 ms; the interface busy) opens on the shown workspace, and changes from then arrive after it was placed: they name the old workspace | `comebackMoving` | **Fixed** for windows that come back. One placed by a rule while the interface is that busy may still land wrong |
| 80 | A Qt program that connects again to a core that is just ending crashes in Qt (`wl_shm` it was never told of) | `P_TAKEN` in `plugin/split/person.cpp` | **Fixed** on the display: the connection goes to the next core. Test: `ONLY=again` |
| 81 | A window whose app id arrives only after it was placed was recognised but left where it was (once in five runs of `places`) | `comebackWindow` in `glue/comeback_glue.cpp` | **Fixed**: it is placed again |
| 82 | What is started from a program behind the go-between (a terminal in VS Code, a file opened in Files) goes through it as well. A Flatpak started so wasn't seen as sandboxed by the core | `brief()` in `crates/between/src/tables.rs` | **Fixed**: the go-between passes the sandbox protocol on, so the Flatpak gets a socket of the core's own. It ends with the core, as Flatpaks do |
| 83 | A program that something else starts isn't put behind it: a link that opens Chrome (`xdg-open`), a command in a terminal | `Interface::keptCommand` | open |
| 84 | What the interface had started in the last second before its core went (a sign-in, then a crash at once) was started a second time by the next one: a second Files, and `settingsd` over and over until it was given up | `keep()` in `plugin/split/relay.cpp`, `onProcessOpen` in `policy/supervisor.cpp` | **Fixed**: said to `stillwater-person` as soon as it runs. Test: `ONLY=session scripts/probe/display.sh` |

## 8. Stage 0: what was counted

`scripts/probe/split_count.sh` runs other probes with a counter between the core and the real interface
(`plugin/split/count.cpp`; neither side is changed). `plugin/split/abi.def` lists all 205 functions and callbacks
with their treatment, and the counter doesn't compile if one is missing.

| Probe | Busiest frame | 99% of frames under | Mostly |
|---|---|---|---|
| Overview with extra monitors | 125 messages, 15 KB | 34 | placing nodes |
| Tidebar's window motion | 102, 12 KB | 26 | nodes and windows |
| Tile drags | 97, 10 KB | 45 | nodes and windows |
| Mac-like dock, windows flying past | 95, 13 KB | 47 | nodes |
| Swipes between workspaces, into the overview | 72, 8 KB | 29 | nodes and windows |
| Volume and brightness | 60 | 60 (few frames) | nodes |
| Tidebar's popouts, launcher, menus | 51 | 23 | nodes |
| Palette, app controls | 45 | 27 | nodes and windows |

A "frame" is 1/60 s that had any message; bytes are without headers. Headless, several sessions at a time.

- **The socket is enough.** No shared memory for messages. Pictures still go in shared buffers.
- **Most answers aren't used.** 97 functions return something, but `node_set`, for example, has 275 call sites and none
  looks. About half of the 97 have a call site that uses the answer, most of them fewer than five.
- **What the core gains:** today one call into the interface can hold the whole screen for 0.15-0.3 s (painting
  everything after a start, some timers). In a process of its own none of that holds the core.

## 9. Stage 1, first half: no more questions

The interface still runs inside the core, but it no longer waits for an answer, apart from pixels, drawing and motion
(stages 3 and 4) and the keeper's two (stage 6).

- **One-way calls return nothing.** Over 50 functions of the C++ `Host` class now return `void`, so the compiler, not a log,
  finds a caller that looks at an answer. There were 36, in nearly 100,000 lines. Most only wanted to know whether the core was new
  enough, which `canX()` says without asking.
- **The interface picks its handles** (`ms_host.handle_next`): above 2^52, only going up, so an old version's number never
  comes back. If the core can't make the thing, it says a little later that it's gone.
- **It reads what holds now** from one record, `ms_now` in `plugin.h`: locked, idle, who is on screen, what is under the
  pointer, the key's character, the strip. The core brings it up to date before every call into the interface. In a process
  of its own the same record is filled from the core's messages.
- A window's event also carries its sandbox, its identifier and its smallest size.
- An interface built like this still runs on an older core (it asks, as before): an install changes the interface at once
  and the core at the next sign-in.

## 10. Stage 1, second half: the core no longer waits either

Nine callbacks used to decide something by what they returned. Now nothing is returned: the core knows ahead, or gets the
answer as a call of its own and goes on with other things meanwhile.

- **Keys** (`key_rules.rs`, `policy/key_rules.cpp`). The interface says which keys it may want: its bindings, and every key
  while a popout, a card or the palette is open. Any other key goes to the window at once. A key that is named goes to the
  interface, and until its answer comes the keys after it wait in a queue. That gives typing right after a shortcut for
  free: `Super+Ctrl+P` and then `sett` lands in the palette even when every answer takes 200 ms. A rule may name too much
  (the interface then says no), never too little.
- **Swipes and scrolls** (`ms_host.input_rules`). Swipes of three and four fingers are the interface's. It is asked about a
  scroll only over its own nodes, or while something of its own is open.
- **Moving, resizing, decorations, closing, activations** (`asks.rs`). One question, `ask`, with a number; `answer` brings the
  number back. What holds in between is written at the top of `asks.rs`.
- **Drags** (`dnd_at`, `dnd_accept`). The interface says what it makes of a drag over a node, and that holds until it says
  otherwise.
- **No answer for a second is a no**, except for a key: that is dropped, as it may have been meant for a password card.

Two switches for test sessions: `STILLWATER_KEY_CHECK=1` asks about every key and scroll and logs one that was taken without
a rule naming it. `STILLWATER_KEY_LATE=200` and `STILLWATER_ASK_LATE=200` hold the answers back, as a slow process would.
`scripts/probe/key_rules.sh` runs all three.

## 11. Stage 2: the real interface in its own process

It runs, without its own drawing: `SPLIT=1 scripts/headless-shell.sh -p <interface .so> ...`. Off unless asked for.

**How it is built.** The core didn't need to learn a second way to load an interface. It loads a small plugin instead, the
**relay** (`plugin/split/relay.cpp`), which starts the process (`process.cpp`). The process loads the same
`libstillwater-interface.so` as ever and gives it an `ms_host` that sends messages (`wire.hpp`). Both sides are C++ and are
made from the list in `abi.def`, so a new ABI function needs a line there and usually nothing else. The core gained four
functions for it (`replay`, `window_hold` / `window_placed`, `command_answer`).

**The rules.**
- What the interface asks for is collected and done by the core all at once, never half of it.
- The core never waits. A new window's first size waits 100 ms at most for the interface.
- It is killed and started again when it dies, says nonsense, or is silent for 3 s with something to answer. After three deaths
  in 15 s it is left alone for 5 s.
- The core keeps its sockets, its Wayland objects, its children, its key rules and its stash, and tells the next one everything.
  The stash is now sent as things change, not only at a planned reload.
- A new build is taken as before. One that doesn't come up gives way to the last that did.

**Measured** (headless): up in 0.15 to 0.3 s after a `kill -9`. The tiles don't move meanwhile, typing goes on, and a shortcut
pressed in between is done by the next one.

**Tested.** `scripts/probe/split.sh`: killed, hanging, reloaded, a broken build, behind the lock, and a process that says wild
things in its place (`hostile.cpp`: random values, changed bytes, no end). The tiling, keys, game, reserved workspaces, lock,
capture and monitor probes also pass with `SPLIT=1`, but for checks that need a painted popout.

## 12. Stage 3: drawing

The process draws everything the interface shows, and the pictures are the same, pixel for pixel, as when it draws inside the
core (`scripts/probe/split_drawing.sh`: bar, launcher, palette, popouts, notifications).

**How.** The process has a graphics context of its own (`plugin/split/canvas.*`). Each canvas has up to three buffers in graphics
memory, shared with the core (`crates/compositor/src/plugin/outer.rs`). A finished picture is sent with a fence, a marker for
when the GPU is done. The relay holds what came with the picture until then, so the core never waits for a drawing. The
interface itself didn't change: its canvas functions are answered in the process.

- **A window's picture** (for one that folds into the bar) is shared once, when it is taken (`node_share`).
- **After a crash** the last picture stays until the next process has drawn. One frame shows both, which changes the bar's edge
  faintly. A card that had the keyboard to itself (a password's) goes at once: what is typed then goes elsewhere.
- **Time for a frame** (headless, with another session beside it): 3 to 3.5 ms on average; of 480 pictures, 15 to 26 took over
  8.3 ms and 5 over 16.7 ms. To be measured again on the real screen in stage 5.

**Too much of it.** Graphics memory counts against no process, and a driver that runs out of it takes the machine's. A wild
interface could make the core fill 8 GB in a second by naming huge rectangles, and it did: it took this machine's memory in a
test. The core has limits of its own now (`render/blur.rs`): the size of one texture, 2 GiB in all, how much is drawn for effects
in a frame. An effect past them is left out. A window isn't told a size over twice the screen's. If the core still can't keep up,
the relay ends the interface. Test: `ONLY=big scripts/probe/split.sh`.

**Not as before.**
- A question to the core in the middle of a batch ends the batch early, so a frame could show half of one. Not seen.

## 13. Stage 4: motion

**What is dragged follows the pointer** (`ms_host.node_follow`): before a node's rectangle the interface says which pointer
position it worked it out for. The core adds what the pointer has moved since, and moves the node along by itself until the
grab ends. With an interface that is late, or stopped, the card stays under the pointer; one that keeps up changes nothing.

- [x] Tile drags, also in the overview and over the bar: the carried card (`roles/tile_drag.cpp`). Test: `split.sh`, part `drag`.
- [x] Floating windows (`roles/pip.cpp`): the same for a window's own rectangle. Test: `split.sh`, part `float`.

**Swipes** (`ms_host.camera_follow`): the interface says how far the fingers had come and how much a pixel of theirs moves or
zooms the view, within which ends; the core goes on from there. Lifted, it waits 400 ms for the interface's decision, then
settles on the nearest workspace at 1:1 by itself.

- [x] Along the strip (`scrollBy`) and into the overview (`overviewSwipeCamera`). Test: `split.sh`, part `swipe`.

**The overview needs no answer per frame.** The core moves and zooms everything in it. The interface fades what it adds (tints,
labels) with the zoom, a frame late if it is late. Its backdrop is now put up before the zoom starts.

**What stays the interface's, on purpose:**

- What a drop would do (outlines): a decision, late if the interface is. The card itself isn't.
- Dividers between tiles: they snap to neighbours and stop at the windows' own minimum sizes, so the core would have to know the
  tiling. The two apps have to draw every new size as well, which takes longer than the message does.
- Minimize and restore: one message starts them, then the core's springs run them. Those drawn by a bar or as a drop are
  the interface's drawing: stopped with it. Killed on the way, the window ends up where it was going. Test: `split.sh`, part `flight`.

- [x] The bar's first frame after a restart (problem 32).

On a machine with 15 GB: at most four headless sessions at once, and never beside a build (`split.sh` starts one per part).

- [ ] The user has tried it by hand (dragging, swiping, the overview) and can't tell it from today's.

## 14. Stage 5: daily use

Installed with everything else, and since 2026-12-24 the way it runs as shipped: `bin/stillwater-interface` (the process) and
`lib/stillwater/libstillwater-relay.so` (the core's side).

- **Off:** a line `interface=core` in `~/.config/stillwater/core-session.conf`, then sign out and in. **On:** take the line out. (Until stage 8.)
- **Which way it runs:** `stillwater-core msg plugin status` has a line `interface: up` when it is apart; the first lines of
  `~/.local/state/stillwater-core/session.log` say it too.
- **It can't lock you out.** A mark is made at sign-in and taken away once the interface has been up for 20 s. A sign-in that
  finds one uses the old way, says so in the log, and the one after tries again. (Signing out within 20 s has the same effect.)
- **Updates** while the session runs: the new version loads beside the old one and takes over; one that doesn't load is dropped,
  and the log says so. No app or service ends.

Tests: `split.sh` (part `reload`: a broken build, then a good one); `split_session.sh`, the installed session from a staged
install: start, crash, update, the mark, missing files, off.

Only you can try these, on the real screen:

- [ ] Dragging, floating windows, swiping, the overview: can't be told from before (stage 4's open box)
- [ ] `pkill -9 -x sw-interface` is a blink, and no app is lost
- [ ] Suspend and resume; the lock screen
- [ ] A monitor plugged in and out, also while asleep
- [ ] Both GPUs: a monitor on the second one
- [x] A game: Hogwarts Legacy through Lutris, 2026-12-24, works (it ended when the machine ran out of memory: the probes were
  running beside it, not the session's doing)
- [ ] Many apps open, little memory left
- [ ] The first half second after sign-in (problem 35)
- [ ] A week without thinking about it

## 15. Stage 6: the core as the display manager

The core runs as an account of its own (`stillwater`: no login, no password, nobody's files), shows the login screen, and
each person who signs in gets a session that is theirs alone. One person at a time: the next one signs in after the first has signed
out. Switching with both signed in is stage 7.

Who does what:

| | Runs as | Does |
|---|---|---|
| the core, with `relay.cpp` in it | `stillwater` | the screen, the input, the login screen (`stillwater-lock --greeter`), who may sign in, the interface's packets. Reads no home folder (`InaccessiblePaths`) |
| `myshell-userswitchd` | root | passwords (PAM), the person's logind session, starting their process in it. As before, with one more request, `PERSON` |
| `stillwater-person` | the person | starts their interface (again after a crash, without root), programs and Xwayland; takes their connections and hands them on. Loads nothing, decides nothing |
| the interface, and every program | the person | as ever: to them the session looks like today's |

Signing in: the login screen has the password checked (`UNLOCK`, which answers with a token) and says so to the core's side, which asks for
`PERSON <name> <token>`. Root starts `stillwater-session --person` inside their PAM session, with one end of a socket at descriptor 3, and
sends the core the other. The script sets up what it always did and becomes `stillwater-person`. The desktop is built behind the login
screen, which goes once it is drawn (8 s at most). Signing out, their process ending, or the core ending: all of theirs ends.

- **Their devices** (sound, camera, gamepads, the GPU) are given by root with access lists as they come on screen (`system/userswitch/devices.cpp`, `74-stillwater-person.rules`),
  for as long as it lasts, plugged in later too. Their PipeWire is their own.
- **The core never waits** for root or the person's process; each is answered later or not at all.
- **An update** of the core's side takes over in place, with the person signed in.

Who turns it on, and how it then starts: section 16. Trying it, beside GDM (after `./install.sh` and `system/install.sh userswitch display`):

    sudo /usr/local/libexec/stillwater/stillwater-system-setup display try    # on virtual terminal 8; Ctrl+Alt+F8 there, F2 back
    sudo /usr/local/libexec/stillwater/stillwater-system-setup display off    # as before
    sudo /usr/local/libexec/stillwater/stillwater-system-setup display on     # later: from the next start (section 16)

Whoever has a desktop in GDM's session can't sign in there too: use another account, or sign out first. Logs: `journalctl -u
stillwater-display -u myshell-userswitch`, and the person's own `~/.local/state/stillwater-core/session.log`.

Tests: `scripts/probe/display.sh` (headless, one account playing three: signing in and out, a second person, each part killed, an update,
the installed session script); `system/userswitch/tests/daemon.sh` (the real root helper: who may ask for what);
`system/display/tests/setup.sh` (`try`, `on`, and that `off` leaves everything as it was).

Only you can try these:

- [x] `display try`: the login screen comes up on the monitor, and Ctrl+Alt+F2 and F8 go back and forth (2026-12-24, on the user's machine)
- [ ] Signing in: sound, a camera, a browser, an X11 program, a game
- [ ] Super+L and the password; suspend and resume
- [ ] Signing out and in as somebody else
- [ ] `pkill -9 -x sw-interface` in there is a blink
- [ ] `display off`: all as before

## 16. The person's side: turning it on, and switching

### Turning it on (built)

**As shipped** the login manager signs you in and two programs run as you: the core, and the interface in a process of its own (section 14).
`interface=core` in `~/.config/stillwater/core-session.conf` puts it back into the core.

**Settings > Privacy & security > Login screen** says how it is now, what turning it on does to the computer, and types the command into
the terminal in the page. Nothing runs until Enter is pressed there. The lock screen page's "Signing in" is gone.

`display on` changes three things, and `display off` takes out exactly those, whatever else was edited since:

- the login manager's own file (`/etc/gdm3/custom.conf`, `/etc/gdm/custom.conf` or `/etc/sddm.conf`): its automatic sign-in is
  the account `stillwater`; a setting of yours for the same thing is kept beside it, marked
- a session entry, `stillwater-display`, which login lists don't show
- for GDM, which session that account has (AccountsService)

GDM or SDDM stays the machine's display manager. If the core crashes it is started again, and after five times in a minute the session
ends and their own login screen comes. With any other login manager `on` refuses and changes nothing. `try` needs none of this.

Tests: `system/display/tests/setup.sh`, `scripts/probe/settings_signin.sh`.

- [ ] A real start with GDM: no flash of its login screen, no console from the boot splash
- [ ] The same with SDDM
- [ ] `display off`, restart: GDM as before

### Switching (stage 7)

Two screens, which look like one:

| | Whose | Shows |
|---|---|---|
| **A person's lock screen** | theirs, drawn by a program of theirs, with the look they chose | as today, and a "Switch" button |
| **The people page** | the core's | everybody on this computer; who is signed in has a small picture of their screen: their lock screen, or their whole desktop, sharp, if they left it unlocked. Who isn't has their login screen, from what they left last time |

The people page opens over a lock screen as a page of it: in that person's colours and roundness, and Back returns to it. At the start of the
computer it is the first thing there is. Choosing somebody opens *their* lock screen, where their password goes; a desktop left unlocked opens straight away. So a password is only ever
typed into a screen of its owner's or the core's.

**The pictures come from the core, not from a shared folder.** It draws everybody's windows already and so has each person's screen, on or
off. A folder that every session writes to would need rules on who may read it, could hold a faked picture, and would always be a little
old. This way:

- nothing of a person's screen is ever in a file, or in another person's process. The login screen names a rectangle and the core
  fills it, as it does for the overview's monitor previews
- **they can be live**: a parked desktop drawn small, a few times a second, costs little. Opening one grows it to full screen, which is the
  seamless switch. Only drawing goes on: input, sound and camera stay with who is on screen

**Before somebody has signed in** the login screen is the same lock screen program as after, run by the core's account (`stillwater-lock
--greeter`, as now), given that person's theme. Nothing else is supplied, and there is no second login screen to write:

- **What is handed over:** the person's theme settings and which lock screen they chose (`lock_screen.conf`). The built-in one (Horizon, C++)
  draws itself from the theme alone. Their interface sends both over the connection it has with the core, at sign-in and on a change; the
  core keeps the last ones in its own folder (`/var/lib/stillwater-display/people/<uid>`), limited in size, used for nobody else
- **A lock screen from a plugin runs here too**, as it does today: in `stillwater-lock-view`, a process of its own, never in the core or the lock. The
  lock keeps the password; a view that crashes, hangs or is late gives way to Horizon
- **Its package** lies in the person's home, which the core's account can't read: the interface hands over the package as an open file, and
  the core keeps a copy beside the theme, checked as at an install. One that is preinstalled is only named
- **One thing to add:** before sign-in the view runs as the core's account, so what holds it must not be the WASM sandbox alone: it is
  also shut off by the kernel (no files, no network, no other programs: Landlock and seccomp) before it loads the plugin
- Somebody who has never signed in gets the look as shipped

**Once signed in**, the lock screen is a process of the person's own, as today, and the core only shows it.

**How the core holds several people.** One `PluginHost` (the object with everything a plugin has made: its handles, sockets, protocol objects,
timers, and what it was last told) became one per account, traded with the account's windows when somebody else comes on screen:

- **A desk** is what is traded: the windows and workspaces (as before, `wm::Parked`), the plugin host, its scene nodes, its lock, its key and input
  rules, and what it set for the screen (wallpaper, night light, keyboard layout, effects)
- **Each person has a relay of their own**, the same library started once more, with their interface behind it. One relay crashing its
  interface, or being told everything again, is nothing to the others
- **Away, an interface runs on.** A message, a timer or a program's end reaches it with its own desk put in place for that moment, so what it
  does lands there and never on the screen of who is on it. Nothing of it is drawn, no key or pointer reaches it
- **Coming back** it hears only what changed since: the record of what it was last told is part of the desk
- **The login screen, and the people page, are the core's own desk**: locked for good, by `stillwater-lock --greeter`. To switch is to show a
  desk, nothing else. A lock is a desk's, so one person's says nothing about another's

Order of work, each step tested before the next:

1. [x] The core's side holds several people: `PERSON` for each, one on screen, the others' windows parked, their interfaces running without
   drawing. A crash of one isn't noticed by the other. (`crates/compositor/src/desks.rs`, `relay.cpp`; test: the `people` part of
   `scripts/probe/display.sh`. Nothing in the interface leads there yet: `msg plugin show NAME|login`, as the core's account)
2. [x] Switching by name from the lock screen, without pictures: lock, password, devices and sound moved, programs still holding a camera ended
   (problems 3, 4, 6). "Switch user" is a button of the lock screen, an action for plugins' (`switch-user`), in the palette's Session group and on the power menu; Backlit clock has it beside its power button. The login
   screen asks nothing of somebody signed in: their own lock does, or their desktop is open. Test: the `switch` part of `display.sh`,
   `person_lights.sh`, `system/userswitch/tests/daemon.sh`. On hardware: to do
3. [x] Each person's theme and choice of lock screen handed over and kept, and the login screen started with them. `glue/login_look_glue.cpp` makes one
   file of it (`util/login_look.hpp`) in sealed memory; the relay keeps it unread in `/var/lib/stillwater-display/people/<uid>` (`keepLook`); the lock lays it out as
   a small home folder and takes it for its account's (`wearLook`), so everything that reads a setting reads theirs. A plugin's lock screen
   runs with that as `$HOME`, after `tools/lock-view/confine.cpp` (Landlock, seccomp) has shut it off. Tests: the `looks` part of `display.sh`,
   `login_look_test`, `confine_test`
   - [x] The people page. The login screen draws it (`drawPage` in `tools/lock/main.cpp`, `--people`): everybody's card, those who aren't in as their
     login screen, small. For the others it tells its relay where the cards are (`PICTURES`), which puts a node there that shows a desk
     (`ms_host.node_desk`), and the core draws that desk into it (`crates/compositor/src/desk_pictures.rs`): composed as for the screen, so a locked one is
     its lock and nothing else. Only the core's own desk can have such a node. The login screen's process gets none of it, nor can it ask what is on it
4. [x] Live, and growing: a desk on a card is drawn again when something on it changed, four times a second at most, and its programs draw on at that
   pace. The page at rest costs about 1 % of a CPU. Somebody signed in who is chosen grows from their card into the screen, and then is the screen; going to the page
   from a desk is the same backwards. Test: the `page` part of `display.sh` looks at eight frames of each
5. [x] 100 switches in a row, headless: the `often` part. Descriptors, threads, programs and memory as after the first twenty

## 17. Stage 8: taking the old way out

Not started. Today the interface can run in two ways: in a process of its own (as shipped), or inside the core (`interface=core`, or by itself after a
sign-in where the process didn't come up). Every feature has to work in both, and as long as the second one exists the core can still
be made to load the whole interface. This stage leaves one way.

### What goes, and what stays

| | |
|---|---|
| **Goes** | `interface=core` and `STILLWATER_INTERFACE_APART` in `data/stillwater-session` |
| | The branches in `plugin.hpp`'s `Host` and in the plugin for running inside the core (`now()` missing, `apart()` false), and the core's side of what `plugin/split/abi.def` marks `GL` or `GONE`, except what the relay itself calls (`handle_next`). The places in `ms_host` and `ms_module` stay, empty: the ABI is only ever added to |
| **Stays** | The loader and its hot reload (`crates/compositor/src/plugin/mod.rs`): the core loads `relay.cpp` with it, and an update of the core's side takes over through it. It gets stricter: an installed core loads the installed relay and nothing else |
| | Running as you, from GDM or SDDM, without the display: whole, for good. Not everybody wants their login manager replaced, and the interface is a process of its own there too, so a crash of it is a blink there as well |
| | Switching users in such a session, as it was before the display: `roles/user_switch.cpp`, `roles/account_agent.cpp`, `tools/account-agent`, `util/account_mirror.hpp`, `myshell-user-session.sh` |
| | The core's simple tiling (`layout.rs`), for the moments without an interface |

### Before it starts

- [ ] A few weeks of daily use without `interface=core`, and without a sign-in that fell back by itself (`session.log` then says `in the core:`)
- [ ] The boxes in sections 14 to 16 that only you can tick: `display on` through a real restart, suspend and resume, a camera after a
  switch, `display off`
- [ ] The open problems that only the split has, fixed or accepted: 19 (a key typed right after a click), 35 (the first half second), 37 (glass a
  little late). What is open about the display (28, 41, 43, 44, 51 to 54, 57, 58) doesn't hold this stage up: the old way is no
  help with those

### Order of work

Steps 1 and 2 take nothing away and can be done during the weeks of waiting.

1. [ ] **A way back that isn't the old way** (problem 74). `./install.sh` keeps the interface it replaces. A sign-in that finds the mark starts that one,
   in its own process, and says so. Within a session the relay already goes back to the last build that came up. Test: `split_session.sh`
   with an interface that never comes up, at the first sign-in and after an update
2. [ ] **The probes run the shipped way.** `scripts/headless-shell.sh` starts the interface apart unless told `SPLIT=0`, and every probe passes that way.
   `split_drawing.sh` compares with the same pictures drawn in the core, which won't exist any more: it needs saved ones to compare with
3. [ ] **The switch goes**: `interface=core` is ignored, with a line in the log. An installed core refuses any plugin but its relay; a development
   build still takes any with `--plugin`, for the starter and for tests
4. [ ] **The branches go**, in the plugin first, then in the core. All probes after each
5. [ ] **The words**: CLAUDE.md (it also names several docs that aren't in the repository any more), `INSTALL.md`, `docs/storage.md`, and this plan's sections 14 to 16

Steps 3 and 4 are a commit each, so either can be taken back alone. After both, switching users is tried both ways: with the display, and in
a session from GDM.

### To decide

| Decision | Recommendation |
|---|---|
| Does the older user switching go, so that switching needs the display turned on? | **Decided** (2026-12-24): no. Whoever else uses this keeps GDM or SDDM as they have it, and loses nothing. The display is only ever turned on by the person |
| How long is "weeks"? | Until you say so. Nothing gets worse by waiting, but each new feature has to work both ways until then |

### After it

Not part of this plan: doing without GDM or SDDM at the start. What a crash of the core itself costs is stage 9's.

## 18. Stage 9: a core that comes back

### Why windows go with the core

Programs are processes of their own and needn't end. Two things tie them to the core:

- **The connection.** Most toolkits end the program when it closes.
- **What the core knows.** Which windows there are, their sizes, roles and last pictures is in its memory only. A new core knows none
  of it, so a program must be able to say it all again, or something between the two must say it for the program.

Seen, headless, the core killed and another started on the same socket (`scripts/probe/core_again.py`, 2026-12-25; SDL, Chrome and VS Code as they
come; `REOPEN=1` for the last column):

| Programs | When the core goes | Opened again |
|---|---|---|
| Qt 6.11 with `QT_WAYLAND_RECONNECT=1` (KDE's programs) | stay, their windows come back by themselves | not needed |
| Qt 6.11 without it | end | as new |
| SDL 3.4 (native Wayland games) | end ("Wayland display connection closed by server") | as new |
| GTK 3, GTK 4, their terminals | end | as new |
| Chrome 158 (Wayland) | ends, as if it had been closed | with `--restore-last-session`: its windows and tabs |
| VS Code 1.149 | ends | by itself: its folder and files |
| X11 programs, Chrome with `--ozone-platform=x11` | end: xwayland-satellite 0.8.3 panics, and its Xwayland goes with it | as above |
| No window (services, a job in tmux) | stay (step 3) | not needed |

The same behind the go-between (step 5; `BETWEEN=1`, over two and three cores one after another, 2026-12-26): all of them stay, in the same process, with their
windows: Qt, SDL, GTK 3 and 4, ptyxis, Chrome, VS Code, Files, Settings, mpv, xterm, Chrome in X11. They take typing, clicks and menus after it (`USE=1`, killed with a
menu open) and go on drawing (`MOVES=1`): OpenGL and Vulkan on the NVIDIA card, Vulkan on the AMD one, in Wayland; OpenGL and Vulkan on NVIDIA in X11. Not
tried: a real game. It costs some 1.6 MB of memory a program (0.5 MB of its own) and under 1% of a processor at a screen's rate.

So the environment has the switch for Qt (`data/stillwater-session`, on the display only), and GTK's, Chrome's and SDL's programs are step 4's card.

### Today

With the display on, a core that dies takes only the interfaces and the programs that can't do without it: `stillwater-person` and everything else goes on
(steps 3 and 4). The display's start script starts the core again. In a session from GDM or SDDM the core is a program of the session, which ends with it.

### Order of work

1. [x] **The watchdog** (`crates/compositor/src/watchdog.rs`; both ways of starting). A thread asks the main loop for an answer every 5 s. After 15 s
   without one it writes the main thread's stack to the session's log and to `~/.local/state/stillwater-core/stuck.log`, and kills the core. Seconds
   spent waiting for the disk or for swap don't count, nor does suspend. `STILLWATER_WATCHDOG=SECONDS`, 0: off. Test: `scripts/probe/watchdog.sh`.
   It doesn't see an interface that hangs (the relay does that, after 3 s) or a monitor that shows nothing while the loop turns
2. [x] **Measure.** The table above
3. [x] **The session stays** (display only). When its socket closes, `stillwater-person` (`person.cpp`, `comeBack()`) ends the interfaces and keeps the
   rest. It asks `myshell-userswitchd` for a new socket (`AGAIN`), which root gives only to the very process it started, and only once its core has
   really ended; the other end goes to the next core that shows that person's token (`PERSON`), so the password comes first.
   - Who connects meanwhile waits in the listening socket. A connection is `stillwater-person`'s too until the core says it took it (`P_TAKEN`): one made
     while the old core was ending goes to the next. Without that Qt crashed: it connects again within that moment.
   - Its Xwayland goes on (step 5), or is started again on the same display number. The session's setup gets `SIGUSR1` and starts again what was tied to the core (autocorrect,
     the idle daemon). `settingsd` and Files' service just go on.
   - No core in 30 s, or a second one gone within ten minutes: the session ends, as before
   - A restart on purpose, for a new build of the core: `stillwater-system-setup display restart` (root). It tells `myshell-userswitchd` first
     (`RESTARTING`), so it isn't one of those two. The login screen says who is still signed in (`kept`, from `LIST`)
4. [x] **Windows find their place** (`parts/comeback.*`, `glue/comeback_glue.cpp`). The relay hands `stillwater-person` the interface's stash (`P_KEEP`, at
   most one a second), which comes back with the next core (`P_KEPT`). Of it only what is no window's, no handle's and no permission is taken as it is.
   - A window that opens is looked for by process (its number and start time), then app id and title, and goes to its workspace, number, monitor and
     tile, floating place or the tray.
   - An app that ended may have left programs running (LM Studio's server, with the model in the graphics card's memory). They are in the systemd scope of
     its launch, or the one a Chromium makes for itself, noted while it lived (`was-scope`). Before the app is opened again, by the card or the
     launcher, those scopes are stopped (`comebackClears`). Not where a window still lives in one, and never a terminal's or an IDE's: a job there
     may be meant to go on
   - Programs that ended are on a card, "Some apps closed", with Open again. Theirs go where they were too. `msg plugin comeback` tells
5. [x] **What the person really has open** (decided and built 2026-12-26; until here only Qt programs stayed): **the go-between**,
   `crates/between`, `stillwater-between PROGRAM ARGUMENTS`. In Rust, one per program, as the person. To the program it is the compositor, to the core it is the
   program.
   - The program keeps its process number; the go-between is a process beside it with a socket of its own (`wayland-between-PID`), and goes when the program and
     all that came of it have gone. For each connection of the program's it has one to the core. Everything it knows is in memory.
   - It passes every message on with other object numbers and notes on the way how each object was made and what was last set on it and committed (`conn.rs`).
     When the core closes, the program's connection stays. The next core is told of everything from the notes (`again.rs`): globals under their old names, objects
     in order, windows with title, state and parent, the buffer they last showed. The program sees the pointer and the keyboard leave, open menus close, a
     new size if there is one, and draws on.
   - Explicit sync: a dead core never says it has finished with a picture, so the go-between reaches those points itself (`fences.rs`). The picture shown is
     given to the new core with the points it had.
   - What it doesn't know it doesn't offer (`tables.rs`): screen capture, our own shell protocols. A few it can't say again to a new core but offers all the
     same (`brief()`), and a connection that takes one ends with its core: the sandbox protocol for everybody (so a Flatpak started from such a program
     has the core's own socket and is known as sandboxed), and for tools run in a terminal the clipboard's (`wl-copy`, `wl-paste`) and layer shell. `grim` in
     such a terminal can't capture: the core knows it only as `stillwater-between`. A new protocol of the core's reaches these programs only once it is listed there, with what is to be noted of it in `keep()`.
   - **Behind it, on the display only:** Xwayland's satellite (`person.cpp`: all X11 programs, Steam and Proton with them), Files' service
     (`data/stillwater-session`), and what the interface starts (`Interface::keptCommand`, `parts/keep_apps.*`): every
     app, terminals too. Not Flatpaks (their own sandbox socket), not snaps (their sandbox opens no socket named as ours, so they are X11 programs
     here), not what serves the screen to others (sunshine, wayvnc). `-id` in `~/.config/stillwater/keep_apps.conf` takes one out (a desktop id), `-*` all but those named.
   - The core sees the go-between as the client. Its process name says whose window it is (`between-PID`), and the interface puts that number into its list
     of windows, as it does for X11. For permissions it stays `stillwater-between`, which is on no list.
   - `.swapp` apps aren't behind it yet: how they keep their state, over a restart too, is work of its own.
   - **What brought it down** (`crates/compositor/src/crash.rs`): a fault, a panic or an abort writes the reason, whose request the core was at and
     which (`wl_surface.commit` of process N), whether it was drawing or in the interface layer's code, and the stack: to the journal
     (`journalctl -t stillwater-display`) and `stillwater-core/crash.log` in its account. The watchdog does so for a hang. One line of it
     (`crash.now`) is taken by the next core, and the relay tells the interface, which shows a notification. The program is named only to its owner,
     and as a hint: a driver's fault or memory spoilt earlier comes to light in whatever is next. All X11 programs are one ("an X11 app"). A
     core that is killed from outside (`kill -9`, `display restart`, out of memory) writes nothing. Tests: `scripts/probe/crash.sh`, `ONLY=crash scripts/probe/display.sh`
6. [ ] **On the real machine**: a core killed by hand with a game, Files, a terminal and Chrome open; two people signed in; suspend after it

### Chrome, Chromium and VS Code

They can't be kept alive by a switch: Chromium ends when its Wayland connection does, and has no code to connect again. The ways, by what they cost:

| Way | What stays | Cost |
|---|---|---|
| Open again (built) | windows, tabs, folders and files. Not: a page's own state, a running call, a terminal's job in VS Code (tmux keeps that) | none |
| A go-between for each (built, step 5) | everything but open menus, drags, what was copied and screen shares | a process of its own, some 1.6 MB |

A go-between has no screen, no input devices, no layout and no plugins, so it is far less than a compositor, but it must understand every protocol it lets through
(what it doesn't, it hides). One for all programs would see everything and end everything with a fault; one per program has neither problem.

### Rules

- **Always the password.** After a new core everybody's desktop is behind the login screen, locked, however it was left: the core that knew it was
  unlocked is gone.
- **It gives up.** If what brought the core down does so again, keeping the windows would keep the fault. Two in ten minutes, and the third starts with
  nothing kept. Five in a minute, and the login manager's own screen comes, as today.
- **Nothing is trusted because it was there before.** Connections are made anew and judged anew (which program, sandboxed or not). Capture grants, remote
  control and saved unlock tokens end with the core.
- **The core never waits** for any of this to come up.

### To decide

| Decision | Recommendation |
|---|---|
| Sessions from GDM or SDDM too? | Not yet. There something of the session's would have to hold the sockets and start the core again. See after step 6 |
| Programs that ended: opened again by themselves, or on a card? | Built as a card. One of them may be what hung the core |
| X11: a change to `xwayland-satellite`, or the go-between in front of it? | Built as the go-between: one way for all, and nothing to ask of another project |

## 19. The interface in parts, then in three processes

A bar that was gone after an update (25 December 2026) while everything else stayed: nothing had crashed, so nothing brought it back. The interface
is one process and, inside, one class: `Interface` has some 650 members, most used in one file only, some 70 in four or more. A fault in any part takes
all of them; a part that merely stops showing isn't noticed at all.

### Where it goes

| Process (per person) | Has | When it dies |
|---|---|---|
| `sw-wm` | tiling, workspaces, focus, keys, rules; the state of the windows | tiles stand, as today (section 11) |
| `sw-shell` | bars, popouts, launcher, notifications, plugins' bars | windows and shortcuts go on, the bars are back in a moment |
| `sw-services` | clipboard, video, thumbnails, readers of D-Bus and AT-SPI | nothing on the screen goes; what it knew is read again |

Not a process per popout: each needs the theme, the windows and the GPU, and pours out of the bar's glass.

### Order of work

1. [ ] **Parts, in one process** (`plugin/stillwater/parts/`). A part owns its state, is given what it needs and doesn't know `Interface`.
   - [x] The bar (`bar_part.*`, `glue/bar_part_glue.cpp`): made, dropped and made again alone. A change of style or layout, or a plugin's bar coming or
     going, no longer rebuilds the launcher, the notifications and the password prompt. Its making and what it shows still are `Interface`'s
   - [x] The clipboard's recorder (`clipboard_part.*`): needs the host and two functions
   - [ ] Scroll capture, video; then notifications, screenshots, the palette. The bar's model (`skiaBarSync`) last: it reads nearly everything
2. [ ] **`sw-services`**: the clipboard first, then video
3. [ ] **`sw-wm` and `sw-shell`**: once what the two share is small enough to be written down as messages

### A part that shows nothing

The bar is looked at every 2 s (`skiaBarLook`): not seen for three looks since it was made, it is made again, three times at most, and the log says so.
Not while a window is in full screen, locked, or the desk is away.

- **A paint proves nothing in a process of its own**: a canvas the core doesn't have is painted as well. What counts is the core's `canvas_shown`, which
  `process.cpp` now hands to the plugin (`onCanvasShown`). In the core a paint is proof: the core asks by the node.
- A new plugin may be loaded by a process from before it, which hands on nothing. So it judges only once any canvas was said to be shown.
- It sees a bar that never showed, **not one that stops later**: a bar at rest rightly paints nothing.

By hand: `stillwater-core msg plugin skiabar restart` (the bar alone, on a live session too); `msg plugin skiabar` says whether it was seen.
Tests: `ONLY=barpart scripts/probe/split.sh`, `scripts/probe/clipboard.sh`.

### Found on the way

- A style change used to restart every reader in the background too, as it rebuilt all. A probe relied on it: the calendar's feeds, written after the
  start, were read at once. They are read within 30 s, as in use.
- Enter on the palette's calculator copied nothing: the answer went to the old Qt shell, which is no longer there. The clipboard part does it now.
