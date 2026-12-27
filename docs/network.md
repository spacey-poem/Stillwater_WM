# Stillwater's own network

What Stillwater's own parts fetch from the internet (map pictures, calendars, album covers, ...) goes through one service, which knows who
asks and for what, says yes or no, and keeps a log. Ordinary apps (browsers, Steam) aren't part of it.

**State.** Built: all of it; `sw0` is off as shipped. Not there: SSDP, UDP, accepting connections.

| Part | Where | What it does |
|---|---|---|
| `stillwater-netd`, the broker | `system/net/netd.cpp`, account `stillwater-net`, `/run/stillwater-net.sock` | Decides, relays the bytes, logs. Has no network itself |
| `stillwater-net-dialer` | `system/net/dialer.cpp`, the same account | The only one with the internet: looks names up and connects, for the broker alone |
| the policy | `system/net/policy.*` | The administrator's file, then the person's switches |
| the ways out | `system/net/ways.*` | By sw0, one interface or a proxy; whether the connection is metered |
| `sw0` | `system/net/adapter.sh`, `stillwater-net-adapter.service` | An interface of its own (below) |
| finding devices | `libs/net/net/mdns.*` | Asks the local network who is there (mDNS), in the dialer |
| the log | `system/net/usage.*` | Per account, day, asker and server: bytes, connections, failures; 35 days |
| the page | `tools/settings/pages/system_network.cpp`, `net_broker.*` | Settings > Connections > Stillwater network |
| the endpoints | `libs/net/net/endpoints.hpp` | Every address our own parts contact, and what for |
| the client | `libs/net/net/client.*` | Puts a curl handle on the broker: `net::Via via(curl, "maps.tiles")` |
| the proxy | `libs/net/net/proxy.*` | The same for a library that only knows HTTP proxies (mpv): on 127.0.0.1, with a password |
| an app's way out | `tools/app-host/outside.*` | Its hosts, that proxy, the kernel's lock, the starter |

## How a request goes

curl speaks to the broker as to an HTTP proxy (`CONNECT host:port`), with a header that says who asks. The broker checks the host against
the endpoint (or a plugin's rule), then the policy, has the name looked up, checks **the address** (`plugins/net_rule.hpp`: an internet name
never leads into this computer or the local network) and has exactly that address dialled. Redirects to another host are new connections, so
they are asked about too.

- **It can't read anything.** TLS is between curl and the server. The log has host, port, address, bytes and times, never a path.
- **The connected socket is never handed to the client**, who could disconnect it and connect it elsewhere. The broker passes the bytes on
  (2.5 GB/s here), so it also counts them, and ends open connections when something is turned off.

## Plugins

A plugin's requests (`Net`, in `stillwater-app` and Files) are checked against its list as before; then the broker connects, and checks the
rule and the address again. Its media streams go through a proxy inside `stillwater-app`, so every redirect and playlist segment is asked
about too, not only the first address. A video plays in the video player's process, but through that same proxy of the app's.

**A stream whose segments come from a host the plugin doesn't list stops there.** The app's log says which: `stream refused:
cdn.example.com:443: not on the plugin's list`. The address where the web resolver (our own helper) found a stream counts as listed until
the app ends; hosts that stream leads to don't.

