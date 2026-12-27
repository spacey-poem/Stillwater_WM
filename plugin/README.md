# The interface layer: C++, hot-reloaded

The compositor (Rust, smithay) does the expensive, frame-critical work:
rendering, effects, animations, tiling, input, and every Wayland object. It
loads one shared library with a plain C ABI, `include/myshell/plugin.h`, and
hands it the decisions and the interfaces: the shell's `myshell-wm.sock`
protocol, the meaning of the custom Wayland protocols, key bindings, window
rules.

Rebuild the library and the running compositor swaps it in, typically
within a second (a 300 ms poll, then 300 ms for the file to hold still). The
shell stays connected throughout: the compositor owns every socket
connection and protocol object and replays them to the new version.

```
 telemetry-service (Qt Quick)  ── Wayland: layer-shell, custom protocols ──┐
          │                                                               │
          └── myshell-wm.sock (lines) ──┐                                 │
                                        ▼                                 ▼
                 ┌───────────── myshell-preview (Rust, smithay) ─────────────┐
                 │ sockets · protocol objects · windows · rendering · input  │
                 └────────────────────────┬──────────────────────────────────┘
                              C ABI (plugin.h), same process, no IPC
                 ┌────────────────────────┴──────────────────────────────────┐
                 │ libmyshell-interface.so (C++): policy and interfaces      │
                 └────────────────────── hot-reloaded ───────────────────────┘
```

## Quick start

```bash
cmake -S plugin/starter -B build/plugin
cmake --build build/plugin
myshell-core --plugin build/plugin/libmyshell-interface.so
```

(or `plugin = "/path/to/libmyshell-interface.so"` in the config, or
`MYSHELL_CORE_PLUGIN=...`). Then edit `starter/starter.cpp`, run
`cmake --build build/plugin` again, and watch the log:

```
plugin: loaded .../libmyshell-interface.so (generation 2)
```

`stillwater-core msg plugin status` shows what is live;
`stillwater-core msg plugin <anything>` reaches your `onCommand()`.

## Writing it

```cpp
#include "myshell/plugin.hpp"

class Layer : public myshell::Plugin {
public:
    Layer(const ms_host *h, std::string_view stash) : Plugin(h) {
        conn_ = host.listen("myshell-wm.sock");          // $XDG_RUNTIME_DIR/...
        host.global(PROTOCOLS "/myshell-hero-v1.xml", "zmyshell_hero_manager_v1", 5);
    }
    void onWindow(uint32_t what, const myshell::Window &w) override {
        if (what == MS_ADDED && w.appId == "mpv") host.setFloating(w.id, true);
    }
    bool onKey(uint32_t sym, uint32_t mods) override {
        if ((mods & MS_MOD_MAIN) && sym == 0xff0d /* Return */) {
            host.spawn("foot");
            return true;  // taken: the compositor's own Mod+Return doesn't run
        }
        return false;
    }
    void onSocketLine(ms_handle c, std::string_view line) override { ... }
    void onProtoRequest(ms_handle obj, uint32_t opcode, const myshell::Args &a) override { ... }
};
MYSHELL_PLUGIN(Layer)
```

- **The world**: `world.windows`, `world.layers`, `world.workspaces` and
  `world.output` are always current. The `onWindow`/`onLayer`/... hooks
  tell you what just changed.
- **Doing things**: `host.activate(id)`, `close`, `setMinimized`,
  `setMaximized`, `setFullscreen`, `setFloating`, `moveToWorkspace`,
  `activateWorkspace`, `setOverview`, `reserveArea`, `spawn`. Also
  `action("focus", dx, dy)` and every other key-binding action by name.
  For the look: `layerStyle(ns, {radius, level, blur, rim, hero})`,
  `heroOrigin`, `dockIcon`, `appIcon`. Anything else the JSON IPC does goes
  through `host.request("{\"type\":\"set_tuning\",...}")`.
- **Sockets**: `host.listen(path)`, then `onSocketOpen` / `onSocketLine`
  (one line at a time) / `onSocketClosed`. Answer with
  `host.sendLine(conn, ...)`.
- **Custom Wayland protocols**: `host.global(xml, interface, version)`. Each
  request arrives as `onProtoRequest(object, opcode, args)` (opcodes in XML
  order). Send events with
  `host.send(object, opcode, {myshell::arg::u(1), myshell::arg::s("x")})`.
  Objects a request creates (`new_id`) arrive first through
  `onProtoObject`. An object argument naming a surface is a handle:
  `host.surfaceInfo(h, info)` says whether it's a window (`info.window_id`)
  or a layer surface (`info.name_space`). Adding a protocol needs no Rust
  rebuild.
- **Timers**: `host.timerStart(ms, repeat)`, then `onTimer(handle)`.

## Surviving a reload

The new version starts from a blank object, then gets:

1. the `stash` your old version left in `onUnload()` (`host.stash(bytes)`;
   the format is yours);
2. `onSocketOpen` for every live connection, with the tag you set on it
   (`host.setSocketTag(conn, "shell 1234")` after its HELLO);
3. `onProtoObject` for every live protocol object, with its tag
   (`host.setTag(obj, ...)`);
4. the whole world, as `MS_ADDED`.

So keep per-connection and per-object facts in tags, and anything else you
can't recompute in the stash. Timers do not survive; start them again in the
constructor.

## Rules

- Handles only. Strings, arrays and structs from the host are borrowed for
  the duration of one call.
- One thread: never call the host from another thread, and stop yours in
  `onUnload()`.
- Exceptions stop at the boundary (logged). A segfault does not: it takes
  the compositor down with it.
- Build with `-fvisibility=hidden` and, with GCC, `-fno-gnu-unique`
  (`starter/CMakeLists.txt` does). Otherwise `dlclose` can't unload the old
  version, and the new one ends up using its statics.
- `RUST_LOG=info,plugin=debug` shows `host.debug()` lines.

## When the ABI lacks something

That is the one reason to touch Rust. Append the function to `ms_host` in
`plugin.h`, then mirror it in `crates/compositor/src/plugin/abi.rs` and
implement it in `host.rs`; `CLAUDE.md` has the checklist. Never reorder
existing fields: a plugin built against the older header still loads.
