# wayland-backend 0.3.17, with one fix and one addition

From crates.io (MIT, LICENSE.txt), without its tests. Changed: `src/sys/server_impl/mod.rs`, `src/sys/mod.rs`, `src/server_api.rs` (`Stillwater:`).

## The fix

`wl_global_create` announces a new global to every client inside the call, through `global_filter`. The global was
put on `known_globals` only after it, so the filter took it for somebody else's and let everyone see it: a client
that `can_view` keeps out was offered it, and disconnected when it bound it ("global ... is unavailable"). Now the
filter knows the global being made by its user data and asks `can_view`.

Test: `scripts/probe/display.sh` (`people`): nobody hears of a global of somebody else's desk.

## The addition

`server::serving()`: whose request is being handled right now, and which. The core's crash record asks it
(`crates/compositor/src/crash.rs`), in a signal handler: it neither allocates nor locks. Test: `scripts/probe/crash.sh`.
