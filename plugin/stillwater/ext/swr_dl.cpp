// libstillwater_wasm opened at run time (dlopen), not linked: the interface layer loads, and
// hot-reloads, whether or not the runtime is installed; without it no plugin runs (ext::Host
// says so). Each swr_* function here forwards to the library's own (generated from swr.h: keep
// in step when swr.h grows). The library is linked -z nodelete, so it stays mapped when this
// version of the interface layer goes; the next version's dlopen finds it loaded. If the file was
// replaced since (an update), the next version opens the new one beside it: see freshPath.
//
// Where: $STILLWATER_WASM_LIB (developer builds only, MYSHELL_DEV_OVERRIDES; unless setuid), else the path the build recorded
// (MYSHELL_WASM_LIB: install.sh's $PREFIX/lib/stillwater/libstillwater_wasm.so, a dev build's
// target/release), else the library search path.
#include "ext/swr_dl.hpp"
#include "stillwater/swr.h"

#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MYSHELL_WASM_LIB
#define MYSHELL_WASM_LIB "libstillwater_wasm.so"
#endif

namespace stillwater::ext {
namespace {
std::string &why() {
    static std::string s;
    return s;
}
// The loader takes a library it has for the file asked for when the names are the same, even if another
// file has the name now: after an update the old runtime would run on until the session ended, and refuse
// plugins made for the new one. So the file's identity is spelled into its path, a "/" or a "/./" per bit:
// the same file, the same spelling (and one loaded under another is found by its inode); a new file is new.
std::string freshPath(const char *path) {
    const std::string p = path ? path : "";
    const size_t slash = p.rfind('/');
    struct stat st{};
    if (slash == std::string::npos || ::stat(path, &st) != 0) return p;
    uint64_t v = uint64_t(st.st_ino) * 0x9E3779B97F4A7C15ull ^ uint64_t(st.st_mtim.tv_sec) * 0xC2B2AE3D27D4EB4Full ^ uint64_t(st.st_mtim.tv_nsec);
    std::string o = p.substr(0, slash + 1);
    for (int i = 0; i < 64; ++i, v >>= 1) o += v & 1 ? "./" : "/";
    return o + p.substr(slash + 1);
}
void *handle() {
    static void *h = [] {
        std::string tried;
        auto open = [&](const char *path) -> void * {
            if (!path || !*path) return nullptr;
            void *l = ::dlopen(freshPath(path).c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!l) tried += std::string(tried.empty() ? "" : "; ") + ::dlerror();
            return l;
        };
        void *l = nullptr;
#ifdef MYSHELL_DEV_OVERRIDES
        if (::getuid() == ::geteuid()) l = open(std::getenv("STILLWATER_WASM_LIB"));
#endif
        if (!l) l = open(MYSHELL_WASM_LIB);
        if (!l) l = open("libstillwater_wasm.so");
        if (!l) why() = tried;
        return l;
    }();
    return h;
}
template <typename F>
F fn(const char *name) {
    void *h = handle();
    return h ? reinterpret_cast<F>(::dlsym(h, name)) : nullptr;
}
}  // namespace

bool runtimeLoaded() {
    void *h = handle();
    if (!h) return false;
    // The library must speak this header's API.
    return ::dlsym(h, "swr_plugin_load") != nullptr && ::dlsym(h, "swr_obj_paint") != nullptr;
}
const std::string &runtimeError() { return why(); }
}  // namespace stillwater::ext

using stillwater::ext::fn;  // NOLINT: the forwarders below are in the global namespace, as swr.h declares them

