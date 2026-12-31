# The lock and what draws it

`stillwater-lock` (this folder) holds the lock: the Wayland surfaces, the keys, the password, the checks, unlocking. `stillwater-lock-view`
(`crates/lock-view`) draws. The lock starts it with `--serve`, an empty environment and one socket (SOCK_SEQPACKET, its standard input), and it
shuts itself off from files, network, programs and signals before it reads a word (`confine.rs`: Landlock, seccomp). Fonts, covers and icons
come to it as open descriptors.

A message is a packet of at most 512 KiB: a word, a space, the rest. Lengths are logical px. An output's id is its Wayland name.

## From the lock

| | |
|---|---|
| `LOOK <who> {"dark","radius","colors":{role:"#rrggbb"},"theme":"<the file>"}` | who 0: the screen's; else the look for that uid's card. An empty theme is Horizon |
| `FONT <id>` + file, then `FONTS [{"id","index","weight"}]` | the theme's font; weight 0: for characters it hasn't got |
| `ART <id>` + file; `ART ` | a cover or an app's icon; all of them forgotten |
| `OUT <id> <w> <h> <scale> <main>`, `GONE <id>` | a monitor |
| `FRAME <id>` | it may show another picture there |
| `FREE <id> <n>` | the compositor is done with that buffer |
| `PART {"part","stampMs","items":[{"id","f":[[key,value]]}]}` | what there is to show: below |
| `PAGE {"on","at","radius","back","hint","wrong","cards":[{"uid","name","in","live","x","y","w","h"}]}` | the people page. `live`: the core draws their desk over the card |
| `PTR <id> <e,m,l,p,r,s> <x> <y> <button> <dy> <dx>` | the pointer: enter, motion, leave, press, release, scroll |
| `KEY <id> <keysym> <mods>` | a key the lock had no use for, or one while a menu is open. Never one that types |
| `CLOSE` | the menus go |
| `PING <n>` | answered with `PONG <n>`; 2.5 s without: it is ended |

Parts: `lock` (`phase` idle, checking, wrong, open, unlocking; `length`, `presses`, `tries`, `power-key`: counts; `can-reveal`, `text`: only while the
eye shows it; `message`, `prompt`, `pin`, `pin-length`, `title`, `clock`, `half`, `date`, `minute`, `awake`, `can-switch`, `closes-apps`, `armed`, `wants-apps`,
`network`, `network-kind`), `accounts`, `players`, `up-next`, `battery`, `open-apps`.

## From the view

`READY`; `BUF <id> <n> <pw> <ph>` + a sealed memory file (XRGB8888); `SHOW <id> <n> <minute>`: that buffer is the picture now, and which minute's;
`PONG <n>`; `ACT <what>\t<target>\t<value>`: `field` (the password's was pressed), `reveal`, `submit`, `clear`, `use-pin`, `pick-account`, `show-apps`, `unlock`, `close-app`, `close-all`, `suspend`,
`screen-off`, `restart`, `shut-down`, `switch-user`, `play-pause`, `next`, `previous`, `seek`, `play-item`, `page-pick`, `page-hover`, `page-back`, `menu` (one opened
or closed on that output: its keys go to it), `menu-row` (target `power`, `apps` or none, value the entry the keys are on, from 1: the lock has its own words for it said).

What it asks is checked as a stranger's (`viewAct`): it can't unlock before the password was right, and Restart, Shut down and closing apps take a second click.

## The keyboard on the screen

The lock's own (keyboard.hpp), never the view's: it comes when a finger pressed the field (`field`; a click too with input.conf `osk_auto` 2). The view then hears `OUT` with what is
left of the screen, its picture goes there, and it isn't told of the keyboard nor of presses on it.

## When it goes

It ended, didn't answer, or never came up: the lock draws its plain screen (`draw` in main.cpp), with what was typed kept, and starts it again after 1, 5, 30,
60 and 120 s; from the second time with Horizon in place of the person's theme. Holding Escape for 3 s sends it away for this lock (on the login screen, until nobody
touched anything for a minute). The plain screen has the same accounts, people page, power menu and field.