`stillwater-app` then gives up the network in the kernel (`Outside::confine`, before the app's code is loaded): no sockets but Unix and netlink
ones; with playback also TCP, to the proxy's port only (Landlock, Linux 6.7). Its log's `network:` line says how it is held:
- `none`: it has no hosts. This one needs no broker.
- `through the network service only`: it has hosts.
- `connects by itself: the network service isn't installed`
- `not fully confined: ...`: an older kernel.

An app's own protocol (the `sockets` permission: docs/plugins.md "Sockets") goes the same way: `tools/app-host/sockets.*` asks the broker for
its endpoint with the rule `tcp://host:port`. That is all the broker learns: not the protocol, nor whether it is encrypted.

What it opens for the person (a link's browser, another app, the web resolver) is started by a small process forked before that, or it
would inherit the lock.

### The local network

A listed `http://nas.local:8080`, a private address, or a `lan:` name: the dialer looks the name up and connects (`.local` names it asks the
network for itself, `libs/net/net/mdns.*`). A server only the person knows (their NAS, their MQTT broker) is an endpoint that asks: they give
its address on the host's card, and the app gets that one.

**Finding devices.** With `"find": "_mqtt._tcp"` the card also lists what announces itself as that. The card (the host's, not the app)
asks the broker (`FIND`), the dialer asks the network for a minute, and the app gets the one picked, never the list. It is logged as a
connection to that type, and is off with the plugin or, for all, with the switch "Finding devices" (`lan.find`). Only addresses in the local
network are passed on, and names are cleaned: any device may call itself anything. It is the dialer in the normal network that asks:
multicast doesn't get through `sw0`. A network that keeps its devices apart (many guest networks) shows none; typing works all the same.

## Installed or not

Never installed (a build tree, no root): parts connect by themselves, as before. Installed (`/var/lib/stillwater-net` is there) and not
answering: requests fail, nothing goes around it. `STILLWATER_NET_SOCKET` names another socket, `-` none (headless sessions).

## Turning things off

In Settings > Connections > Stillwater network, or on the socket: one request a connection, about your own account: `STATUS`, `RECENT [N]`, `OFF <key>`,
`ON <key>` (`netd.cpp`'s head has them all). Keys: `maps.tiles`, `app:<plugin>`,
`app:<plugin>/<host>`, `host:<host>`.

## Which way it goes

Per plugin, per part of ours, or for everything (`*`; a key's own comes before it). In Settings by opening a row; `system/net/policy.hpp` has the words.

- **Goes out through**: any way (sw0 where it is on), one interface (`if:wg0`), or a proxy (`http://`, `socks5://` with names looked up here,
  `socks5h://` by the proxy; `name:password@` before the host). An interface that isn't there means that nothing gets through, never another
  way: that is what one chooses a VPN for. Its names are looked up on that link too. A proxy isn't asked for what is in the local network.
- **Not on metered connections**: as NetworkManager says it (a guess counts); refused with 453.
- **Another server** for map pictures, location and time zone: `https://`, or `http://` in the local network; map pictures need `{z}/{x}/{y}`.
  Our parts ask for it with `net::urlFor(endpoint, usual)`, and the broker then allows that server and not the usual one.

A change ends the connections it concerns, so nothing goes on the old way.

## The administrator's file

`/etc/stillwater/network.json`, root's; read again when it changes. What it says of a key holds, whatever the person chose, and Settings
shows it as theirs. If it is broken, nothing gets through until it is mended.

```json
{
  "off": ["location.lookup", "app:dev.example.weather", "host:tracker.example.com"],
  "route": { "*": "http://proxy.corp.example:3128", "app:dev.example.nas": "direct" },
  "unmetered": ["*"],
  "replace": { "maps.tiles": "https://tiles.corp.example/{z}/{x}/{y}.png" },
  "locked": true
}
```

`"locked": true`: the person changes nothing at all. It holds what goes through the broker; "What it doesn't do" below holds for it too.

## The log

- **Kept**: per day, asker and server the bytes, connections and failures (`USAGE <days>`), 35 days, in
  `/var/lib/stillwater-net/<uid>/usage.json`, which only root and the broker can read; written a minute after a change and when it ends.
  At most 1000 askers with their servers a day, the rest together as `other`. `CLEAR` forgets it. An account gets its own only.
- **Not kept**: the last 500 connections (`RECENT`), in memory.
- **Requests** (method, address, status, size, time): only while somebody has `RECORD` open, which the page does while it shows and Record is
  on. Our parts and the plugin hosts ask at most once a second whether anybody records (`RECORDING`) and only then tell (`Via::done` → `DETAIL`); the broker passes it on
  and keeps nothing. Keys, tokens and passwords are taken out before it leaves the process (`net::shownUrl`: by name, and what looks like
  one). Any program of the account may record, as it may read the log. mpv's streams and sockets show as connections only.
- **Data usage** (Settings, `myshell-settingsd`'s "net", the hold on suspend): the traffic counter (`system/netmon`) sees all of this as the broker's.
  `net::Watch` (`WATCH`) says every 2 s whose it was; the broker's own rows are left out, a plugin is listed under its name and
  our parts as "Stillwater" (`plugins::netName`). What stays on this computer isn't counted, as in the counter.

A part that fetches with curl calls `via.done(rc)` before `curl_easy_cleanup`, or its requests don't show.

## What it doesn't do

It holds Stillwater's own parts to what they say they contact. It is no wall around the account: another program of yours can still use the
network directly, and can claim to be one of our parts (which gains it nothing it doesn't have). Nor is the app host's lock a sandbox around
native code that was taken over: it still has the session bus, and Landlock knows ports, not addresses. Files' plugins run in Files, which isn't
locked; only `Net` holds them. The interface's own fetching for an app (a video's picture, its storyboards) goes by our endpoints, not the app's list. A plugin's host proves itself with its
storage pass (docs/storage.md); without one it is logged as `"verified": false`.

The check whether the machine is online (`sys_network.cpp`) goes direct: it is about the machine's own network.

## `sw0`

Off as shipped: `sudo stillwater-system-setup sw0 on|off|status`, or Settings (Everything > An interface of its own, which types that). It
puts a second dialer into a network namespace, `stillwater`, behind an interface of its own, so that firewalls, traffic counters and
Wireshark (`tcpdump -i sw0`) see this traffic by itself. It protects from nothing more than the broker does. Needs `ip` and `nft`.

`system/net/adapter.sh` (`stillwater-net-adapter.service`) makes it, looks after it on every change of the network (and each half minute), and takes all of it away when
it ends; `/run/stillwater-net/sw0.state` says whether it works. The interface has the first free one of four small networks in 198.18.0.0/15, a block nobody's network uses.

- **Without it** go IPv6, servers on this computer, one interface asked for by name, and finding devices.
- **When it doesn't get through** (a firewall it doesn't know) the connection is made without it, and after two that hung it isn't tried for ten
  minutes; the log's `via` and Settings say so. sw0 is for seeing, so it never costs the connection.
- **This computer becomes nobody's router.** Answers need forwarding on the interface they come in by. It is turned on for those alone, and
  what they'd pass on that isn't an answer to sw0 is dropped. When Docker, libvirt or the person turn forwarding on for all, that rule
  goes, and theirs hold. Nothing gets into the namespace, and from it this computer's own services aren't reached.
- **Beside other firewalls**: two rules marked `stillwater` in iptables' FORWARD where that drops (ufw, Docker), the trusted zone in firewalld; made again after a reload.
- **A VPN or an exit node** is followed as by everything else: answers find their way by a rule (5200) before Tailscale's.
- An address from 100.64/10 wouldn't do: Tailscale drops those from other interfaces.

## Tests

| | |
|---|---|
| `system/net/tests/daemon.py` | the broker: who, policy, log, finding devices (stand-ins on `lo`), routes, proxies, metered |
| `system/net/tests/accounts.sh` | between accounts (podman) |
| `system/net/tests/adapter.sh` | sw0's rules with the broker and both dialers, in network namespaces (podman) |
| `system/net/tests/sw0_systems.sh` | sw0 as installed: systemd, ufw, Docker, firewalld, a restart, off again (podman, two whole systems) |
| `tools/app-host/tests/outside.py` | the lock, the starter, mpv through the proxy |
| `[BROKER=1] scripts/probe/plugin_net.sh`, `plugin_sockets.sh` | a plugin's requests; an app's own protocol, the card and what it finds |
| `scripts/probe/mqtt_broker.sh` | Topics (`sdk/examples/mqtt`) on a real Mosquitto, plain and TLS (podman) |
| `scripts/probe/system_network.sh` | the Settings page |
| `net_client_test` | what is hidden of an address |
| `settings-netusage-test`, `tools/settingsd/tests/integration.py` | whose traffic it was |
| `scripts/probe/plugin_stream_proxy.sh` | an app's stream in the video player |