extern "C" {
void swr_out_str(swr_out *out, swr_str s) {
    static const auto fwd_ = fn<decltype(&swr_out_str)>("swr_out_str");
    if (!fwd_) return;
    fwd_(out, s);
}

void swr_out_value(swr_out *out, const swr_value *v) {
    static const auto fwd_ = fn<decltype(&swr_out_value)>("swr_out_value");
    if (!fwd_) return;
    fwd_(out, v);
}

void swr_out_window(swr_out *out, const swr_window *w) {
    static const auto fwd_ = fn<decltype(&swr_out_window)>("swr_out_window");
    if (!fwd_) return;
    fwd_(out, w);
}

void swr_out_workspace(swr_out *out, const swr_workspace *ws) {
    static const auto fwd_ = fn<decltype(&swr_out_workspace)>("swr_out_workspace");
    if (!fwd_) return;
    fwd_(out, ws);
}

void swr_out_output(swr_out *out, const swr_output *o) {
    static const auto fwd_ = fn<decltype(&swr_out_output)>("swr_out_output");
    if (!fwd_) return;
    fwd_(out, o);
}

void swr_out_bytes(swr_out *out, swr_bytes b) {
    static const auto fwd_ = fn<decltype(&swr_out_bytes)>("swr_out_bytes");
    if (!fwd_) return;
    fwd_(out, b);
}

void swr_out_entry(swr_out *out, const swr_file_entry *e) {
    static const auto fwd_ = fn<decltype(&swr_out_entry)>("swr_out_entry");
    if (!fwd_) return;
    fwd_(out, e);
}

void swr_out_response(swr_out *out, const swr_http_response *r) {
    static const auto fwd_ = fn<decltype(&swr_out_response)>("swr_out_response");
    if (!fwd_) return;
    fwd_(out, r);
}

void swr_out_resolve(swr_out *out, const swr_resolve_result *r) {
    static const auto fwd_ = fn<decltype(&swr_out_resolve)>("swr_out_resolve");
    if (!fwd_) return;
    fwd_(out, r);
}

void swr_out_resolve_auth(swr_out *out, const swr_resolve_auth *r) {
    static const auto fwd_ = fn<decltype(&swr_out_resolve_auth)>("swr_out_resolve_auth");
    if (!fwd_) return;
    fwd_(out, r);
}

void swr_out_resolve_media(swr_out *out, const swr_resolve_media *r) {
    static const auto fwd_ = fn<decltype(&swr_out_resolve_media)>("swr_out_resolve_media");
    if (!fwd_) return;
    fwd_(out, r);
}

void swr_out_tags(swr_out *out, const swr_media_tags *v) {
    static const auto fwd_ = fn<decltype(&swr_out_tags)>("swr_out_tags");
    if (!fwd_) return;
    fwd_(out, v);
}

void swr_out_scan(swr_out *out, const swr_media_scan *v) {
    static const auto fwd_ = fn<decltype(&swr_out_scan)>("swr_out_scan");
    if (!fwd_) return;
    fwd_(out, v);
}

void swr_out_media_item(swr_out *out, const swr_media_item *v) {
    static const auto fwd_ = fn<decltype(&swr_out_media_item)>("swr_out_media_item");
    if (!fwd_) return;
    fwd_(out, v);
}

void swr_out_media_status(swr_out *out, const swr_media_status *v) {
    static const auto fwd_ = fn<decltype(&swr_out_media_status)>("swr_out_media_status");
    if (!fwd_) return;
    fwd_(out, v);
}

swr_plugin * swr_plugin_load(const swr_plugin_config *cfg, const swr_host *host, void *ctx, swr_buf *err) {
    static const auto fwd_ = fn<decltype(&swr_plugin_load)>("swr_plugin_load");
    if (!fwd_) return nullptr;
    return fwd_(cfg, host, ctx, err);
}

void swr_plugin_free(swr_plugin *p) {
    static const auto fwd_ = fn<decltype(&swr_plugin_free)>("swr_plugin_free");
    if (!fwd_) return;
    fwd_(p);
}

void swr_set_compiled_dir(swr_str dir) {
    static const auto fwd_ = fn<decltype(&swr_set_compiled_dir)>("swr_set_compiled_dir");
    if (!fwd_) return;
    fwd_(dir);
}

int32_t swr_has_compiled(swr_str wasm_path) {
    static const auto fwd_ = fn<decltype(&swr_has_compiled)>("swr_has_compiled");
    if (!fwd_) return 0;
    return fwd_(wasm_path);
}

int32_t swr_precompile(swr_str wasm_path) {
    static const auto fwd_ = fn<decltype(&swr_precompile)>("swr_precompile");
    if (!fwd_) return 1;  // an older runtime: loading compiles
    return fwd_(wasm_path);
}

int32_t swr_plugin_compiled(const swr_plugin *p) {
    static const auto fwd_ = fn<decltype(&swr_plugin_compiled)>("swr_plugin_compiled");
    if (!fwd_) return 0;
    return fwd_(p);
}

int32_t swr_plugin_alive(const swr_plugin *p) {
    static const auto fwd_ = fn<decltype(&swr_plugin_alive)>("swr_plugin_alive");
    if (!fwd_) return 0;
    return fwd_(p);
}

void swr_plugin_last_error(const swr_plugin *p, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_plugin_last_error)>("swr_plugin_last_error");
    if (!fwd_) return;
    fwd_(p, out);
}

