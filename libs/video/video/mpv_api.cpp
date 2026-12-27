#include "video/mpv_api.hpp"

#ifdef MYSHELL_HAVE_MPV
#include <dlfcn.h>

#include <initializer_list>
#include <type_traits>

namespace stillwater::video {

const MpvApi *mpvApi(const char **why) {
    static MpvApi api{};
    static const char *error = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        void *h = dlopen("libmpv.so.2", RTLD_NOW | RTLD_NODELETE);
        if (!h) h = dlopen("libmpv.so", RTLD_NOW | RTLD_NODELETE);
        if (!h) {
            error = "libmpv not found";
        } else {
            bool ok = true;
            auto sym = [&](auto &fn, const char *name) {
                fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(h, name));
                if (!fn) ok = false, error = name;
            };
            sym(api.create, "mpv_create");
            sym(api.initialize, "mpv_initialize");
            sym(api.terminate_destroy, "mpv_terminate_destroy");
            sym(api.set_option_string, "mpv_set_option_string");
            sym(api.set_property_string, "mpv_set_property_string");
            sym(api.set_property, "mpv_set_property");
            sym(api.get_property, "mpv_get_property");
            sym(api.command, "mpv_command");
            sym(api.command_async, "mpv_command_async");
            sym(api.observe_property, "mpv_observe_property");
            sym(api.wait_event, "mpv_wait_event");
            sym(api.set_wakeup_callback, "mpv_set_wakeup_callback");
            sym(api.free, "mpv_free");
            sym(api.error_string, "mpv_error_string");
            sym(api.render_context_create, "mpv_render_context_create");
            sym(api.render_context_set_update_callback, "mpv_render_context_set_update_callback");
            sym(api.render_context_update, "mpv_render_context_update");
            sym(api.render_context_render, "mpv_render_context_render");
            sym(api.render_context_free, "mpv_render_context_free");
            sym(api.command_ret, "mpv_command_ret");
            sym(api.free_node_contents, "mpv_free_node_contents");
            sym(api.set_property_async, "mpv_set_property_async");
            sym(api.command_node_async, "mpv_command_node_async");
            sym(api.stream_cb_add_ro, "mpv_stream_cb_add_ro");
            if (!ok) api = MpvApi{};  // `error` names the missing symbol
            else error = nullptr;
        }
    }
    if (why) *why = error;
    return api.create ? &api : nullptr;
}

void baseOptions(const MpvApi &api, mpv_handle *mpv) {
    auto opt = [&](const char *k, const char *v) { api.set_option_string(mpv, k, v); };
    // No Lua (mpv's bundled scripts: osc, console, stats, ytdl_hook): the player is
    // inside the compositor's process, where a second Lua runtime crashes it
    // (liblua f_Ccall, 2026-11-10), and the controls are ours. Streams arrive as
    // direct URLs from the apps.
    opt("load-scripts", "no");
    opt("ytdl", "no");
    for (const char *script : {"load-console", "load-stats-overlay", "load-commands", "load-context-menu", "load-positioning", "load-select", "load-auto-profiles"})
        opt(script, "no");  // mpv 0.41's bundled Lua scripts: one switch each, load-scripts doesn't cover them
    opt("osc", "no");
    // No clipboard backends: the Wayland one connects to the compositor's own socket
    // from inside mpv_initialize, on the caller's thread: it waits for itself.
    opt("clipboard-backends", "");
    opt("input-media-keys", "no");
    opt("osd-level", "0");
    opt("input-default-bindings", "no");
    opt("input-vo-keyboard", "no");
    opt("terminal", "no");
}

}  // namespace stillwater::video
#endif
