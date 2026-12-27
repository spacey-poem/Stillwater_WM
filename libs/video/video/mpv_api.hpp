// libmpv, loaded by hand (docs/plugin-interface.md, "Video player").
//
// The plugin is hot-reloaded and a playing mpv must outlive it, so libmpv is
// dlopen'd with RTLD_NODELETE (it's never unmapped) and called through this
// table: no link-time dependency, and a machine without libmpv only loses
// the player. Only the types come from <mpv/...> (headers), when present.
#pragma once

#if defined(__has_include) && __has_include(<mpv/client.h>) && __has_include(<mpv/render_gl.h>)
#define MYSHELL_HAVE_MPV 1
#include <mpv/client.h>
#include <mpv/render.h>
#include <mpv/render_gl.h>
#include <mpv/stream_cb.h>

namespace stillwater::video {

struct MpvApi {
    mpv_handle *(*create)();
    int (*initialize)(mpv_handle *);
    void (*terminate_destroy)(mpv_handle *);
    int (*set_option_string)(mpv_handle *, const char *, const char *);
    int (*set_property_string)(mpv_handle *, const char *, const char *);
    int (*set_property)(mpv_handle *, const char *, mpv_format, void *);
    int (*get_property)(mpv_handle *, const char *, mpv_format, void *);
    int (*command)(mpv_handle *, const char **);
    int (*command_async)(mpv_handle *, uint64_t, const char **);
    int (*observe_property)(mpv_handle *, uint64_t, const char *, mpv_format);
    mpv_event *(*wait_event)(mpv_handle *, double);
    void (*set_wakeup_callback)(mpv_handle *, void (*)(void *), void *);
    void (*free)(void *);
    const char *(*error_string)(int);
    int (*render_context_create)(mpv_render_context **, mpv_handle *, mpv_render_param *);
    void (*render_context_set_update_callback)(mpv_render_context *, mpv_render_update_fn, void *);
    uint64_t (*render_context_update)(mpv_render_context *);
    int (*render_context_render)(mpv_render_context *, mpv_render_param *);
    void (*render_context_free)(mpv_render_context *);
    int (*command_ret)(mpv_handle *, const char **, mpv_node *);
    void (*free_node_contents)(mpv_node *);
    int (*set_property_async)(mpv_handle *, uint64_t, const char *, mpv_format, void *);
    int (*command_node_async)(mpv_handle *, uint64_t, mpv_node *);
    int (*stream_cb_add_ro)(mpv_handle *, const char *, void *, mpv_stream_cb_open_ro_fn);
};

// Loaded once per process (and again, cheaply, by each reloaded version:
// dlopen of a mapped library). nullptr if libmpv isn't there; why in `why`.
const MpvApi *mpvApi(const char **why = nullptr);

// The options every mpv inside the compositor's process needs (before mpv_initialize).
void baseOptions(const MpvApi &api, mpv_handle *mpv);

}  // namespace stillwater::video
#endif