void swr_buf_free(swr_buf *b) {
    static const auto fwd_ = fn<decltype(&swr_buf_free)>("swr_buf_free");
    if (!fwd_) return;
    fwd_(b);
}

void swr_face_free(swr_face *f) {
    static const auto fwd_ = fn<decltype(&swr_face_free)>("swr_face_free");
    if (!fwd_) return;
    fwd_(f);
}

swr_status swr_plugin_init(swr_plugin *p, const swr_bytes *stash , swr_buf *err) {
    static const auto fwd_ = fn<decltype(&swr_plugin_init)>("swr_plugin_init");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, stash, err);
}

swr_status swr_plugin_stash(swr_plugin *p, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_plugin_stash)>("swr_plugin_stash");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, out);
}

swr_status swr_plugin_timer(swr_plugin *p, uint32_t id) {
    static const auto fwd_ = fn<decltype(&swr_plugin_timer)>("swr_plugin_timer");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, id);
}

swr_status swr_plugin_setting_changed(swr_plugin *p, swr_str key, const swr_value *v) {
    static const auto fwd_ = fn<decltype(&swr_plugin_setting_changed)>("swr_plugin_setting_changed");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, key, v);
}

swr_status swr_plugin_run_command(swr_plugin *p, swr_str id, const swr_str *args, size_t n_args, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_plugin_run_command)>("swr_plugin_run_command");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, id, args, n_args, out);
}

swr_status swr_wm_window_opened(swr_plugin *p, const swr_window *w) {
    static const auto fwd_ = fn<decltype(&swr_wm_window_opened)>("swr_wm_window_opened");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, w);
}

swr_status swr_wm_window_closed(swr_plugin *p, uint64_t id) {
    static const auto fwd_ = fn<decltype(&swr_wm_window_closed)>("swr_wm_window_closed");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, id);
}

swr_status swr_wm_window_changed(swr_plugin *p, const swr_window *w) {
    static const auto fwd_ = fn<decltype(&swr_wm_window_changed)>("swr_wm_window_changed");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, w);
}

swr_status swr_wm_focus_changed(swr_plugin *p, int32_t has_window, uint64_t id) {
    static const auto fwd_ = fn<decltype(&swr_wm_focus_changed)>("swr_wm_focus_changed");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, has_window, id);
}

swr_status swr_wm_workspace_changed(swr_plugin *p, uint64_t active) {
    static const auto fwd_ = fn<decltype(&swr_wm_workspace_changed)>("swr_wm_workspace_changed");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, active);
}

swr_status swr_bar_widget_face(swr_plugin *p, swr_str widget_id, swr_face *out) {
    static const auto fwd_ = fn<decltype(&swr_bar_widget_face)>("swr_bar_widget_face");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, widget_id, out);
}

swr_status swr_popout_new(swr_plugin *p, swr_str widget_id, swr_cookie surface, swr_obj *out) {
    static const auto fwd_ = fn<decltype(&swr_popout_new)>("swr_popout_new");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, widget_id, surface, out);
}

swr_status swr_card_new(swr_plugin *p, swr_str widget_id, uint32_t instance, swr_cookie surface, swr_obj *out) {
    static const auto fwd_ = fn<decltype(&swr_card_new)>("swr_card_new");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, widget_id, instance, surface, out);
}

