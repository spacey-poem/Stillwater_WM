# The lock and its view

`stillwater-lock` starts `stillwater-lock-view --fd N` when `~/.config/stillwater/lock_screen.conf` names a lock screen
(docs/plugins.md "Lock screens"). N is a `SOCK_SEQPACKET` socketpair: one message a packet, text, fields parted by a space
(`ACT` by a tab). Logical px unless said.

Lock to view:

| message | meaning |
|---|---|
| `OUT id w h scale` | a monitor, new or changed |
| `GONE id` | it went |
| `FRAME id` | it can show another frame |
| `FREE id n` | buffer n of it is the view's again |
| `PART json` | a part of `system.read`: `{"part", "stampMs", "items": [{"id", "f": [[key, value], ...], "art"}]}` |
| `DARK 0/1` | the compositor's light or dark |
| `PTR id e/m/l/p/r/s x y button dy dx` | the pointer: enter, motion, leave, press, release, scroll |
| `KEY id sym mods` | a key the lock had no use for (never a typed one) |
| `PING n` | answered `PONG n` between two calls of the plugin |

View to lock:

| message | meaning |
|---|---|
| `BUF id n pw ph` + a descriptor | buffer n: a memfd of pw * ph * 4 bytes, XRGB8888, sealed against resizing |
| `SHOW id n minute` | a frame in buffer n, painted in that minute (`time / 60`) |
| `ACT action TAB target TAB value` | what the person asked of the plugin; the lock decides |
| `PONG n` | |

The view's end (any) puts the built-in look up. It says nothing of why but one line on stderr, never the plugin's words.