swr_status swr_bar_new(swr_plugin *p, swr_str style_id, swr_cookie surface, const swr_bytes *stash , swr_obj *out) {
    static const auto fwd_ = fn<decltype(&swr_bar_new)>("swr_bar_new");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, style_id, surface, stash, out);
}

swr_status swr_page_new(swr_plugin *p, swr_str page_id, swr_cookie surface, swr_obj *out) {
    static const auto fwd_ = fn<decltype(&swr_page_new)>("swr_page_new");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, page_id, surface, out);
}

swr_status swr_obj_frame(swr_plugin *p, swr_obj o, uint64_t now_ms) {
    static const auto fwd_ = fn<decltype(&swr_obj_frame)>("swr_obj_frame");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, o, now_ms);
}

swr_status swr_obj_paint(swr_plugin *p, swr_obj o, swr_cookie canvas) {
    static const auto fwd_ = fn<decltype(&swr_obj_paint)>("swr_obj_paint");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, o, canvas);
}

swr_status swr_obj_pointer(swr_plugin *p, swr_obj o, const swr_pointer_event *e, int32_t *handled) {
    static const auto fwd_ = fn<decltype(&swr_obj_pointer)>("swr_obj_pointer");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, o, e, handled);
}

swr_status swr_obj_key(swr_plugin *p, swr_obj o, const swr_key_event *e, int32_t *handled) {
    static const auto fwd_ = fn<decltype(&swr_obj_key)>("swr_obj_key");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, o, e, handled);
}

swr_status swr_obj_control(swr_plugin *p, swr_obj o, swr_str id, const swr_control_value *v) {
    static const auto fwd_ = fn<decltype(&swr_obj_control)>("swr_obj_control");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, o, id, v);
}

swr_status swr_obj_drop(swr_plugin *p, swr_obj o) {
    static const auto fwd_ = fn<decltype(&swr_obj_drop)>("swr_obj_drop");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, o);
}

swr_status swr_bar_update(swr_plugin *p, swr_obj bar, const swr_bar_state *s) {
    static const auto fwd_ = fn<decltype(&swr_bar_update)>("swr_bar_update");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, bar, s);
}

swr_status swr_bar_hovered(swr_plugin *p, swr_obj bar, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_bar_hovered)>("swr_bar_hovered");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, bar, out);
}

swr_status swr_bar_target_rect(swr_plugin *p, swr_obj bar, swr_str target, swr_rect *out, int32_t *found) {
    static const auto fwd_ = fn<decltype(&swr_bar_target_rect)>("swr_bar_target_rect");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, bar, target, out, found);
}

swr_status swr_bar_stash(swr_plugin *p, swr_obj bar, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_bar_stash)>("swr_bar_stash");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, bar, out);
}

swr_status swr_page_height(swr_plugin *p, swr_obj page, float width, float *out) {
    static const auto fwd_ = fn<decltype(&swr_page_height)>("swr_page_height");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, page, width, out);
}
swr_status swr_app_activate(swr_plugin *p, swr_str app_id, const swr_str *args, size_t n_args) {
    static const auto fwd_ = fn<decltype(&swr_app_activate)>("swr_app_activate");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, app_id, args, n_args);
}

swr_status swr_window_new(swr_plugin *p, swr_str window_id, swr_cookie surface, swr_obj *out) {
    static const auto fwd_ = fn<decltype(&swr_window_new)>("swr_window_new");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, window_id, surface, out);
}

swr_status swr_window_close_requested(swr_plugin *p, swr_obj window, int32_t *close) {
    static const auto fwd_ = fn<decltype(&swr_window_close_requested)>("swr_window_close_requested");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, window, close);
}

swr_status swr_palette_entries(swr_plugin *p, uint32_t deadline_ms, void (*each)(void *ud, const swr_palette_entry *e), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_palette_entries)>("swr_palette_entries");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, deadline_ms, each, ud);
}

swr_status swr_palette_activate(swr_plugin *p, uint32_t deadline_ms, swr_str id, swr_str query, int32_t *open, swr_buf *app_id, swr_buf *args) {
    static const auto fwd_ = fn<decltype(&swr_palette_activate)>("swr_palette_activate");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, deadline_ms, id, query, open, app_id, args);
}

swr_status swr_ime_focus(swr_plugin *p, int32_t active, uint32_t hint, uint32_t purpose) {
    static const auto fwd_ = fn<decltype(&swr_ime_focus)>("swr_ime_focus");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, active, hint, purpose);
}

swr_status swr_ime_reset(swr_plugin *p) {
    static const auto fwd_ = fn<decltype(&swr_ime_reset)>("swr_ime_reset");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p);
}

swr_status swr_ime_key(swr_plugin *p, const swr_key_event *e, swr_ime_outcome_fn cb, void *ud) {
    static const auto fwd_ = fn<decltype(&swr_ime_key)>("swr_ime_key");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, e, cb, ud);
}

swr_status swr_ime_surrounding(swr_plugin *p, swr_str text, uint32_t cursor, int32_t *has_outcome, swr_ime_outcome_fn cb, void *ud) {
    static const auto fwd_ = fn<decltype(&swr_ime_surrounding)>("swr_ime_surrounding");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, text, cursor, has_outcome, cb, ud);
}

swr_status swr_ime_pick(swr_plugin *p, uint32_t index, swr_ime_outcome_fn cb, void *ud) {
    static const auto fwd_ = fn<decltype(&swr_ime_pick)>("swr_ime_pick");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, index, cb, ud);
}

swr_status swr_files_id(swr_plugin *p, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_files_id)>("swr_files_id");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, out);
}

swr_status swr_files_display_name(swr_plugin *p, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_files_display_name)>("swr_files_display_name");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, out);
}

swr_status swr_files_sidebar_section(swr_plugin *p, swr_buf *out) {
    static const auto fwd_ = fn<decltype(&swr_files_sidebar_section)>("swr_files_sidebar_section");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, out);
}

swr_status swr_files_sidebar_places(swr_plugin *p, void (*cb)(void *ud, const swr_files_place *items, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_files_sidebar_places)>("swr_files_sidebar_places");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, cb, ud);
}

swr_status swr_files_named_roots(swr_plugin *p, void (*cb)(void *ud, const swr_files_named_root *items, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_files_named_roots)>("swr_files_named_roots");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, cb, ud);
}

swr_status swr_files_can_handle(swr_plugin *p, swr_str path, int32_t *out) {
    static const auto fwd_ = fn<decltype(&swr_files_can_handle)>("swr_files_can_handle");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, path, out);
}

swr_status swr_files_crumbs(swr_plugin *p, swr_str path, void (*cb)(void *ud, const swr_files_crumb *items, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_files_crumbs)>("swr_files_crumbs");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, path, cb, ud);
}

swr_status swr_files_load(swr_plugin *p, swr_str path, int32_t show_hidden, int32_t *handled,
                          void (*cb)(void *ud, const swr_files_item *items, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_files_load)>("swr_files_load");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, path, show_hidden, handled, cb, ud);
}

swr_status swr_files_refresh(swr_plugin *p, int32_t *out) {
    static const auto fwd_ = fn<decltype(&swr_files_refresh)>("swr_files_refresh");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, out);
}

swr_status swr_files_panel_extras(swr_plugin *p, swr_str path, void (*cb)(void *ud, const swr_files_panel_extra *items, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_files_panel_extras)>("swr_files_panel_extras");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, path, cb, ud);
}

swr_status swr_files_context_menu_items(swr_plugin *p, const swr_str *paths, size_t n_paths, swr_str current_dir,
                                        void (*cb)(void *ud, const swr_files_menu_item *items, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_files_context_menu_items)>("swr_files_context_menu_items");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, paths, n_paths, current_dir, cb, ud);
}

swr_status swr_files_execute_action(swr_plugin *p, swr_str action_id, const swr_str *paths, size_t n_paths, swr_str current_dir, int32_t *handled) {
    static const auto fwd_ = fn<decltype(&swr_files_execute_action)>("swr_files_execute_action");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, action_id, paths, n_paths, current_dir, handled);
}

swr_status swr_files_tick(swr_plugin *p) {
    static const auto fwd_ = fn<decltype(&swr_files_tick)>("swr_files_tick");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p);
}

swr_status swr_files_on_service_start(swr_plugin *p) {
    static const auto fwd_ = fn<decltype(&swr_files_on_service_start)>("swr_files_on_service_start");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p);
}

swr_status swr_files_settings_pages(swr_plugin *p, void (*cb)(void *ud, const swr_files_settings_page *items, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_files_settings_pages)>("swr_files_settings_pages");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, cb, ud);
}

swr_status swr_archive_extensions(swr_plugin *p, void (*cb)(void *ud, const swr_str *exts, size_t n), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_archive_extensions)>("swr_archive_extensions");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, cb, ud);
}

swr_status swr_archive_open(swr_plugin *p, uint32_t handle, swr_str archive_name, swr_str password,
                            void (*cb)(void *ud, const swr_archive_meta *meta), void *ud, swr_buf *err) {
    static const auto fwd_ = fn<decltype(&swr_archive_open)>("swr_archive_open");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, handle, archive_name, password, cb, ud, err);
}

swr_status swr_archive_close(swr_plugin *p, uint32_t handle) {
    static const auto fwd_ = fn<decltype(&swr_archive_close)>("swr_archive_close");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, handle);
}

swr_status swr_archive_list_dir(swr_plugin *p, uint32_t handle, swr_str inner_path, int32_t show_hidden,
                                void (*cb)(void *ud, const swr_archive_entry *items, size_t n), void *ud, swr_buf *err) {
    static const auto fwd_ = fn<decltype(&swr_archive_list_dir)>("swr_archive_list_dir");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, handle, inner_path, show_hidden, cb, ud, err);
}

swr_status swr_archive_peek_entry(swr_plugin *p, uint32_t handle, swr_str inner_path, uint32_t max_bytes,
                                  swr_buf *out, swr_buf *err) {
    static const auto fwd_ = fn<decltype(&swr_archive_peek_entry)>("swr_archive_peek_entry");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, handle, inner_path, max_bytes, out, err);
}

swr_status swr_archive_extract(swr_plugin *p, uint32_t handle, swr_str inner_path, uint32_t job,
                               void (*cb)(void *ud, const swr_archive_job_result *res), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_archive_extract)>("swr_archive_extract");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, handle, inner_path, job, cb, ud);
}

swr_status swr_archive_verify(swr_plugin *p, uint32_t handle, uint32_t job,
                              void (*cb)(void *ud, const swr_archive_job_result *res), void *ud) {
    static const auto fwd_ = fn<decltype(&swr_archive_verify)>("swr_archive_verify");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, handle, job, cb, ud);
}

swr_status swr_archive_inspect(swr_plugin *p, uint32_t handle,
                               void (*cb)(void *ud, const swr_inspector_doc *doc), void *ud, swr_buf *err) {
    static const auto fwd_ = fn<decltype(&swr_archive_inspect)>("swr_archive_inspect");
    if (!fwd_) return SWR_DEAD;
    return fwd_(p, handle, cb, ud, err);
}

swr_status swr_spatial_start(swr_plugin *p, uint32_t rate, uint32_t output, uint32_t most, uint32_t deadline_ms, uint32_t *latency, swr_buf *err) {
    static const auto fwd_ = fn<decltype(&swr_spatial_start)>("swr_spatial_start");
    if (!fwd_) return SWR_BAD_ARG;
    return fwd_(p, rate, output, most, deadline_ms, latency, err);
}

swr_status swr_spatial_process(swr_plugin *p, const swr_spatial_place *at, const float *left, const float *right, float *out_left, float *out_right, uint32_t n, uint32_t deadline_ms) {
    static const auto fwd_ = fn<decltype(&swr_spatial_process)>("swr_spatial_process");
    if (!fwd_) return SWR_BAD_ARG;
    return fwd_(p, at, left, right, out_left, out_right, n, deadline_ms);
}

swr_status swr_spatial_reset(swr_plugin *p) {
    static const auto fwd_ = fn<decltype(&swr_spatial_reset)>("swr_spatial_reset");
    if (!fwd_) return SWR_BAD_ARG;
    return fwd_(p);
}
}  // extern "C"
