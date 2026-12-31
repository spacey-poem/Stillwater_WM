//! The functions behind `ms_host`: what a plugin can ask of the compositor.
//! Each one gets the compositor's `State` back from `ctx` (set before
//! every call into the plugin; the event loop is single-threaded).

use smithay::utils::{Logical, Rectangle};
use std::ffi::{c_char, c_int, c_void};

use stillwater_common::ipc::{LayerStyle, Rect, Request};

use super::abi::*;
use crate::input::Action;
use crate::state::State;

/// # Safety
/// `ctx` is the `State` pointer the host set before calling the plugin.
unsafe fn st<'a>(ctx: *mut c_void) -> &'a mut State {
    &mut *(ctx as *mut State)
}

pub fn vtable() -> MsHost {
    MsHost {
        abi_version: ABI_VERSION,
        size: std::mem::size_of::<MsHost>() as u32,
        ctx: std::ptr::null_mut(),
        log: h_log,
        stash: h_stash,
        time_ms: h_time_ms,
        timer_start: h_timer_start,
        timer_cancel: h_timer_cancel,
        spawn: h_spawn,
        request_reload: h_request_reload,
        window_activate: h_window_activate,
        window_close: h_window_close,
        window_set_minimized: h_window_set_minimized,
        window_set_maximized: h_window_set_maximized,
        window_set_fullscreen: h_window_set_fullscreen,
        window_set_floating: h_window_set_floating,
        window_move_to_workspace: h_window_move_to_workspace,
        workspace_activate: h_workspace_activate,
        overview_set: h_overview_set,
        action: h_action,
        reserve_area: h_reserve_area,
        layer_style: h_layer_style,
        hero_origin: h_hero_origin,
        dock_icon: h_dock_icon,
        app_icon: h_app_icon,
        request_json: h_request_json,
        socket_listen: h_socket_listen,
        socket_send: h_socket_send,
        socket_close: h_socket_close,
        socket_set_tag: h_socket_set_tag,
        proto_global: h_proto_global,
        proto_send: h_proto_send,
        proto_create: h_proto_create,
        proto_destroy: h_proto_destroy,
        proto_error: h_proto_error,
        proto_set_tag: h_proto_set_tag,
        surface_info: h_surface_info,
        client_pid: h_client_pid,
        item_set: h_item_set,
        shadow_params: h_shadow_params,
        rim_params: h_rim_params,
        blur_params: h_blur_params,
        light_params: h_light_params,
        process_spawn: h_process_spawn,
        process_signal: h_process_signal,
        camera_set: h_camera_set,
        node_create: h_node_create,
        node_set: h_node_set,
        node_destroy: h_node_destroy,
        item_shape: h_item_shape,
        pointer_grab_end: h_pointer_grab_end,
        node_snapshot: h_node_snapshot,
        space_at: h_space_at,
        process_pid: h_process_pid,
        workspace_insert: h_workspace_insert,
        workspace_remove: h_workspace_remove,
        input_config: h_input_config,
        proto_global_allow: h_proto_global_allow,
        capture_blank: h_capture_blank,
        luminance_watch: h_luminance_watch,
        surface_capture: h_surface_capture,
        socket_send_fd: h_socket_send_fd,
        input_popup_pin: h_input_popup_pin,
        pointer_grab_begin: h_pointer_grab_begin,
        item_reveal: h_item_reveal,
        node_picture: h_node_picture,
        motion_takeover: h_motion_takeover,
        workspace_axis: h_workspace_axis,
        overview_scrub: h_overview_scrub,
        pid_uid: h_pid_uid,
        owner_set: h_owner_set,
        owner_get: h_owner_get,
        wayland_listen_fd: h_wayland_listen_fd,
        socket_listen_fd: h_socket_listen_fd,
        item_reveal_outline: h_item_reveal_outline,
        idle_inhibit: h_idle_inhibit,
        key_hold: h_key_hold,
        key_hold_end: h_key_hold_end,
        window_open: h_window_open,
        camera_params: h_camera_params,
        pointer_focus: h_pointer_focus,
        node_pixels: h_node_pixels,
        strip_slot: h_strip_slot,
        item_fx_opacity: h_item_fx_opacity,
        node_attach: h_node_attach,
        output_gamma: h_output_gamma,
        shroud_set: h_shroud_set,
        item_shroud: h_item_shroud,
        idle_inhibited: h_idle_inhibited,
        session_locked: h_session_locked,
        canvas_size: h_canvas_size,
        canvas_damage: h_canvas_damage,
        gl_proc: h_gl_proc,
        gl_make_current: h_gl_make_current,
        fd_watch: h_fd_watch,
        fd_unwatch: h_fd_unwatch,
        icon_rgba: h_icon_rgba,
        node_view: h_node_view,
        node_bloom: h_node_bloom,
        key_repeat: h_key_repeat,
        dnd_start: h_dnd_start,
        node_drop: h_node_drop,
        output_capture: h_output_capture,
        record_size: h_record_size,
        record_start: h_record_start,
        record_stop: h_record_stop,
        key_char: h_key_char,
        wallpaper_set: h_wallpaper_set,
        pointer_node: h_pointer_node,
        cursor_hide: h_cursor_hide,
        node_texture: h_node_texture,
        clipboard_set: h_clipboard_set,
        canvas_backdrop: h_canvas_backdrop,
        lens_params: h_lens_params,
        region_rects: h_region_rects,
        item_glass_boxes: h_item_glass_boxes,
        key_tap: h_key_tap,
        shadow_heights: h_shadow_heights,
        window_ping: h_window_ping,
        gl_worker_context: h_gl_worker_context,
        gl_worker_bind: h_gl_worker_bind,
        gl_worker_destroy: h_gl_worker_destroy,
        canvas_async: h_canvas_async,
        canvas_ready: h_canvas_ready,
        cursor_named: h_cursor_named,
        paper_grain: h_paper_grain,
        node_reveal_size: h_node_reveal_size,
        node_fused_edges: h_node_fused_edges,
        cursor_config: h_cursor_config,
        node_span: h_node_span,
        item_rect_f: h_item_rect_f,
        node_rect_f: h_node_rect_f,
        node_shapes_f: h_node_shapes_f,
        item_reveal_f: h_item_reveal_f,
        node_picture_f: h_node_picture_f,
        activation_token_new: h_activation_token_new,
        window_sandbox: h_window_sandbox,
        proto_global_sandboxed: h_proto_global_sandboxed,
        node_edge_outline: h_node_edge_outline,
        frame_request: h_frame_request,
        item_edge_outline: h_item_edge_outline,
        key_modes: h_key_modes,
        capture_clients: h_capture_clients,
        capture_grant: h_capture_grant,
        window_identifier: h_window_identifier,
        set_keymap: h_set_keymap,
        remote_input: h_remote_input,
        remote_input_now: h_remote_input_now,
        pointer_warp: h_pointer_warp,
        window_damage: h_window_damage,
        window_read: h_window_read,
        window_read_open: h_window_read_open,
        window_page_only: h_window_page_only,
        window_scroll: h_window_scroll,
        window_capture_hide: h_window_capture_hide,
        secure_input: h_secure_input,
        test_input: h_test_input,
        window_min_size: h_window_min_size,
        window_popups_dismiss: h_window_popups_dismiss,
        dnd_active: h_dnd_active,
        glass_view: h_glass_view,
        handle_next: h_handle_next,
        now: h_now,
        key_rules: h_key_rules,
        key_answer: h_key_answer,
        input_rules: h_input_rules,
        answer: h_answer,
        dnd_accept: h_dnd_accept,
        replay: h_replay,
        window_hold: h_window_hold,
        window_placed: h_window_placed,
        command_answer: h_command_answer,
        canvas_device: h_canvas_device,
        canvas_buffer: h_canvas_buffer,
        canvas_show: h_canvas_show,
        node_share: h_node_share,
        node_follow: h_node_follow,
        camera_follow: h_camera_follow,
        gpu_time: h_gpu_time,
        person_set: h_person_set,
        client_add: h_client_add,
        desk_add: h_desk_add,
        desk_remove: h_desk_remove,
        desk_say: h_desk_say,
        node_desk: h_node_desk,
        glass_from: h_glass_from,
        item_frame: h_item_frame,
        place_share: h_place_share,
        window_input: h_window_input,
        node_glass: h_node_glass,
        screen_inset: h_screen_inset,
        node_fingers: h_node_fingers,
        window_game: h_window_game,
        window_popups_at: h_window_popups_at,
        window_float_at: h_window_float_at,
        touch_edges: h_touch_edges,
    }
}

/// When the client's unanswered ping went out: kept in the xdg_wm_base's
/// own user data, so it goes away with the client.
struct PingSent(std::cell::Cell<Option<std::time::Instant>>);

/// window_ping: xdg_wm_base.ping to the window's client unless one is still
/// out. 0 sent, >0 ms the outstanding one has waited, -1 no window / dead.
/// smithay clears its pending serial on the pong, which is how an answer
/// shows: the next call can send again.
unsafe extern "C" fn h_window_ping(ctx: *mut c_void, id: u64) -> i64 {
    let s = st(ctx);
    let waited = window_ping(s, id);
    // Told as well, for a plugin that doesn't wait for answers.
    let uid = s.desk_uid();
    s.loop_handle.insert_idle(move |state| {
        state.on_desk(uid, |s| {
            s.plugin_call(|m| {
                if let Some(f) = m.window_pinged {
                    unsafe { f(m.this, id, waited) }
                }
            })
        });
    });
    waited
}

fn window_ping(s: &mut State, id: u64) -> i64 {
    use smithay::wayland::shell::PingError;
    let Some(w) = s.wm.get(id) else { return -1 };
    let client = w.toplevel().client();
    let sent = |c: &smithay::wayland::shell::xdg::ShellClient| {
        c.with_data(|d| {
            d.insert_if_missing(|| PingSent(std::cell::Cell::new(None)));
            d.get::<PingSent>().and_then(|p| p.0.get())
        })
        .ok()
        .flatten()
    };
    match client.send_ping(smithay::utils::SERIAL_COUNTER.next_serial()) {
        Ok(()) => {
            let _ = client.with_data(|d| {
                d.insert_if_missing(|| PingSent(std::cell::Cell::new(None)));
                if let Some(p) = d.get::<PingSent>() {
                    p.0.set(Some(std::time::Instant::now()));
                }
            });
            0
        }
        Err(PingError::PingAlreadyPending(_)) => match sent(&client) {
            Some(t) => (t.elapsed().as_millis() as i64).max(1),
            None => 1,
        },
        Err(_) => -1,
    }
}

unsafe extern "C" fn h_log(_ctx: *mut c_void, level: c_int, msg: MsStr) {
    let m = msg.string();
    match level {
        0 => tracing::error!(target: "plugin", "{m}"),
        1 => tracing::warn!(target: "plugin", "{m}"),
        2 => tracing::info!(target: "plugin", "{m}"),
        _ => tracing::debug!(target: "plugin", "{m}"),
    }
}

unsafe extern "C" fn h_stash(ctx: *mut c_void, data: *const c_void, len: usize) {
    let bytes = if data.is_null() { &[][..] } else { std::slice::from_raw_parts(data as *const u8, len) };
    st(ctx).plugin.stash = bytes.to_vec();
}

unsafe extern "C" fn h_time_ms(ctx: *mut c_void) -> u64 {
    st(ctx).start.elapsed().as_millis() as u64
}

unsafe extern "C" fn h_timer_start(ctx: *mut c_void, ms: u32, repeat: u32) -> Handle {
    st(ctx).plugin_timer_start(ms, repeat != 0)
}

unsafe extern "C" fn h_timer_cancel(ctx: *mut c_void, timer: Handle) {
    st(ctx).plugin_timer_cancel(timer);
}

unsafe extern "C" fn h_spawn(ctx: *mut c_void, command: MsStr) -> u32 {
    st(ctx).spawn(&command.string()).unwrap_or(0)
}

unsafe extern "C" fn h_request_reload(ctx: *mut c_void) {
    st(ctx).plugin.reload_pending = true;
}

unsafe extern "C" fn h_window_activate(ctx: *mut c_void, id: u64) {
    st(ctx).handle_request(Request::Activate { id });
}

unsafe extern "C" fn h_window_close(ctx: *mut c_void, id: u64) {
    st(ctx).handle_request(Request::Close { id });
}

/// A plugin call that may change what shows (State::asked).
fn asked(s: &mut State, what: &'static str, changed: bool) {
    s.asked(what, changed);
}

unsafe extern "C" fn h_window_set_minimized(ctx: *mut c_void, id: u64, on: u32) {
    let s = st(ctx);
    if s.wm.get(id).is_some_and(|w| w.minimized != (on != 0)) {
        s.wm.set_minimized(id, on != 0);
        s.focus_changed_by_wm();
        s.needs_redraw = true;
    }
}

unsafe extern "C" fn h_window_set_maximized(ctx: *mut c_void, id: u64, on: u32) {
    let s = st(ctx);
    if s.wm.get(id).is_some_and(|w| w.maximized != (on != 0)) {
        s.wm.toggle_maximize(id);
        s.needs_redraw = true;
    }
}

unsafe extern "C" fn h_window_set_fullscreen(ctx: *mut c_void, id: u64, on: u32) {
    let s = st(ctx);
    if s.wm.get(id).is_some_and(|w| w.fullscreen != (on != 0)) {
        s.wm.set_fullscreen(id, on != 0);
        s.needs_redraw = true;
    }
}

unsafe extern "C" fn h_window_set_floating(ctx: *mut c_void, id: u64, on: u32) {
    let s = st(ctx);
    if s.wm.get(id).is_some_and(|w| w.floating != (on != 0)) {
        s.wm.toggle_floating(id);
        s.needs_redraw = true;
    }
}

unsafe extern "C" fn h_window_move_to_workspace(ctx: *mut c_void, id: u64, ws: u32) {
    st(ctx).handle_request(Request::MoveToWorkspace { id, index: ws as usize });
}

unsafe extern "C" fn h_workspace_activate(ctx: *mut c_void, ws: u32) {
    st(ctx).handle_request(Request::SetWorkspace { index: ws as usize });
}

unsafe extern "C" fn h_overview_set(ctx: *mut c_void, on: u32) {
    let s = st(ctx);
    // The plugin's own overview (MS_TAKE_OVERVIEW): nothing for the core to do.
    if s.wm.takeover & TAKE_OVERVIEW != 0 {
        return;
    }
    if s.wm.overview_on != (on != 0) {
        s.do_action(Action::Overview);
    }
}

unsafe extern "C" fn h_action(ctx: *mut c_void, name: MsStr, a: i32, b: i32) -> c_int {
    let name = name.string();
    let Some(action) = Action::from_name(&name, a, b) else {
        tracing::warn!(target: "plugin", "unknown action {name:?}");
        return 0;
    };
    st(ctx).do_action(action);
    1
}

unsafe extern "C" fn h_reserve_area(ctx: *mut c_void, top: i32, right: i32, bottom: i32, left: i32) {
    let s = st(ctx);
    let r = [top.max(0), right.max(0), bottom.max(0), left.max(0)];
    if s.wm.reserved != r {
        s.wm.reserved = r;
        s.update_usable_area();
    }
}

unsafe extern "C" fn h_layer_style(ctx: *mut c_void, ns: MsStr, style: *const MsLayerStyle) {
    let s = st(ctx);
    let ns = ns.string();
    let changed = if style.is_null() {
        s.wm.layer_styles.remove(&ns).is_some()
    } else {
        let st = &*style;
        let new = LayerStyle { radius: st.radius, level: st.level, blur: st.blur != 0, rim: st.rim != 0, hero: st.hero != 0 };
        s.wm.layer_styles.insert(ns, new) != Some(new)
    };
    asked(s, "layer_style", changed);
}

unsafe extern "C" fn h_hero_origin(ctx: *mut c_void, ns: MsStr, r: MsRect) {
    st(ctx).wm.hero_origins.insert(ns.string(), [r.x as f32, r.y as f32, r.w as f32, r.h as f32]);
}

unsafe extern "C" fn h_dock_icon(ctx: *mut c_void, app_id: MsStr, r: MsRect) {
    let s = st(ctx);
    let app = app_id.string();
    if r.w <= 0 || r.h <= 0 {
        s.wm.dock_icons.remove(&app);
    } else {
        s.wm.dock_icons.insert(app, Rect { x: r.x, y: r.y, w: r.w, h: r.h });
    }
}

unsafe extern "C" fn h_app_icon(ctx: *mut c_void, app_id: MsStr, path: MsStr) {
    st(ctx).set_app_icons(vec![(app_id.string(), path.string())]);
}

unsafe extern "C" fn h_request_json(ctx: *mut c_void, json: MsStr, reply: Option<ReplyFn>, user: *mut c_void) -> c_int {
    let text = json.string();
    let req = match serde_json::from_str::<Request>(text.trim()) {
        Ok(r) => r,
        Err(e) => {
            tracing::warn!(target: "plugin", "request_json: {e}: {text}");
            return 0;
        }
    };
    let events = st(ctx).handle_request(req);
    if let Some(reply) = reply {
        for ev in events {
            let line = serde_json::to_string(&ev).unwrap_or_default();
            reply(user, MsStr::new(&line));
        }
    }
    1
}

unsafe extern "C" fn h_socket_listen(ctx: *mut c_void, path: MsStr) -> Handle {
    st(ctx).plugin_socket_listen(&path.string())
}

unsafe extern "C" fn h_socket_send(ctx: *mut c_void, conn: Handle, data: *const c_void, len: usize) -> c_int {
    let bytes = if data.is_null() { &[][..] } else { std::slice::from_raw_parts(data as *const u8, len) };
    st(ctx).plugin_socket_send(conn, bytes) as c_int
}

unsafe extern "C" fn h_socket_close(ctx: *mut c_void, conn: Handle) {
    st(ctx).plugin_socket_close(conn);
}

unsafe extern "C" fn h_socket_set_tag(ctx: *mut c_void, conn: Handle, tag: MsStr) {
    if let Some(c) = st(ctx).plugin.sockets.conns.get_mut(&conn) {
        c.tag = tag.bytes().to_vec();
    }
}

unsafe extern "C" fn h_proto_global(ctx: *mut c_void, xml: MsStr, iface: MsStr, version: u32) -> Handle {
    st(ctx).plugin_proto_global(&xml.string(), &iface.string(), version)
}

unsafe extern "C" fn h_proto_send(ctx: *mut c_void, obj: Handle, opcode: u32, args: *const MsArg, n: u32) -> c_int {
    let args = if args.is_null() || n == 0 { &[][..] } else { std::slice::from_raw_parts(args, n as usize) };
    st(ctx).plugin_proto_send(obj, opcode, args) as c_int
}

unsafe extern "C" fn h_proto_create(ctx: *mut c_void, client: Handle, iface: MsStr, version: u32) -> Handle {
    st(ctx).plugin_proto_create(client, &iface.string(), version)
}

unsafe extern "C" fn h_proto_destroy(ctx: *mut c_void, obj: Handle) {
    st(ctx).plugin_proto_destroy(obj);
}

unsafe extern "C" fn h_proto_error(ctx: *mut c_void, obj: Handle, code: u32, message: MsStr) {
    st(ctx).plugin_proto_error(obj, code, &message.string());
}

unsafe extern "C" fn h_proto_set_tag(ctx: *mut c_void, obj: Handle, tag: MsStr) {
    if let Some(o) = st(ctx).plugin.bridge.objects.get_mut(&obj) {
        o.tag = tag.bytes().to_vec();
    }
}

unsafe extern "C" fn h_surface_info(ctx: *mut c_void, surface: Handle, out: *mut MsSurfaceInfo) -> c_int {
    if out.is_null() {
        return 0;
    }
    match st(ctx).plugin_surface_info(surface) {
        Some(info) => {
            *out = info;
            1
        }
        None => 0,
    }
}

unsafe extern "C" fn h_client_pid(ctx: *mut c_void, client: Handle) -> u32 {
    let s = st(ctx);
    s.plugin.handles.client_id(client).map(|c| s.client_pid(&c)).unwrap_or(0)
}

unsafe extern "C" fn h_item_set(ctx: *mut c_void, surface: Handle, item: *const MsItem) -> c_int {
    if item.is_null() {
        return 0;
    }
    st(ctx).plugin_item_set(surface, &*item, None) as c_int
}

/// item_rect_f: item_set with MS_ITEM_RECT alone, fractions kept.
unsafe extern "C" fn h_item_rect_f(ctx: *mut c_void, surface: Handle, rect: *const MsFRect, curve: u32, firm: u32) -> c_int {
    let Some(r) = rect.as_ref().and_then(frect_of) else { return 0 };
    // Safety: every field of ms_item is an integer, a float or zero-able.
    let mut item: MsItem = std::mem::zeroed();
    item.set = ITEM_RECT;
    item.curve = curve;
    item.firm = firm;
    st(ctx).plugin_item_set(surface, &item, Some(r)) as c_int
}

unsafe extern "C" fn h_shadow_params(ctx: *mut c_void, p: *const MsShadowParams) {
    let Some(p) = p.as_ref() else { return };
    let s = st(ctx);
    let before = s.fx.shadow_cfg.clone();
    let c = &mut s.fx.shadow_cfg;
    c.blur_per_z = p.blur_per_z.max(0.0);
    c.offset_per_z = p.offset_per_z;
    c.alpha = p.alpha.clamp(0.0, 1.0);
    c.ambient = p.ambient.clamp(0.0, 1.0);
    let changed = s.fx.shadow_cfg != before;
    asked(s, "shadow_params", changed);
}

/// shadow_heights: the plugin's window and popout z (its zForLevel), so the
/// core's levels (and the far glass split, render::Fx::far_z) match the
/// heights the plugin places things at.
unsafe extern "C" fn h_shadow_heights(ctx: *mut c_void, window_z: f32, popout_z: f32) {
    if !window_z.is_finite() || !popout_z.is_finite() {
        return;
    }
    let s = st(ctx);
    let before = s.fx.shadow_cfg.clone();
    let c = &mut s.fx.shadow_cfg;
    c.window_z = window_z.max(0.0);
    c.popout_z = popout_z.max(c.window_z);
    let changed = s.fx.shadow_cfg != before;
    asked(s, "shadow_heights", changed);
}

unsafe extern "C" fn h_rim_params(ctx: *mut c_void, p: *const MsRimParams) {
    let Some(p) = p.as_ref() else { return };
    let s = st(ctx);
    let before = s.fx.rim_cfg.clone();
    let c = &mut s.fx.rim_cfg;
    c.specular = p.specular;
    c.shininess = p.shininess.max(0.01);
    c.back_light = p.back_light;
    c.focus_tint = p.focus_tint.clamp(0.0, 1.0);
    c.lift = p.lift.clamp(0.0, 1.0);
    c.focus_color = p.focus_color;
    // The bloom lives with the live tuning (the shell's sliders).
    let mut t = s.wm.tuning;
    t.bloom_strength = p.bloom_strength;
    t.bloom_px = p.bloom_px;
    t.bloom_tail = p.bloom_tail;
    t.bloom_back = p.bloom_back;
    t.bloom_reflect = p.bloom_reflect;
    t.bloom_all_sides = p.bloom_all_sides != 0;
    // set_tuning tells the shell and redraws: only for a change.
    let tuned = t.clamped() != s.wm.tuning;
    if tuned {
        s.set_tuning(t);
    }
    let changed = tuned || s.fx.rim_cfg != before;
    asked(s, "rim_params", changed);
}

unsafe extern "C" fn h_lens_params(ctx: *mut c_void, p: *const MsLensParams) {
    let Some(p) = p.as_ref() else { return };
    let s = st(ctx);
    let new = crate::config::LensConfig {
        band: p.band.clamp(0.0, 64.0),
        bend: p.bend.clamp(0.0, 64.0),
        curve: p.curve.clamp(1.0, 8.0),
        rgb_split: p.rgb_split != 0,
    };
    let changed = s.fx.lens_cfg != new;
    s.fx.lens_cfg = new;
    asked(s, "lens_params", changed);
}

/// region_rects: a wl_region's added rectangles; with subtractions, their
/// bounding box alone.
unsafe extern "C" fn h_region_rects(ctx: *mut c_void, region: Handle, out: *mut MsRect, cap: u32) -> u32 {
    let rects = st(ctx).plugin_region(region);
    if !out.is_null() {
        for (i, r) in rects.iter().take(cap as usize).enumerate() {
            *out.add(i) = *r;
        }
    }
    rects.len() as u32
}

impl State {
    /// A wl_region's rectangles: those that add, or one round them all when others subtract.
    pub fn plugin_region(&self, region: Handle) -> Vec<MsRect> {
        use smithay::reexports::wayland_server::protocol::wl_region::WlRegion;
        use smithay::reexports::wayland_server::Resource;
        use smithay::wayland::compositor::{get_region_attributes, RectangleKind};
        let Some(id) = self.plugin.handles.object_id(region).filter(|id| id.interface().name == "wl_region") else { return Vec::new() };
        let Ok(region) = WlRegion::from_id(&self.display_handle, id) else { return Vec::new() };
        let attrs = get_region_attributes(&region);
        let mut rects: Vec<Rectangle<i32, Logical>> =
            attrs.rects.iter().filter(|(k, r)| matches!(k, RectangleKind::Add) && r.size.w > 0 && r.size.h > 0).map(|(_, r)| *r).collect();
        if rects.len() > 1 && attrs.rects.iter().any(|(k, _)| matches!(k, RectangleKind::Subtract)) {
            rects = vec![rects.iter().skip(1).fold(rects[0], |a, r| a.merge(*r))];
        }
        rects.iter().map(|r| MsRect { x: r.loc.x, y: r.loc.y, w: r.size.w, h: r.size.h }).collect()
    }

    /// The surface the pointer is on (its root), 0 if none.
    pub fn plugin_pointer_focus(&mut self) -> Handle {
        let pos = self.pointer.current_location();
        match self.surface_under(pos) {
            Some((surface, _)) => {
                let root = crate::state::root_surface(&surface);
                self.plugin.handles.object(&smithay::reexports::wayland_server::Resource::id(&root))
            }
            None => 0,
        }
    }
}

unsafe extern "C" fn h_item_glass_boxes(ctx: *mut c_void, surface: Handle, boxes: *const MsRect, n: u32) -> c_int {
    let n = if boxes.is_null() { 0 } else { (n as usize).min(crate::scene::MAX_GLASS_BOXES) };
    let boxes: Vec<[f32; 4]> = (0..n).map(|i| rect_of(&*boxes.add(i))).filter(|b| b[2] > 0.0 && b[3] > 0.0).collect();
    st(ctx).plugin_item_glass_boxes(surface, boxes) as c_int
}

unsafe extern "C" fn h_item_frame(ctx: *mut c_void, surface: Handle, top: f32, tl: f32, tr: f32, br: f32, bl: f32) -> c_int {
    let c = [tl, tr, br, bl];
    let corners = c.iter().all(|v| v.is_finite() && *v >= 0.0).then(|| c.map(|v| v.min(4096.0)));
    let top = if top.is_finite() { top.clamp(0.0, 4096.0) } else { 0.0 };
    st(ctx).plugin_item_frame(surface, top, corners) as c_int
}

unsafe extern "C" fn h_place_share(ctx: *mut c_void, conn: Handle, slot: u32, item: Handle, part: *const MsFRect) {
    let part = part.as_ref().map(|p| [p.x, p.y, p.w, p.h]).filter(|p| p.iter().all(|v| v.is_finite()));
    st(ctx).plugin_place_share(conn, slot, item, part);
}

unsafe extern "C" fn h_blur_params(ctx: *mut c_void, p: *const MsBlurParams) {
    let Some(p) = p.as_ref() else { return };
    let s = st(ctx);
    let before = s.fx.blur_cfg.clone();
    let c = &mut s.fx.blur_cfg;
    c.radius = p.radius.max(0.0);
    c.passes = p.passes.clamp(1, 6);
    c.noise = p.noise.max(0.0);
    c.brightness = p.brightness;
    c.contrast = p.contrast;
    c.saturation = p.saturation;
    // The desktop picture notices radius/passes changes and remakes itself.
    let changed = s.fx.blur_cfg != before;
    asked(s, "blur_params", changed);
}

unsafe extern "C" fn h_light_params(ctx: *mut c_void, p: *const MsLightParams) {
    let Some(p) = p.as_ref() else { return };
    let s = st(ctx);
    let len = (p.to_light_x * p.to_light_x + p.to_light_y * p.to_light_y).sqrt();
    let before = s.fx.shadow_cfg.clone();
    let c = &mut s.fx.shadow_cfg;
    if len > 1e-4 {
        c.to_light = [p.to_light_x / len, p.to_light_y / len];
    }
    c.spread = p.spread.clamp(0.05, 8.0);
    let changed = s.fx.shadow_cfg != before;
    asked(s, "light_params", changed);
}

unsafe extern "C" fn h_process_spawn(ctx: *mut c_void, command: MsStr, tag: MsStr) -> Handle {
    let s = st(ctx);
    let Some(child) = s.spawn_child(&command.string()) else { return 0 };
    let h = s.plugin.handles.fresh();
    s.plugin.processes.insert(h, super::Process { child, tag: tag.string().into_bytes() });
    h
}

unsafe extern "C" fn h_process_signal(ctx: *mut c_void, process: Handle, signal: c_int) -> c_int {
    let Some(p) = st(ctx).plugin.processes.get(&process) else { return 0 };
    (libc::kill(p.child.id() as i32, signal) == 0) as c_int
}

unsafe extern "C" fn h_camera_set(ctx: *mut c_void, position: f32, zoom: f32, _reserved: u32, follow: u32) {
    let s = st(ctx);
    let w = &s.wm;
    let before = (w.camera.target, w.camera.value, w.overview.target, w.overview.value, w.active_ws, w.free_scroll);
    s.plugin_camera(position, zoom, follow != 0);
    let w = &s.wm;
    let changed = before != (w.camera.target, w.camera.value, w.overview.target, w.overview.value, w.active_ws, w.free_scroll);
    asked(s, "camera_set", changed);
}

/// ms_curve → the motion table's curve (None: the core's choice).
fn curve_of(c: u32) -> Option<stillwater_common::motion::Curve> {
    use stillwater_common::motion::Curve;
    Some(match c {
        1 => Curve::WindowMorph,
        2 => Curve::WindowResize,
        3 => Curve::WindowOpen,
        4 => Curve::Minimize,
        5 => Curve::Workspace,
        6 => Curve::Overview,
        7 => Curve::Hero,
        8 => Curve::WindowFade,
        _ => return None,
    })
}

/// The record itself: State::plugin_now() fills it in before each call.
unsafe extern "C" fn h_now(ctx: *mut c_void) -> *const MsNow {
    &*st(ctx).plugin.now
}

/// The keys the plugin may want from now on (crate::key_rules).
unsafe extern "C" fn h_key_rules(ctx: *mut c_void, rules: *const MsKeyRule, count: u32) {
    let rules = if rules.is_null() || count == 0 { &[] } else { std::slice::from_raw_parts(rules, count as usize) };
    st(ctx).key_rules_set(rules.to_vec());
}

/// Which swipes and scrolls are the plugin's (crate::asks).
unsafe extern "C" fn h_input_rules(ctx: *mut c_void, swipe_fingers: u32, every_axis: u32) {
    st(ctx).asks.rules = Some((swipe_fingers, every_axis != 0));
}

/// The answer to ask.
unsafe extern "C" fn h_answer(ctx: *mut c_void, serial: u64, yes: u32) {
    st(ctx).answer(serial, yes != 0);
}

/// What the plugin makes of the drag over one of its nodes (dnd_at).
unsafe extern "C" fn h_dnd_accept(ctx: *mut c_void, node: Handle, mime: u32, action: u32) {
    st(ctx).dnd_accept(node, mime, action);
}

unsafe extern "C" fn h_replay(ctx: *mut c_void) {
    st(ctx).plugin_replay_now();
}

/// New windows' first configures wait for window_placed, `ms` at most (crate::asks).
unsafe extern "C" fn h_window_hold(ctx: *mut c_void, ms: u32) {
    st(ctx).asks.hold = (ms > 0).then(|| std::time::Duration::from_millis(ms.min(1000) as u64));
}

unsafe extern "C" fn h_window_placed(ctx: *mut c_void, id: u64) {
    st(ctx).window_release(id, false);
}

/// The answer to command_ask.
unsafe extern "C" fn h_command_answer(ctx: *mut c_void, serial: u64, text: MsStr) {
    st(ctx).ipc_command_answer(serial, text.string());
}

/// Where another process may paint canvases for us (plugin::outer).
unsafe extern "C" fn h_canvas_device(ctx: *mut c_void, node: *mut c_char, cap: u32, mods: *mut u64, most: u32) -> u32 {
    let Some((path, list)) = st(ctx).plugin_canvas_device() else { return 0 };
    if node.is_null() || mods.is_null() || path.len() + 1 > cap as usize {
        return 0;
    }
    std::ptr::copy_nonoverlapping(path.as_ptr() as *const c_char, node, path.len());
    *node.add(path.len()) = 0;
    let n = list.len().min(most as usize);
    std::ptr::copy_nonoverlapping(list.as_ptr(), mods, n);
    n as u32
}

unsafe extern "C" fn h_canvas_buffer(ctx: *mut c_void, node: Handle, buffer: u32, fd: c_int, stride: u32, offset: u32, modifier: u64) -> c_int {
    if fd < 0 || buffer == 0 {
        return 0;
    }
    let Ok(fd) = std::os::fd::BorrowedFd::borrow_raw(fd).try_clone_to_owned() else { return 0 };
    st(ctx).plugin_canvas_buffer(node, buffer, fd, stride, offset, modifier) as c_int
}

unsafe extern "C" fn h_canvas_show(ctx: *mut c_void, node: Handle, buffer: u32, rects: *const MsRect, n: u32) -> c_int {
    let rects = if rects.is_null() || n == 0 { &[] } else { std::slice::from_raw_parts(rects, n as usize) };
    st(ctx).plugin_canvas_show(node, buffer, rects) as c_int
}

unsafe extern "C" fn h_node_share(ctx: *mut c_void, node: Handle, out: *mut MsSharedTexture) -> c_int {
    let Some(out) = out.as_mut() else { return 0 };
    match st(ctx).plugin_node_share(node) {
        Some(s) => {
            *out = s;
            1
        }
        None => 0,
    }
}

unsafe extern "C" fn h_node_follow(ctx: *mut c_void, node: Handle, x: f64, y: f64) -> c_int {
    if !x.is_finite() || !y.is_finite() {
        return 0;
    }
    let s = st(ctx);
    let Some(n) = s.wm.nodes.get_mut(&node) else { return s.plugin_item_follow(node, x, y) as c_int };
    n.follow_from = Some((x, y));
    1
}

unsafe extern "C" fn h_camera_follow(ctx: *mut c_void, f: *const MsCameraFollow) {
    let all = |f: &MsCameraFollow| {
        f.x.is_finite() && f.y.is_finite() && [f.position_x, f.position_y, f.position_min, f.position_max, f.zoom_x, f.zoom_y, f.zoom_min, f.zoom_max].iter().all(|v| v.is_finite())
    };
    st(ctx).plugin.camera_next = f.as_ref().copied().filter(all);
}

/// Our GPU time by the kernel's own count: every descriptor of a card says its client's whole time.
unsafe extern "C" fn h_gpu_time(_ctx: *mut c_void) -> u64 {
    let mut clients = std::collections::BTreeMap::new();
    for fd in std::fs::read_dir("/proc/self/fd").into_iter().flatten().flatten() {
        if !std::fs::read_link(fd.path()).is_ok_and(|p| p.starts_with("/dev/dri")) {
            continue;
        }
        let Ok(info) = std::fs::read_to_string(format!("/proc/self/fdinfo/{}", fd.file_name().to_string_lossy())) else { continue };
        let (mut id, mut ns) = (None, 0u64);
        for (key, value) in info.lines().filter_map(|l| l.split_once(':')) {
            let number = || value.split_whitespace().next().and_then(|v| v.parse::<u64>().ok()).unwrap_or(0);
            if key == "drm-client-id" {
                id = Some(number());
            } else if key.starts_with("drm-engine-") && !key.starts_with("drm-engine-capacity") {
                ns += number();
            }
        }
        if let Some(id) = id {
            clients.insert(id, ns);
        }
    }
    clients.values().sum()
}

/// `r`, worked out for the pointer where node_follow said: for where it is now.
fn followed(n: &crate::scene::Node, at: (f64, f64), mut r: [f32; 4]) -> [f32; 4] {
    if let Some(from) = n.follow_from {
        r[0] += (at.0 - from.0) as f32;
        r[1] += (at.1 - from.1) as f32;
    }
    r
}

/// The answer to key_ask.
unsafe extern "C" fn h_key_answer(ctx: *mut c_void, serial: u64, taken: u32) {
    st(ctx).key_answer(serial, taken != 0);
}

/// The plugin's own number for the next node, protocol object, global or recording it makes.
unsafe extern "C" fn h_handle_next(ctx: *mut c_void, h: Handle) {
    if !st(ctx).plugin.handles.pick(h) {
        tracing::warn!(target: "plugin", "handle_next: {h} isn't above the last one");
    }
}

unsafe extern "C" fn h_node_create(ctx: *mut c_void, kind: u32) -> Handle {
    if !(NODE_RECT..=NODE_VIEW).contains(&kind) {
        return 0;
    }
    let s = st(ctx);
    let h = s.plugin.handles.take_picked().unwrap_or_else(|| s.plugin.handles.fresh());
    if s.wm.nodes.len() >= 8192 {
        return 0; // (hundreds at the most, but for one gone wild)
    }
    let mut node = crate::scene::Node::new(kind);
    if kind == NODE_CANVAS {
        node.canvas = Some(crate::scene::Canvas::default());
    }
    s.wm.nodes.insert(h, node);
    h
}

/// A VIEW node shows `crop` (source texture px) of a canvas.
unsafe extern "C" fn h_node_view(ctx: *mut c_void, node: Handle, source: Handle, crop: *const MsRect) -> c_int {
    let s = st(ctx);
    if source != 0 && !s.wm.nodes.get(&source).is_some_and(|n| n.kind == NODE_CANVAS) {
        return 0;
    }
    let Some(n) = s.wm.nodes.get_mut(&node).filter(|n| n.kind == NODE_VIEW) else { return 0 };
    let view = (source != 0).then(|| (source, crop.as_ref().map_or([0.0; 4], rect_of)));
    let changed = n.view != view;
    n.view = view;
    asked(s, "node_view", changed);
    1
}

unsafe fn read_dnd_items(items: *const MsDndItem, n: u32) -> Vec<(String, Vec<u8>)> {
    if items.is_null() || n == 0 {
        return Vec::new();
    }
    std::slice::from_raw_parts(items, n as usize)
        .iter()
        .map(|i| {
            let data = if i.data.is_null() { Vec::new() } else { std::slice::from_raw_parts(i.data as *const u8, i.len).to_vec() };
            (i.mime.string(), data)
        })
        .filter(|(m, _)| !m.is_empty())
        .collect()
}

/// A drag of the plugin's data (dnd.rs): its types and bytes (copied), the actions it allows.
unsafe extern "C" fn h_dnd_start(ctx: *mut c_void, items: *const MsDndItem, n: u32, actions: u32) -> c_int {
    use smithay::reexports::wayland_server::protocol::wl_data_device_manager::DndAction;
    let s = st(ctx);
    let list = read_dnd_items(items, n);
    if list.is_empty() {
        return 0;
    }
    let actions = DndAction::from_bits_truncate(actions);
    let started = s.plugin_dnd_start(list, if actions.is_empty() { DndAction::Copy } else { actions });
    if !started {
        // A drag that didn't start is one that ended: the plugin needn't look at the answer.
        s.loop_handle.insert_idle(|state| {
            state.plugin_call(|m| {
                if let Some(f) = m.dnd_end {
                    unsafe { f(m.this, 0, 0) }
                }
            });
        });
    }
    started as c_int
}

/// Sets the seat's clipboard selection from the plugin (empty clears it).
unsafe extern "C" fn h_clipboard_set(ctx: *mut c_void, items: *const MsDndItem, n: u32) -> c_int {
    let list = read_dnd_items(items, n);
    st(ctx).plugin_clipboard_set(list) as c_int
}

/// A node takes drags (1) or no longer (0).
/// output_capture(): the primary output's picture after its next frame,
/// answered by output_captured() (screencopy.rs serves it).
unsafe extern "C" fn h_output_capture(ctx: *mut c_void, region: *const MsRect, flags: u32) -> Handle {
    st(ctx).plugin_output_capture(region.as_ref().copied(), flags & 1 != 0)
}

/// record_size(): the frames' px for a region (capture_region's rounding).
unsafe extern "C" fn h_record_size(ctx: *mut c_void, region: *const MsRect, w: *mut i32, h: *mut i32) -> c_int {
    let Some((_, r)) = st(ctx).capture_region(region.as_ref().copied()) else { return 0 };
    if let Some(w) = w.as_mut() {
        *w = r.size.w;
    }
    if let Some(h) = h.as_mut() {
        *h = r.size.h;
    }
    1
}

/// record_start(): the encoder spawned with the frames on its stdin (record.rs).
unsafe extern "C" fn h_record_start(ctx: *mut c_void, region: *const MsRect, flags: u32, fps: u32, command: MsStr, tag: MsStr) -> Handle {
    st(ctx).plugin_record_start(region.as_ref().copied(), flags & 1 != 0, fps, &command.string(), tag.string().into_bytes())
}

unsafe extern "C" fn h_record_stop(ctx: *mut c_void, recording: Handle) -> c_int {
    st(ctx).plugin_record_stop(recording) as c_int
}

unsafe extern "C" fn h_node_drop(ctx: *mut c_void, node: Handle, on: u32) -> c_int {
    let s = st(ctx);
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    n.drop_target = on != 0;
    if on == 0 && s.drop_over.is_some_and(|o| o.node == node) {
        s.drop_over = None;
    }
    1
}

/// The wallpaper the core draws (and blurs for the desktop picture); "" = the built-in one.
unsafe extern "C" fn h_wallpaper_set(ctx: *mut c_void, path: MsStr) {
    let s = st(ctx);
    if s.fx.set_wallpaper(&path.string()) {
        s.needs_redraw = true;
    }
}

/// The plugin node that catches the pointer where it is (0: a surface or nothing gets it).
unsafe extern "C" fn h_pointer_node(ctx: *mut c_void) -> Handle {
    let s = st(ctx);
    s.node_under(s.pointer.current_location())
}

/// The plugin hides (or shows again) the pointer's picture; it keeps moving and clicking.
unsafe extern "C" fn h_cursor_hide(ctx: *mut c_void, hidden: u32) {
    let s = st(ctx);
    s.cursor_hide(hidden != 0);
}

/// node_reveal_size: the size a node's reveal coordinates are in (<= 0: its rect's), so a
/// canvas can zoom (its rect springing) with its reveal box scaling along with the texture.
unsafe extern "C" fn h_node_reveal_size(ctx: *mut c_void, node: Handle, w: f32, h: f32) -> c_int {
    let s = st(ctx);
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    let size = (w > 0.0 && h > 0.0).then_some((w, h));
    if n.reveal_size != size {
        n.reveal_size = size;
        s.needs_redraw = true;
    }
    1
}

/// paper_grain: the grain drawn over every window's content (not fullscreen
/// or PiP, never the shell, desktop or layers). strength 0 turns it off.
unsafe extern "C" fn h_paper_grain(ctx: *mut c_void, strength_pct: u32, speck_px: u32, texture_pct: u32) {
    let s = st(ctx);
    // Full strength is a quarter opacity: the texture is full alpha, so this is where it stays subtle.
    let g = [strength_pct.min(100) as f32 / 100.0 * 0.25, speck_px.clamp(1, 4) as f32, texture_pct.min(100) as f32 / 100.0];
    if s.fx.grain != g {
        s.fx.grain = g;
        s.needs_redraw = true;
    }
}

/// The plugin's named cursor over everything ("": the client's own again).
/// An unknown name clears it too.
unsafe extern "C" fn h_cursor_named(ctx: *mut c_void, name: MsStr) {
    use smithay::input::pointer::{CursorIcon, CursorImageStatus};
    let s = st(ctx);
    let icon = name.string().parse::<CursorIcon>().ok().map(CursorImageStatus::Named);
    if s.cursor_named != icon {
        s.cursor_named = icon;
        s.needs_redraw = true;
    }
}

/// Reload the compositor's xcursor theme (when non-empty) and/or size (when > 0).
unsafe extern "C" fn h_cursor_config(ctx: *mut c_void, theme: MsStr, size: u32) {
    let s = st(ctx);
    let t = theme.string();
    if s.cursors.set_config(&t, size) {
        s.needs_redraw = true;
    }
}

/// A SNAPSHOT node's picture as the core's GL texture, for the plugin to sample in
/// canvas_paint (no read-back). Borrowed: the node keeps it alive.
unsafe extern "C" fn h_node_texture(ctx: *mut c_void, node: Handle, out: *mut crate::plugin::abi::MsTexture) -> c_int {
    use smithay::backend::renderer::Texture;
    let s = st(ctx);
    let Some(out) = out.as_mut() else { return 0 };
    let Some(n) = s.wm.nodes.get(&node) else { return 0 };
    // Drawn into a canvas, a hidden window's picture couldn't be told from the rest.
    if n.picture_win.is_some_and(|w| s.wm.capture_hidden.contains(&w)) {
        return 0;
    }
    let Some((tex, _)) = n.picture.as_ref() else { return 0 };
    let size = tex.size();
    *out = crate::plugin::abi::MsTexture { texture: tex.tex_id(), format: 0x8058 /* GL_RGBA8 */, width: size.w, height: size.h, reserved: [0; 2] };
    1
}

/// The character of the key the plugin's key hook is handling (0 outside it, or for a key that types nothing).
unsafe extern "C" fn h_key_char(ctx: *mut c_void) -> u32 {
    let s = st(ctx);
    s.key_typed()
}

/// The keyboard's repeat rate (keys a second) and delay (ms), as the seat's keyboard has them.
unsafe extern "C" fn h_key_repeat(ctx: *mut c_void, rate: *mut i32, delay: *mut i32) {
    let s = st(ctx);
    if !rate.is_null() {
        *rate = s.config.keyboard.repeat_rate;
    }
    if !delay.is_null() {
        *delay = s.config.keyboard.repeat_delay;
    }
}

/// node_fused_edges: where the node's glass edge is fused with a neighbour or
/// the screen (render/mod.rs reads them through scene::Entry::fused).
unsafe extern "C" fn h_node_fused_edges(ctx: *mut c_void, node: Handle, spans: *const MsFusedSpan, n: u32) -> c_int {
    let s = st(ctx);
    let Some(nd) = s.wm.nodes.get_mut(&node) else { return 0 };
    let list: &[MsFusedSpan] = if spans.is_null() || n == 0 { &[] } else { std::slice::from_raw_parts(spans, n.min(4) as usize) };
    let fused: Vec<[f32; 4]> = list
        .iter()
        .filter(|f| (1..=4).contains(&f.side) && f.to > f.from && f.from.is_finite() && f.to.is_finite())
        .map(|f| [f.side as f32, f.from, f.to, if f.fillet.is_finite() { f.fillet.max(0.0) } else { 0.0 }])
        .collect();
    if nd.fused != fused {
        nd.fused = fused;
        s.needs_redraw = true;
    }
    1
}

/// node_edge_outline: a node's declared outline (scene::EdgeOutline; render/mod.rs reads it
/// through scene::Entry::edge). Pieces past MS_OUTLINE_PIECES_MAX are dropped (the plugin keeps
/// within it).
unsafe extern "C" fn h_node_edge_outline(
    ctx: *mut c_void,
    node: Handle,
    pieces: *const MsOutlinePiece,
    n: u32,
    cut: *const MsFShape,
    bound: *const MsFRect,
    gap: f32,
    flags: u32,
) -> c_int {
    let s = st(ctx);
    let edge = edge_outline_of(pieces, n, cut, bound, gap, flags);
    let Some(nd) = s.wm.nodes.get_mut(&node) else { return 0 };
    if nd.edge != edge {
        nd.edge = edge;
        s.needs_redraw = true;
    }
    1
}

/// item_edge_outline: node_edge_outline for a window's or a layer surface's item
/// (scene::ItemProps::edge, mapped onto its entry in scene::apply).
unsafe extern "C" fn h_item_edge_outline(
    ctx: *mut c_void,
    item: Handle,
    pieces: *const MsOutlinePiece,
    n: u32,
    cut: *const MsFShape,
    bound: *const MsFRect,
    gap: f32,
    flags: u32,
) -> c_int {
    let edge = edge_outline_of(pieces, n, cut, bound, gap, flags);
    st(ctx).plugin_item_edge(item, edge) as c_int
}

/// The C outline (ms_outline_piece[n], cut, bound, gap, flags) as the scene keeps it; None: none.
unsafe fn edge_outline_of(
    pieces: *const MsOutlinePiece,
    n: u32,
    cut: *const MsFShape,
    bound: *const MsFRect,
    gap: f32,
    flags: u32,
) -> Option<crate::scene::EdgeOutline> {
    let list: &[MsOutlinePiece] =
        if pieces.is_null() || n == 0 { &[] } else { std::slice::from_raw_parts(pieces, (n as usize).min(MS_OUTLINE_PIECES_MAX)) };
    let fin = |v: f32| if v.is_finite() { v } else { 0.0 };
    if list.is_empty() {
        None
    } else {
        let b = if bound.is_null() { MsFRect { x: 0.0, y: 0.0, w: 0.0, h: 0.0 } } else { *bound };
        Some(crate::scene::EdgeOutline {
            pieces: list.iter().map(|q| [q.ax, q.ay, q.bx, q.by, q.cx, q.cy, q.r.max(0.0), q.side].map(fin)).collect(),
            cut: if cut.is_null() {
                None
            } else {
                let c = &*cut;
                (c.rect.w > 0.0 && c.rect.h > 0.0).then(|| ([c.rect.x, c.rect.y, c.rect.w, c.rect.h].map(fin), fin(c.radius).max(0.0)))
            },
            bound: [b.x, b.y, b.w.max(0.0), b.h.max(0.0)].map(fin),
            // (-0.5: right up to the edge, half covered on it, as a plain box's content.)
            gap: fin(gap).max(-0.5),
            cover: flags & MS_EDGE_COVER != 0,
            rect_px: flags & MS_EDGE_RECT_PX != 0,
        })
    }
}

/// frame_request: ms_module.frame before the next frame (plugin/mod.rs, plugin_frame).
unsafe extern "C" fn h_frame_request(ctx: *mut c_void) {
    let s = st(ctx);
    s.plugin.frame_wanted = true;
    s.needs_redraw = true;
}

/// A screen node drawn on the extra outputs too, where its rect reaches (a drag card).
unsafe extern "C" fn h_node_span(ctx: *mut c_void, node: Handle, on: u32) -> c_int {
    let s = st(ctx);
    let Some(nd) = s.wm.nodes.get_mut(&node) else { return 0 };
    if nd.span != (on != 0) {
        nd.span = on != 0;
        s.needs_redraw = true;
    }
    1
}

/// A node's bloom strength and reach, springing (< 0 strength: the global look).
unsafe extern "C" fn h_node_bloom(ctx: *mut c_void, node: Handle, strength: f32, reach: f32, curve: u32) -> c_int {
    use stillwater_common::motion::{Curve, Spring};
    let s = st(ctx);
    let instant = curve == 99 || !s.wm.effects.animations;
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    let look = |n: &crate::scene::Node| n.bloom.as_ref().map(|b| (b.strength.target, b.strength.value, b.reach.target, b.reach.value));
    let before = look(n);
    if !(strength >= 0.0) {
        n.bloom = None;
    } else {
        let (strength, reach) = (strength.clamp(0.0, 3.0), reach.clamp(1.0, 16.0));
        match n.bloom.as_mut() {
            Some(b) if !instant => {
                b.strength.target = strength;
                b.reach.target = reach;
                b.curve = curve_of(curve).unwrap_or(Curve::WindowFade);
            }
            _ => {
                n.bloom = Some(crate::scene::NodeBloom {
                    strength: Spring::new(strength),
                    reach: Spring::new(reach),
                    curve: curve_of(curve).unwrap_or(Curve::WindowFade),
                });
            }
        }
    }
    let changed = look(n) != before;
    asked(s, "node_bloom", changed);
    1
}

/// node_glass: a node's own glass (scene::NodeGlass), or the session's again.
unsafe extern "C" fn h_node_glass(ctx: *mut c_void, node: Handle, p: *const MsGlassLook) -> c_int {
    let s = st(ctx);
    let new = p.as_ref().map(|p| {
        // (Not a number: the plain one.)
        let within = |v: f32, lo: f32, hi: f32, plain: f32| if v.is_finite() { v.clamp(lo, hi) } else { plain };
        crate::scene::NodeGlass {
            lens: (p.bend >= 0.0).then(|| [within(p.band, 0.0, 64.0, 0.0), within(p.bend, 0.0, 64.0, 0.0), within(p.curve, 1.0, 8.0, 1.0), within(p.split, 0.0, 1.0, 0.0)]),
            light: within(p.light, 0.0, 4.0, 1.0),
            blur: within(p.blur, 0.05, 1.0, 1.0),
            brightness: within(p.brightness, 0.5, 1.5, 1.0),
            saturation: within(p.saturation, 0.0, 3.0, 1.0),
        }
    });
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    let changed = n.glass != new;
    n.glass = new;
    asked(s, "node_glass", changed);
    1
}

unsafe extern "C" fn h_node_set(ctx: *mut c_void, node: Handle, p: *const MsNode) -> c_int {
    use crate::scene::{Material, Space};
    let Some(p) = p.as_ref() else { return 0 };
    let s = st(ctx);
    let instant = p.curve == 99 || !s.wm.effects.animations;
    let (at, grabbed) = (s.plugin.follow_at(), s.plugin.grabbed);
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    // Each field: set, and noted when it differs (the same values again
    // are no frame: asked below).
    let mut changed = false;
    macro_rules! put {
        ($field:expr, $v:expr) => {{
            let v = $v;
            if $field != v {
                $field = v;
                changed = true;
            }
        }};
    }
    if let Some(c) = curve_of(p.curve) {
        n.curve = c;
    }
    n.firm = p.firm != 0;
    let set = p.set;
    // Into another space on its way: from where it is seen (Wm::keep_spot), as a window goes.
    if set & (NODE_SET_RECT | NODE_SET_SPACE) == NODE_SET_RECT | NODE_SET_SPACE && !instant && n.placed && n.attach.is_none() {
        let (from, mut r) = (n.space, n.rect);
        s.wm.keep_spot(&mut r, from, Space::from_abi(p.space));
        if let Some(n) = s.wm.nodes.get_mut(&node) {
            n.rect = r;
        }
    }
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    if set & NODE_SET_RECT != 0 {
        changed |= place_node(n, followed(n, at, rect_of(&p.rect)), instant, false);
        n.follows = n.follow_from.take().is_some() && grabbed;
    }
    if set & NODE_SET_Z != 0 {
        put!(n.z.target, p.z);
        if instant && n.z.value != p.z {
            n.z.reset(p.z);
            changed = true;
        }
    }
    if set & NODE_SET_OPACITY != 0 {
        let o = p.opacity.clamp(0.0, 1.0);
        put!(n.opacity.target, o);
        if instant && n.opacity.value != o {
            n.opacity.reset(o);
            changed = true;
        }
    }
    if set & NODE_SET_RADIUS != 0 {
        put!(n.radius, p.radius.max(0.0));
    }
    if set & NODE_SET_COLOR != 0 {
        put!(n.color, p.color);
    }
    if set & NODE_SET_COLOR2 != 0 {
        put!(n.color2, p.color2);
    }
    if set & NODE_SET_SPACE != 0 {
        put!(n.space, Space::from_abi(p.space));
    }
    if set & NODE_SET_DESKTOP != 0 {
        put!(n.desktop, p.desktop != 0);
    }
    if set & NODE_SET_PRIVATE != 0 {
        put!(n.private, true);
    }
    if set & NODE_SET_MATERIAL != 0 {
        put!(n.material, Material::from_abi(p.material));
    }
    if set & NODE_SET_RIM != 0 {
        put!(n.rim, p.rim != 0);
    }
    if set & NODE_SET_SHADOW != 0 {
        put!(n.shadow, p.shadow != 0);
    }
    if set & NODE_SET_RING != 0 {
        put!(n.ring_px, p.ring_px.max(0.5));
    }
    if set & NODE_SET_HOLES != 0 {
        let holes: Vec<[f32; 4]> = p.holes[..(p.nholes as usize).min(4)]
            .iter()
            .map(|h| [h.x as f32, h.y as f32, h.w.max(0) as f32, h.h.max(0) as f32])
            .collect();
        put!(n.holes, holes);
        put!(n.hole_radius, p.hole_radius.max(0.0));
    }
    if set & NODE_SET_ICON != 0 {
        put!(n.icon, p.icon.string());
    }
    // Where the pointer is caught: input only, never a frame.
    if set & NODE_SET_CATCH != 0 {
        n.catch_pointer = true;
        n.catch_rects = None;
    }
    if set & NODE_SET_CATCH_RECTS != 0 {
        n.catch_pointer = true;
        let rs = if p.catch_rects.is_null() { &[][..] } else { std::slice::from_raw_parts(p.catch_rects, p.ncatch as usize) };
        n.catch_rects = Some(rs.iter().map(|r| [r.x as f32, r.y as f32, r.w.max(0) as f32, r.h.max(0) as f32]).collect());
    }
    if set & NODE_SET_PASS != 0 {
        n.catch_pointer = false;
    }
    if set & NODE_SET_ORDER != 0 {
        put!(n.order, (!p.order.is_nan()).then_some(p.order));
    }
    if set & NODE_SET_SHAPES != 0 {
        let ss = if p.shapes.is_null() { &[][..] } else { std::slice::from_raw_parts(p.shapes, (p.nshapes as usize).min(crate::scene::MAX_SHAPES)) };
        put!(n.shapes, (!ss.is_empty()).then(|| ss.iter().map(|q| (rect_of(&q.rect), q.radius.max(0.0))).collect::<Vec<_>>()));
    }
    asked(s, "node_set", changed);
    1
}

/// A node's rect from node_set or node_rect_f: placed there (the first
/// time, or instant), else its spring heads there. `exact`: given with
/// fractions, so placed outright it is drawn exactly there (wm::Land).
/// True if anything changed.
fn place_node(n: &mut crate::scene::Node, r: [f32; 4], instant: bool, exact: bool) -> bool {
    let mut changed = false;
    if !n.placed || instant {
        if !n.placed || n.rect.value() != r || n.rect.target() != r {
            n.rect.reset(r);
            changed = true;
        }
        n.land.placed(instant && exact);
    } else if n.rect.target() != r {
        n.rect.set_target(r);
        n.land.moved();
        changed = true;
    }
    n.placed = true;
    changed
}

/// node_rect_f: node_set with MS_NODE_SET_RECT alone, fractions kept.
unsafe extern "C" fn h_node_rect_f(ctx: *mut c_void, node: Handle, rect: *const MsFRect, curve: u32, firm: u32) -> c_int {
    let Some(r) = rect.as_ref().and_then(frect_of) else { return 0 };
    let s = st(ctx);
    let instant = curve == 99 || !s.wm.effects.animations;
    let (at, grabbed) = (s.plugin.follow_at(), s.plugin.grabbed);
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    if let Some(c) = curve_of(curve) {
        n.curve = c;
    }
    n.firm = firm != 0;
    let changed = place_node(n, followed(n, at, r), instant, true);
    n.follows = n.follow_from.take().is_some() && grabbed;
    asked(s, "node_rect_f", changed);
    1
}

/// node_shapes_f: node_set with MS_NODE_SET_SHAPES alone, fractions kept.
unsafe extern "C" fn h_node_shapes_f(ctx: *mut c_void, node: Handle, shapes: *const MsFShape, count: u32) -> c_int {
    let s = st(ctx);
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    let ss = if shapes.is_null() { &[][..] } else { std::slice::from_raw_parts(shapes, (count as usize).min(crate::scene::MAX_SHAPES)) };
    let new: Vec<([f32; 4], f32)> = ss.iter().filter_map(|q| Some((frect_of(&q.rect)?, q.radius.max(0.0)))).collect();
    let new = (!new.is_empty()).then_some(new);
    let changed = n.shapes != new;
    n.shapes = new;
    asked(s, "node_shapes_f", changed);
    1
}

unsafe extern "C" fn h_node_destroy(ctx: *mut c_void, node: Handle) {
    let s = st(ctx);
    if let Some(n) = s.wm.nodes.remove(&node) {
        // Its fbo goes with the GL context current, at the next paint pass.
        if let Some(mut c) = n.canvas {
            if c.fbo != 0 {
                s.plugin.dead_fbos.push(c.fbo);
            }
            s.plugin.dead_syncs.extend(super::canvas_syncs(&mut c));
        }
        s.needs_redraw = true;
    }
}

unsafe extern "C" fn h_item_shape(ctx: *mut c_void, surface: Handle, shape: *const MsRect, radius: f32, strength: f32) -> c_int {
    let shape = shape.as_ref().map(|r| [r.x as f32, r.y as f32, r.w.max(0) as f32, r.h.max(0) as f32]);
    st(ctx).plugin_item_shape(surface, shape, radius.max(0.0), strength.clamp(0.0, 1.0)) as c_int
}

fn rect_of(r: &MsRect) -> [f32; 4] {
    [r.x as f32, r.y as f32, r.w.max(0) as f32, r.h.max(0) as f32]
}

/// An ms_frect as the core's rect (sizes at least 0); None if any part
/// isn't a number.
fn frect_of(r: &MsFRect) -> Option<[f32; 4]> {
    let v = [r.x, r.y, r.w.max(0.0), r.h.max(0.0)];
    v.iter().all(|x| x.is_finite()).then_some(v)
}

unsafe extern "C" fn h_item_reveal(ctx: *mut c_void, surface: Handle, r: *const MsReveal) -> c_int {
    h_item_reveal_outline(ctx, surface, r, std::ptr::null())
}

/// What item_reveal and item_reveal_f both ask for, rects already the core's.
#[allow(clippy::too_many_arguments)]
fn reveal_spec(
    rect: [f32; 4],
    radius: f32,
    content: [f32; 4],
    content_radius: f32,
    fill: [f32; 4],
    curve: u32,
    flags: u32,
    outline: Option<crate::scene::Outline>,
    exact: bool,
) -> crate::scene::RevealSpec {
    let own = flags & REVEAL_CONTENT != 0;
    let (content, content_radius) = if own { (content, content_radius) } else { (rect, radius) };
    crate::scene::RevealSpec {
        rect,
        radius: radius.max(0.0),
        content,
        content_radius: content_radius.max(0.0),
        fill,
        curve: curve_of(curve),
        instant: curve == 99,
        exact,
        content_own: own,
        outline,
    }
}

fn outline_of(corners: [f32; 4], join: Option<[f32; 4]>, fillet: f32, flags: u32) -> crate::scene::Outline {
    crate::scene::Outline {
        corners: corners.map(|c| c.max(0.0)),
        join: join.filter(|j| flags & OUTLINE_JOIN != 0 && j[2] > 0.0 && j[3] > 0.0),
        fillet: fillet.max(0.0),
        cut: flags & OUTLINE_CUT != 0,
    }
}

unsafe extern "C" fn h_item_reveal_outline(ctx: *mut c_void, surface: Handle, r: *const MsReveal, o: *const MsOutline) -> c_int {
    let outline = o.as_ref().map(|o| outline_of(o.corners, Some(rect_of(&o.join)), o.fillet, o.flags));
    let spec = r
        .as_ref()
        .map(|r| reveal_spec(rect_of(&r.rect), r.radius, rect_of(&r.content), r.content_radius, r.fill, r.curve, r.flags, outline, false));
    st(ctx).plugin_item_reveal(surface, spec) as c_int
}

/// item_reveal_f: item_reveal_outline with fractions kept.
unsafe extern "C" fn h_item_reveal_f(ctx: *mut c_void, surface: Handle, r: *const MsFReveal, o: *const MsFOutline) -> c_int {
    let outline = o.as_ref().map(|o| outline_of(o.corners, frect_of(&o.join), o.fillet, o.flags));
    let spec = match r.as_ref() {
        None => None,
        Some(r) => {
            let (Some(rect), Some(content)) = (frect_of(&r.rect), frect_of(&r.content)) else { return 0 };
            Some(reveal_spec(rect, r.radius, content, r.content_radius, r.fill, r.curve, r.flags, outline, true))
        }
    };
    st(ctx).plugin_item_reveal(surface, spec) as c_int
}

/// The plugin's own idle inhibit (the shell's D-Bus ScreenSaver.Inhibit).
unsafe extern "C" fn h_idle_inhibit(ctx: *mut c_void, on: u32) {
    let s = st(ctx);
    s.protocols.held.idle_inhibit = on != 0;
    s.update_idle_inhibit();
}

/// Any client idle-inhibit object, or the plugin's own flag.
unsafe extern "C" fn h_idle_inhibited(ctx: *mut c_void) -> u32 {
    let s = st(ctx);
    s.idle_inhibited() as u32
}

/// An ext-session-lock is active.
unsafe extern "C" fn h_session_locked(ctx: *mut c_void) -> u32 {
    st(ctx).wm.locked as u32
}

/// The press being handled is held back, not swallowed (see on_key).
unsafe extern "C" fn h_key_hold(ctx: *mut c_void) {
    st(ctx).hold_requested = true;
}

/// The held press settled: delivered now, or never.
unsafe extern "C" fn h_key_hold_end(ctx: *mut c_void, deliver: u32) {
    st(ctx).end_key_hold(deliver != 0);
}

/// The core's open motion on a mapped window, for a plugin that took
/// MS_TAKE_SPAWN and decides per window. 0: no such window, not mapped, or
/// animations off.
unsafe extern "C" fn h_window_open(ctx: *mut c_void, id: u64) -> c_int {
    let s = st(ctx);
    if !s.wm.effects.animations {
        return 0;
    }
    let Some(w) = s.wm.get_mut(id).filter(|w| w.mapped) else { return 0 };
    w.begin_open();
    s.needs_redraw = true;
    1
}

/// The strip's geometry; NULL: the core's own.
unsafe extern "C" fn h_camera_params(ctx: *mut c_void, params: *const MsCameraParams) {
    let s = st(ctx);
    let before = s.wm.camera_params;
    s.wm.camera_params = match params.as_ref() {
        None => crate::wm::CameraParams::default(),
        Some(p) => crate::wm::CameraParams {
            gap_rest: p.gap_rest.max(0.0),
            gap_out: p.gap_out.max(0.0),
            zoom_out: p.zoom_out.clamp(0.1, 0.99),
            pivot: (p.pivot_x >= 0.0 && p.pivot_y >= 0.0).then_some((p.pivot_x, p.pivot_y)),
        },
    };
    let changed = s.wm.camera_params != before;
    asked(s, "camera_params", changed);
}

/// The surface the pointer is on (its root: a window's or layer's own), 0 if none.
unsafe extern "C" fn h_pointer_focus(ctx: *mut c_void) -> Handle {
    st(ctx).plugin_pointer_focus()
}

/// A SNAPSHOT node's picture from the plugin's pixels (RGBA, premultiplied).
unsafe extern "C" fn h_node_pixels(ctx: *mut c_void, node: Handle, w: i32, h: i32, rgba: *const u8) -> c_int {
    if rgba.is_null() || w <= 0 || h <= 0 || w > 8192 || h > 8192 {
        return 0;
    }
    if st(ctx).plugin.painting {
        return 0;
    }
    let pixels = std::slice::from_raw_parts(rgba, w as usize * h as usize * 4);
    st(ctx).plugin_node_pixels(node, w, h, pixels) as c_int
}

/// Room for `open` of a workspace in the strip before workspace `before`.
unsafe extern "C" fn h_strip_slot(ctx: *mut c_void, before: u32, open: f32, curve: u32) {
    let s = st(ctx);
    let instant = curve == 99;
    s.wm.set_slot(before as usize, open, curve_of(curve).unwrap_or(stillwater_common::motion::Curve::Overview), instant);
    s.needs_redraw = true;
}

/// An item's glass and rim faded to `opacity` (< 0: off).
unsafe extern "C" fn h_item_fx_opacity(ctx: *mut c_void, surface: Handle, opacity: f32, curve: u32) -> c_int {
    let fx = (opacity >= 0.0).then(|| opacity.min(1.0));
    let s = st(ctx);
    // A node's glass and rim.
    let instant = curve == 99 || !s.wm.effects.animations;
    if let Some(n) = s.wm.nodes.get_mut(&surface) {
        let before = n.fx_opacity;
        match fx {
            None => n.fx_opacity = None,
            Some(v) => {
                let sp = n.fx_opacity.get_or_insert_with(|| stillwater_common::motion::Spring::new(1.0));
                sp.target = v;
                if instant {
                    sp.reset(v);
                }
                n.fx_curve = curve_of(curve);
            }
        }
        let changed = n.fx_opacity != before;
        asked(s, "item_fx_opacity", changed);
        return 1;
    }
    s.plugin_item_fx_opacity(surface, fx, curve_of(curve), curve == 99) as c_int
}

/// How the bars' glass sees a window or a node (scene::GlassView). Answers the sigma (physical px)
/// that glass is blurred with, for the plugin to blur a stand-in's picture as much; 0: no blur.
unsafe extern "C" fn h_glass_view(ctx: *mut c_void, item: Handle, view: u32, of: Handle, reach: f32) -> f32 {
    use crate::scene::GlassView;
    let s = st(ctx);
    let v = match view {
        1 => GlassView::Unseen,
        2 => GlassView::Only,
        _ => GlassView::Seen,
    };
    let changed = if let Some(n) = s.wm.nodes.get_mut(&item) {
        let now = (v, (of, if reach.is_finite() { reach.clamp(0.0, 512.0) } else { 0.0 }));
        let changed = (n.glass_view, n.stands_for) != now;
        (n.glass_view, n.stands_for) = now;
        changed
    } else {
        // (A surface has no stand-in of its own to be.)
        let Some(id) = s.plugin.handles.object_id(item).filter(|i| i.interface().name == "wl_surface" && v != GlassView::Only) else { return 0.0 };
        if v == GlassView::Seen && !s.wm.items.contains_key(&id) {
            return 0.0;
        }
        let p = s.wm.items.entry(id).or_default();
        let changed = p.glass_view != v;
        p.glass_view = v;
        changed
    };
    asked(s, "glass_view", changed);
    if !s.wm.effects.blur {
        return 0.0;
    }
    crate::render::blur::window_sigma(s.fx.blur_cfg.passes, s.fx.blur_cfg.radius)
}

/// The glass of one item goes on from another's (Fx::glass_from).
unsafe extern "C" fn h_glass_from(ctx: *mut c_void, item: Handle, from: Handle) {
    let s = st(ctx);
    let key = |h: Handle| {
        if s.wm.nodes.contains_key(&h) {
            return Some((1u64 << 55) + h);
        }
        let id = s.plugin.handles.object_id(h)?;
        s.wm.wins.iter().find(|w| w.surface_id() == id).map(|w| w.id)
    };
    if let (Some(to), Some(from)) = (key(item), key(from)) {
        s.fx.glass_from(to, from);
    }
}

/// A node drawn in an item's own px (0: detached).
unsafe extern "C" fn h_node_attach(ctx: *mut c_void, node: Handle, surface: Handle) -> c_int {
    let s = st(ctx);
    let sid = if surface == 0 {
        None
    } else {
        let Some(id) = s.plugin.handles.object_id(surface) else { return 0 };
        if id.interface().name != "wl_surface" {
            return 0;
        }
        Some(id)
    };
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    let changed = n.attach != sid;
    n.attach = sid;
    asked(s, "node_attach", changed);
    1
}

/// Every output's hardware gamma LUT (r, g, b of `size` each; none = bypass).
unsafe extern "C" fn h_output_gamma(ctx: *mut c_void, ramp: *const u16, size: u32) -> c_int {
    let size = size.min(4096) as usize;
    let ramp = if ramp.is_null() || size < 2 { None } else { Some(std::slice::from_raw_parts(ramp, size * 3).to_vec()) };
    st(ctx).set_output_gamma(ramp) as c_int
}

/// Adaptive brightness's shroud: a full one's transmission, the default cover.
unsafe extern "C" fn h_shroud_set(ctx: *mut c_void, transmission: f32, default_cover: f32) {
    let s = st(ctx);
    let t = if transmission.is_finite() { transmission.clamp(0.0, 1.0) } else { 1.0 };
    let c = if default_cover.is_finite() { default_cover.clamp(0.0, 1.0) } else { 0.0 };
    let new = crate::wm::Shroud { transmission: t, default_cover: c };
    let changed = s.wm.shroud != new;
    s.wm.shroud = new;
    asked(s, "shroud_set", changed);
}

/// An item's (window, layer surface, node) cover; < 0: the default.
unsafe extern "C" fn h_item_shroud(ctx: *mut c_void, item: Handle, cover: f32) -> c_int {
    let cover = (cover >= 0.0 && cover.is_finite()).then(|| cover.min(1.0));
    let s = st(ctx);
    if let Some(n) = s.wm.nodes.get_mut(&item) {
        let changed = n.cover != cover;
        n.cover = cover;
        asked(s, "item_shroud", changed);
        return 1;
    }
    s.needs_redraw = true;
    s.plugin_item_shroud(item, cover) as c_int
}

/// A SNAPSHOT node's picture held still at `picture`, shown inside `clip`.
unsafe extern "C" fn h_node_picture(ctx: *mut c_void, node: Handle, picture: *const MsRect, clip: *const MsRect, clip_radius: f32, curve: u32) -> c_int {
    node_picture(ctx, node, picture.as_ref().map(rect_of), clip.as_ref().map(rect_of), clip_radius, curve)
}

/// node_picture_f: node_picture with fractions kept.
unsafe extern "C" fn h_node_picture_f(ctx: *mut c_void, node: Handle, picture: *const MsFRect, clip: *const MsFRect, clip_radius: f32, curve: u32) -> c_int {
    let picture = match picture.as_ref() {
        None => None,
        Some(p) => match frect_of(p) {
            Some(p) => Some(p),
            None => return 0,
        },
    };
    node_picture(ctx, node, picture, clip.as_ref().and_then(frect_of), clip_radius, curve)
}

unsafe fn node_picture(ctx: *mut c_void, node: Handle, picture: Option<[f32; 4]>, clip: Option<[f32; 4]>, clip_radius: f32, curve: u32) -> c_int {
    use stillwater_common::motion::{Curve, RectSpring, Spring};
    let s = st(ctx);
    let instant = curve == 99 || !s.wm.effects.animations;
    let at = s.plugin.follow_at();
    let Some(n) = s.wm.nodes.get_mut(&node) else { return 0 };
    let Some(picture) = picture else {
        n.placement = None;
        s.needs_redraw = true;
        return 1;
    };
    let clip = followed(n, at, clip.unwrap_or(picture));
    let picture = followed(n, at, picture);
    let radius = clip_radius.max(0.0);
    let c = curve_of(curve).unwrap_or(Curve::Hero);
    match n.placement.as_mut() {
        Some(p) if !instant => {
            p.picture = picture;
            p.clip.set_target(clip);
            p.clip_radius.target = radius;
            p.curve = c;
        }
        _ => {
            n.placement = Some(crate::scene::NodePicture { picture, clip: RectSpring::new(clip), clip_radius: Spring::new(radius), curve: c });
        }
    }
    s.needs_redraw = true;
    1
}

unsafe extern "C" fn h_motion_takeover(ctx: *mut c_void, mask: u32) {
    st(ctx).wm.takeover = mask & (TAKE_SPAWN | TAKE_MINIMIZE | TAKE_CLOSE | TAKE_OVERVIEW);
}

/// The strip as a row (the top bar layout) or a column: the camera keeps
/// its workspace, the windows are laid out again along the new axis.
unsafe extern "C" fn h_workspace_axis(ctx: *mut c_void, horizontal: u32) {
    let s = st(ctx);
    let vertical = horizontal == 0;
    if s.wm.vertical != vertical {
        s.wm.vertical = vertical;
        s.wm.relayout();
        s.needs_redraw = true;
    }
}

/// The overview at `progress` (the plugin's swipe); done: on to an end.
unsafe extern "C" fn h_overview_scrub(ctx: *mut c_void, progress: f32, done: u32) {
    let s = st(ctx);
    if done != 0 {
        let open = progress > 0.5;
        s.wm.set_overview(open);
        if !open {
            s.wm.refocus_active_workspace();
        }
        s.ipc.broadcast(&stillwater_common::ipc::Event::OverviewChanged { active: open });
    } else {
        let p = progress.clamp(0.0, 1.0);
        s.wm.overview_on = p > 0.0;
        s.wm.overview.target = p;
        if !s.wm.effects.animations {
            s.wm.overview.reset(p);
        }
    }
    s.needs_redraw = true;
}

/// Ends the plugin's pointer grab (grab_end(cancelled 1) follows). After
/// the current callback returns, so the plugin isn't re-entered.
unsafe extern "C" fn h_pointer_grab_end(ctx: *mut c_void) {
    let s = st(ctx);
    s.loop_handle.insert_idle(|state| state.end_plugin_grab());
}

unsafe extern "C" fn h_node_snapshot(ctx: *mut c_void, node: Handle, surface: Handle, crop: *const MsRect) -> c_int {
    let crop = crop.as_ref().map(|r| Rectangle::<i32, Logical>::new((r.x, r.y).into(), (r.w, r.h).into()));
    let s = st(ctx);
    if s.plugin.painting {
        return 0;
    }
    s.plugin_node_snapshot(node, surface, crop) as c_int
}

/// Which workspace is under the output-local point (x, y) with the camera
/// where it is now, and the point in that workspace's own coordinates.
unsafe extern "C" fn h_space_at(ctx: *mut c_void, x: f64, y: f64, space: *mut u32, lx: *mut f64, ly: *mut f64) -> c_int {
    let s = st(ctx);
    let (w, h) = (s.wm.output.size.w as f32, s.wm.output.size.h as f32);
    let z = s.wm.zoom().max(0.01);
    for ws in 0..s.wm.workspace_count() {
        let r = s.wm.to_screen(ws, [0.0, 0.0, w, h]);
        let (ox, oy) = s.wm.origin();
        let (px, py) = (x as f32 + ox, y as f32 + oy);
        if px >= r[0] && py >= r[1] && px < r[0] + r[2] && py < r[1] + r[3] {
            if let Some(o) = space.as_mut() {
                *o = ws as u32;
            }
            if let Some(o) = lx.as_mut() {
                *o = ((px - r[0]) / z) as f64;
            }
            if let Some(o) = ly.as_mut() {
                *o = ((py - r[1]) / z) as f64;
            }
            return 1;
        }
    }
    0
}

unsafe extern "C" fn h_process_pid(ctx: *mut c_void, process: Handle) -> u32 {
    st(ctx).plugin.processes.get(&process).map(|p| p.child.id()).unwrap_or(0)
}

unsafe extern "C" fn h_workspace_insert(ctx: *mut c_void, at: u32) -> c_int {
    let s = st(ctx);
    s.needs_redraw = true;
    s.wm.insert_workspace(at as usize) as c_int
}

unsafe extern "C" fn h_workspace_remove(ctx: *mut c_void, at: u32) -> c_int {
    let s = st(ctx);
    s.needs_redraw = true;
    s.wm.remove_workspace(at as usize) as c_int
}

unsafe extern "C" fn h_input_config(ctx: *mut c_void, c: *const MsInputConfig) {
    let Some(c) = c.as_ref() else { return };
    let s = st(ctx);
    s.input_cfg = crate::input::InputConfig {
        mouse_speed: c.mouse_speed.clamp(-1.0, 1.0),
        mouse_scroll: c.mouse_scroll.clamp(0.1, 10.0),
        touchpad_speed: c.touchpad_speed.clamp(-1.0, 1.0),
        touchpad_scroll: c.touchpad_scroll.clamp(0.1, 10.0),
        touchpad_swipe: c.touchpad_swipe.clamp(0.1, 10.0),
        mouse_accel: c.mouse_accel != 0,
        mouse_natural: c.mouse_natural != 0,
        tap_to_click: c.tap_to_click != 0,
        touchpad_natural: c.touchpad_natural != 0,
        sentence_gestures: c.sentence_gestures != 0,
        mouse_debounce_ms: c.mouse_debounce_ms.min(200),
        wheel_debounce_ms: c.wheel_debounce_ms.min(500),
        pen: crate::pen::PenConfig {
            button: crate::pen::Act::from(c.pen_button),
            button2: crate::pen::Act::from(c.pen_button2),
            eraser: crate::pen::Act::from(c.pen_eraser),
            pressure: if c.pen_pressure.is_finite() { c.pen_pressure.clamp(-1.0, 1.0) } else { 0.0 },
        },
    };
    s.apply_input_config();
}

/// key_modes: sticky modifiers, double taps, the Caps Lock key (sticky.rs, input.rs key_input).
unsafe extern "C" fn h_key_modes(ctx: *mut c_void, m: *const MsKeyModes) {
    let Some(m) = m.as_ref() else { return };
    let modes = crate::sticky::Modes {
        sticky: m.sticky != 0,
        sticky_ms: if m.sticky_ms == 0 { 3000 } else { m.sticky_ms.clamp(200, 60_000) },
        double_ms: if m.double_ms == 0 { 400 } else { m.double_ms.clamp(100, 2000) },
        shift_caps: m.shift_caps != 0,
    };
    let caps = if m.caps_key <= MS_CAPS_OFF { m.caps_key } else { MS_CAPS_LOCK };
    let debounce_ms = m.debounce_ms.min(200);
    st(ctx).set_key_modes(modes, caps, debounce_ms);
    st(ctx).game_keys = m.game != 0;
}

unsafe extern "C" fn h_proto_global_allow(ctx: *mut c_void, global: Handle, pid: u32, exe: MsStr) -> c_int {
    st(ctx).plugin_proto_global_allow(global, pid, &exe.string()) as c_int
}

unsafe extern "C" fn h_capture_blank(ctx: *mut c_void, pid: u32, on: u32) {
    let s = st(ctx);
    if on != 0 {
        s.screencopy.blank.insert(pid);
    } else {
        s.screencopy.blank.remove(&pid);
    }
}

/// capture_clients: who sees the capture globals (users::set_capture_clients).
unsafe extern "C" fn h_capture_clients(_ctx: *mut c_void, exes: *const c_char) {
    let list = if exes.is_null() { String::new() } else { std::ffi::CStr::from_ptr(exes).to_string_lossy().into_owned() };
    crate::users::set_capture_clients(&list);
}

/// capture_grant: a source picked for a process (Screencopy::set_grant).
unsafe extern "C" fn h_capture_grant(ctx: *mut c_void, pid: u32, kind: u32, id: u64, on: u32) {
    let s = st(ctx);
    let grant = match kind {
        MS_CAPTURE_SRC_OUTPUT => match s.output_by_id(id as u32) {
            Some(o) => crate::screencopy::Grant::Output(o.name()),
            None => return,
        },
        MS_CAPTURE_SRC_WINDOW => crate::screencopy::Grant::Window(id),
        _ => return,
    };
    s.screencopy.set_grant(pid, grant, on != 0);
    s.needs_redraw = true;
}

/// window_identifier: the window's ext-foreign-toplevel identifier.
unsafe extern "C" fn h_window_identifier(ctx: *mut c_void, window: u64, out: *mut c_char, cap: u32) -> u32 {
    let Some(ident) = st(ctx).window_toplevel_identifier(window) else { return 0 };
    if !out.is_null() && cap > 0 {
        let n = ident.len().min(cap as usize - 1);
        std::ptr::copy_nonoverlapping(ident.as_ptr() as *const c_char, out, n);
        *out.add(n) = 0;
    }
    ident.len() as u32
}

/// set_keymap: switch the seat's XKB keymap at run time (`ms_keymap`).
unsafe extern "C" fn h_set_keymap(ctx: *mut c_void, km: *const MsKeymap) -> c_int {
    let s = st(ctx);
    let Some(km) = km.as_ref() else {
        return s.set_keymap("", "", "", "") as c_int;
    };
    let layout = km.layout.string();
    let variant = km.variant.string();
    let options = km.options.string();
    let keymap = km.keymap.string();
    s.set_keymap(&layout, &variant, &options, &keymap) as c_int
}

/// remote_input: one event of a remote desktop session the person allowed.
unsafe extern "C" fn h_remote_input(ctx: *mut c_void, ev: *const MsRemoteInput) -> c_int {
    let Some(ev) = ev.as_ref() else { return 0 };
    st(ctx).remote_input(*ev) as c_int
}

/// remote_input_now: the input hook running now is a remote session's event.
unsafe extern "C" fn h_remote_input_now(ctx: *mut c_void) -> u32 {
    st(ctx).remote.now as u32
}

/// pointer_warp: the pointer to a spot in the primary output's px. The move
/// itself waits for the callback to be over: it tells clients and the plugin.
unsafe extern "C" fn h_pointer_warp(ctx: *mut c_void, x: f64, y: f64) -> c_int {
    let s = st(ctx);
    if !x.is_finite() || !y.is_finite() || s.wm.locked || s.outputs.is_empty() {
        return 0;
    }
    s.loop_handle.insert_idle(move |state| {
        if state.wm.locked || state.pointer.is_grabbed() {
            return;
        }
        let origin = state.main_area().loc.to_f64();
        let to = state.clamp_to_outputs(origin + smithay::utils::Point::from((x, y)));
        state.warp_pointer(to);
        state.needs_redraw = true;
    });
    1
}

/// window_damage (window_probe.rs): max < 0 stops watching.
unsafe extern "C" fn h_window_damage(ctx: *mut c_void, window: u64, out: *mut MsRect, max: c_int) -> c_int {
    let s = st(ctx);
    if max < 0 {
        return s.probe_damage(window, &mut [], true);
    }
    let mut rects = vec![smithay::utils::Rectangle::<i32, smithay::utils::Logical>::default(); max as usize];
    let n = s.probe_damage(window, &mut rects, false);
    if n > 0 && !out.is_null() {
        for (i, r) in rects[..n as usize].iter().enumerate() {
            *out.add(i) = MsRect { x: r.loc.x, y: r.loc.y, w: r.size.w, h: r.size.h };
        }
    }
    n
}

/// window_read (window_probe.rs): the size always, the pixels if they fit.
unsafe extern "C" fn h_window_read(ctx: *mut c_void, window: u64, scale: f64, rgba: *mut u8, cap: usize, w: *mut i32, h: *mut i32) -> c_int {
    let s = st(ctx);
    if s.plugin.painting {
        return 0;
    }
    let Some((px, pw, ph, _)) = s.probe_read(window, scale, false) else { return 0 };
    if let Some(w) = w.as_mut() {
        *w = pw;
    }
    if let Some(h) = h.as_mut() {
        *h = ph;
    }
    if rgba.is_null() || cap < px.len() {
        return 0;
    }
    std::ptr::copy_nonoverlapping(px.as_ptr(), rgba, px.len());
    1
}

/// window_read_open: the same with its pop-ups on it.
unsafe extern "C" fn h_window_read_open(ctx: *mut c_void, window: u64, scale: f64, rgba: *mut u8, cap: usize, at: *mut MsRect) -> c_int {
    let s = st(ctx);
    if s.plugin.painting {
        return 0;
    }
    let Some((px, w, h, loc)) = s.probe_read(window, scale, true) else { return 0 };
    if let Some(at) = at.as_mut() {
        *at = MsRect { x: loc.x, y: loc.y, w, h };
    }
    if rgba.is_null() || cap < px.len() {
        return 0;
    }
    std::ptr::copy_nonoverlapping(px.as_ptr(), rgba, px.len());
    1
}

/// window_scroll (window_probe.rs).
unsafe extern "C" fn h_window_scroll(ctx: *mut c_void, window: u64, x: f64, y: f64, dx: f64, dy: f64, flags: u32) -> c_int {
    st(ctx).probe_scroll(window, x, y, dx, dy, flags & super::abi::MS_SCROLL_END != 0, flags & super::abi::MS_SCROLL_HOLD != 0, flags & super::abi::MS_SCROLL_APART != 0) as c_int
}

/// window_input (window_input.rs): pointer or key input for one window.
unsafe extern "C" fn h_window_input(ctx: *mut c_void, window: u64, ev: *const MsWindowInput) -> c_int {
    let Some(ev) = ev.as_ref() else { return 0 };
    st(ctx).window_input(window, *ev) as c_int
}

/// window_popups_dismiss: xdg_popup.popup_done to each pop-up open on the window.
unsafe extern "C" fn h_window_popups_dismiss(ctx: *mut c_void, window: u64) -> c_int {
    let state = st(ctx);
    let Some(w) = state.wm.get(window) else { return 0 };
    crate::users::dismiss_popups(w.toplevel().wl_surface()) as c_int
}

/// dnd_active: a drag and drop is going on (State::dnd_set).
unsafe extern "C" fn h_dnd_active(ctx: *mut c_void) -> c_int {
    st(ctx).dnd_on as c_int
}

/// window_capture_hide: a window out of every screen capture (Wm::capture_hidden).
unsafe extern "C" fn h_window_capture_hide(ctx: *mut c_void, window: u64, on: u32) -> c_int {
    st(ctx).plugin_window_capture_hide(window, on != 0) as c_int
}

/// window_page_only: its app draws itself as if full screen, in the box it has (Win::page_only).
unsafe extern "C" fn h_window_page_only(ctx: *mut c_void, window: u64, on: u32) -> c_int {
    st(ctx).wm.set_page_only(window, on != 0) as c_int
}

/// secure_input: input that is the overlay's alone (secure_input.rs).
unsafe extern "C" fn h_secure_input(ctx: *mut c_void, mask: u32) {
    st(ctx).set_secure_input(mask);
}

/// test_input: made-up input over the IPC works here (a test run, never a live session).
unsafe extern "C" fn h_test_input(ctx: *mut c_void) -> c_int {
    st(ctx).test_input_allowed() as c_int
}

unsafe extern "C" fn h_luminance_watch(ctx: *mut c_void, interval_ms: u32) {
    let s = st(ctx);
    let new = if interval_ms == 0 { 0 } else { interval_ms.max(50) };
    let changed = s.luminance.interval_ms != new;
    s.luminance.interval_ms = new;
    asked(s, "luminance_watch", changed);
}

unsafe extern "C" fn h_surface_capture(ctx: *mut c_void, surface: Handle, out: *mut MsCapture) -> c_int {
    let Some(out) = out.as_mut() else { return 0 };
    if st(ctx).plugin.painting {
        return 0;
    }
    match st(ctx).plugin_surface_capture(surface) {
        Some(c) => {
            *out = c;
            1
        }
        None => 0,
    }
}

unsafe extern "C" fn h_socket_send_fd(ctx: *mut c_void, conn: Handle, data: *const c_void, len: usize, fd: c_int) -> c_int {
    if data.is_null() || fd < 0 {
        return 0;
    }
    let bytes = std::slice::from_raw_parts(data as *const u8, len);
    st(ctx).plugin_socket_send_fd(conn, bytes, fd) as c_int
}

/// On: input-method popups stay where the text cursor is now (each call
/// re-pins); off: they follow it again.
unsafe extern "C" fn h_input_popup_pin(ctx: *mut c_void, on: u32) {
    let s = st(ctx);
    s.wm.im_pin = if on != 0 { s.wm.im_popups.iter().find(|p| p.alive()).map(|p| p.text_input_rectangle()) } else { None };
    s.needs_redraw = true;
}

/// key_tap: `count` taps of the key typing `keysym` to the focused client
/// (see input.rs, plugin_key_tap).
unsafe extern "C" fn h_key_tap(ctx: *mut c_void, keysym: u32, count: u32) -> c_int {
    st(ctx).plugin_key_tap(keysym, count.min(64)) as c_int
}

/// The plugin's pointer grab from now (a press on its own bar): as after a
/// taken move_request; grab_end() when all buttons are up.
unsafe extern "C" fn h_pointer_grab_begin(ctx: *mut c_void) -> c_int {
    let s = st(ctx);
    let location = s.pointer.current_location();
    let start = smithay::input::pointer::GrabStartData { focus: None, button: 0x110, location };
    s.begin_plugin_grab(start, smithay::utils::SERIAL_COUNTER.next_serial());
    1
}

// ── Accounts (users.rs) ─────────────────────────────────────────────────

unsafe extern "C" fn h_pid_uid(_ctx: *mut c_void, pid: u32) -> u32 {
    crate::users::uid_of_pid(pid)
}

unsafe extern "C" fn h_desk_add(ctx: *mut c_void, uid: u32, stash: *const c_void, len: usize) -> c_int {
    let stash = if stash.is_null() || len == 0 { &[] } else { std::slice::from_raw_parts(stash as *const u8, len) };
    st(ctx).desk_add(uid, stash) as c_int
}

unsafe extern "C" fn h_desk_remove(ctx: *mut c_void, uid: u32) -> c_int {
    st(ctx).desk_remove(uid) as c_int
}

unsafe extern "C" fn h_desk_say(ctx: *mut c_void, uid: u32, text: MsStr) -> c_int {
    st(ctx).desk_say(uid, text.string().into_bytes()) as c_int
}

unsafe extern "C" fn h_screen_inset(ctx: *mut c_void, top: i32, right: i32, bottom: i32, left: i32) {
    st(ctx).osk_inset([top, right, bottom, left]);
}

unsafe extern "C" fn h_node_fingers(ctx: *mut c_void, node: Handle, on: u32) {
    if let Some(n) = st(ctx).wm.nodes.get_mut(&node) {
        n.fingers = on != 0;
    }
}

/// window_game: what variable refresh goes by (Win::game).
unsafe extern "C" fn h_window_game(ctx: *mut c_void, window: u64, on: u32) {
    if let Some(w) = st(ctx).wm.wins.iter_mut().find(|w| w.id == window) {
        w.game = on != 0;
    }
}

/// window_popups_at: an X11 window's (Win::knows_place).
unsafe extern "C" fn h_window_popups_at(ctx: *mut c_void, window: u64, on: u32, x: i32, y: i32) {
    let s = st(ctx);
    let Some(w) = s.wm.wins.iter_mut().find(|w| w.id == window) else { return };
    w.knows_place = on != 0;
    let origin = if on != 0 { (-x, -y).into() } else { smithay::utils::Point::default() };
    let surface = w.toplevel().wl_surface().clone();
    if smithay::desktop::popup_origin(&surface) != origin {
        smithay::desktop::set_popup_origin(&surface, origin);
        s.needs_redraw = true;
    }
}

/// window_float_at: the corner of a window that floats, now or once it is shown.
unsafe extern "C" fn h_window_float_at(ctx: *mut c_void, window: u64, x: i32, y: i32) {
    let s = st(ctx);
    s.wm.float_at(window, (x, y).into());
    s.needs_redraw = true;
}

/// touch_edges: the edges a finger can draw something of the plugin's out of (touch.rs).
unsafe extern "C" fn h_touch_edges(ctx: *mut c_void, sides: u32) {
    st(ctx).asks.edges = sides;
}

unsafe extern "C" fn h_node_desk(ctx: *mut c_void, node: Handle, uid: u32) -> c_int {
    st(ctx).node_desk(node, uid) as c_int
}

/// Was: who is signed in. Those with a desk are (desk_add).
unsafe extern "C" fn h_person_set(_ctx: *mut c_void, _uid: u32) {}

/// A connection the person's own process accepted.
unsafe extern "C" fn h_client_add(ctx: *mut c_void, kind: u32, fd: c_int, exe: MsStr) -> c_int {
    st(ctx).add_client(kind, fd, &exe.string()) as c_int
}

unsafe extern "C" fn h_owner_set(ctx: *mut c_void, uid: u32) {
    st(ctx).set_owner(uid);
}

unsafe extern "C" fn h_owner_get(ctx: *mut c_void) -> u32 {
    st(ctx).wm.owner
}

unsafe extern "C" fn h_wayland_listen_fd(ctx: *mut c_void, fd: c_int) -> c_int {
    st(ctx).accept_wayland_fd(fd) as c_int
}

unsafe extern "C" fn h_socket_listen_fd(ctx: *mut c_void, fd: c_int) -> Handle {
    st(ctx).plugin_socket_listen_fd(fd)
}

/// A canvas's texture size (px) and flags: a new texture, painted whole
/// at the next pass. The same size and flags again: nothing.
unsafe extern "C" fn h_canvas_size(ctx: *mut c_void, node: Handle, w: i32, h: i32, flags: u32) -> c_int {
    if !(1..=8192).contains(&w) || !(1..=8192).contains(&h) {
        return 0;
    }
    let s = st(ctx);
    let Some(c) = s.wm.nodes.get_mut(&node).and_then(|n| n.canvas.as_mut()) else { return 0 };
    let opaque = flags & CANVAS_OPAQUE != 0;
    if c.size == (w, h) && c.opaque == opaque {
        return 1;
    }
    if c.size != (w, h) {
        c.size = (w, h);
        // Made anew at the pass (its old fbo freed there).
        if let Some(_old) = c.texture.take() {
            if c.fbo != 0 {
                s.plugin.dead_fbos.push(std::mem::take(&mut c.fbo));
            }
        }
        c.painted = false;
        c.whole = true;
        c.dirty.clear();
        // An async ring is made anew at the new size; a paint that was out
        // is dropped (its canvas_ready finds nothing).
        s.plugin.dead_syncs.extend(super::canvas_syncs(c));
        c.ring.clear();
        c.outer = Default::default();
    }
    c.opaque = opaque;
    s.needs_redraw = true;
    1
}

/// A compose canvas: the part of it (texture px) that needs what is under
/// it and how far past that the plugin samples; NULL: an ordinary canvas
/// again. Either way it is painted (recorded) and drawn whole next.
unsafe extern "C" fn h_canvas_backdrop(ctx: *mut c_void, node: Handle, extent: *const MsRect, margin: i32) -> c_int {
    let s = st(ctx);
    let Some(c) = s.wm.nodes.get_mut(&node).and_then(|n| n.canvas.as_mut()) else { return 0 };
    let now = extent.as_ref().map(|r| ([r.x, r.y, r.w.max(0), r.h.max(0)], margin.clamp(0, 512)));
    if c.compose != now {
        // To or from composing: what the texture holds is the other kind's.
        if c.compose.is_some() != now.is_some() {
            c.whole = true;
        }
        c.compose = now;
        s.needs_redraw = true;
    }
    1
}

/// Part of a canvas (texture px; NULL: all) to paint before the next frame.
unsafe extern "C" fn h_canvas_damage(ctx: *mut c_void, node: Handle, rect: *const MsRect) -> c_int {
    let s = st(ctx);
    let Some(c) = s.wm.nodes.get_mut(&node).and_then(|n| n.canvas.as_mut()) else { return 0 };
    if c.size.0 <= 0 {
        return 0;
    }
    match rect.as_ref() {
        None => c.whole = true,
        Some(r) if r.w < 0 || r.h < 0 => {
            c.hard_damage = true;
            c.whole = true;
        }
        Some(r) => {
            // Inside the texture, or nothing.
            let x0 = r.x.clamp(0, c.size.0);
            let y0 = r.y.clamp(0, c.size.1);
            let x1 = r.x.saturating_add(r.w.max(0)).clamp(0, c.size.0);
            let y1 = r.y.saturating_add(r.h.max(0)).clamp(0, c.size.1);
            if x1 > x0 && y1 > y0 && !c.whole {
                c.dirty.push([x0, y0, x1 - x0, y1 - y0]);
            }
        }
    }
    // Async: no frame yet, it would show the old buffer (the paint isn't
    // done). The paint starts at the end of this loop iteration and
    // canvas_ready() asks for the frame. A canvas never painted, or
    // painting in place, asks now as before.
    let deferred = c.is_async() && c.texture.is_some();
    if deferred {
        s.plugin.async_wanted = true;
    }
    asked(s, "canvas_damage", !deferred);
    1
}

/// A GL function of the core's context (eglGetProcAddress).
unsafe extern "C" fn h_gl_proc(_ctx: *mut c_void, name: *const c_char) -> *mut c_void {
    if name.is_null() {
        return std::ptr::null_mut();
    }
    let Ok(name) = std::ffi::CStr::from_ptr(name).to_str() else { return std::ptr::null_mut() };
    smithay::backend::egl::get_proc_address(name) as *mut c_void
}

/// Makes the core's GL context current (for the plugin's GPU setup and teardown).
unsafe extern "C" fn h_gl_make_current(ctx: *mut c_void) -> c_int {
    let s = st(ctx);
    match s.backend.renderer() {
        Some(r) => r.with_context(|_| ()).is_ok() as c_int,
        None => 0,
    }
}

/// The EGL display the worker contexts were made on (raw handle), for
/// gl_worker_bind() on any thread.
static WORKER_DISPLAY: std::sync::OnceLock<usize> = std::sync::OnceLock::new();

/// A GL context sharing objects with the core's, for a plugin thread.
unsafe extern "C" fn h_gl_worker_context(ctx: *mut c_void) -> u64 {
    use smithay::backend::egl::EGLContext;
    let s = st(ctx);
    let Some(r) = s.backend.renderer() else { return 0 };
    let main = r.egl_context();
    match EGLContext::new_shared(main.display(), main) {
        Ok(c) => {
            let _ = WORKER_DISPLAY.set(**main.display().get_display_handle() as usize);
            let handle = c.get_context_handle() as u64;
            s.plugin.worker_contexts.insert(handle, c);
            handle
        }
        Err(e) => {
            tracing::warn!("plugin: no worker GL context: {e:?}");
            0
        }
    }
}

/// Any thread: makes a worker context current there (0: none). Touches
/// nothing of the State.
unsafe extern "C" fn h_gl_worker_bind(_ctx: *mut c_void, context: u64) -> c_int {
    use smithay::backend::egl::ffi::egl;
    let Some(&display) = WORKER_DISPLAY.get() else { return 0 };
    let ctx = if context == 0 { egl::NO_CONTEXT } else { context as egl::types::EGLContext };
    (egl::MakeCurrent(display as egl::types::EGLDisplay, egl::NO_SURFACE, egl::NO_SURFACE, ctx) == egl::TRUE) as c_int
}

unsafe extern "C" fn h_gl_worker_destroy(ctx: *mut c_void, context: u64) {
    st(ctx).plugin.worker_contexts.remove(&context);
}

/// Makes a canvas async or not (docs/canvas.md, "Async canvases").
unsafe extern "C" fn h_canvas_async(ctx: *mut c_void, node: Handle, on: u32) -> c_int {
    let s = st(ctx);
    let Some(c) = s.wm.nodes.get_mut(&node).and_then(|n| n.canvas.as_mut()) else { return 0 };
    let on = on != 0;
    if c.async_on != on {
        c.async_on = on;
        if !on {
            // Back in place: the front stays; the rest of the ring goes.
            s.plugin.dead_syncs.extend(super::canvas_syncs(c));
            let front = c.texture.as_ref().map(|t| t.tex_id());
            c.ring.retain(|b| Some(b.tex.tex_id()) == front);
            // The in-place path paints its own texture with an fbo: a new one.
            c.texture = None;
            if c.fbo != 0 {
                s.plugin.dead_fbos.push(std::mem::take(&mut c.fbo));
            }
            c.whole = true;
            s.needs_redraw = true;
        }
    }
    1
}

unsafe extern "C" fn h_canvas_ready(ctx: *mut c_void, node: Handle, texture: u32, sync: u64) -> c_int {
    st(ctx).plugin_canvas_ready(node, texture, sync) as c_int
}

unsafe extern "C" fn h_fd_watch(ctx: *mut c_void, fd: c_int, events: u32) -> Handle {
    st(ctx).plugin_fd_watch(fd, events)
}

unsafe extern "C" fn h_fd_unwatch(ctx: *mut c_void, watch: Handle) {
    st(ctx).plugin_fd_unwatch(watch);
}

/// The icon file (PNG or SVG) as `size` x `size` premultiplied RGBA, the
/// core's own rasterizer (the one behind ICON nodes), into `out`.
unsafe extern "C" fn h_icon_rgba(_ctx: *mut c_void, path: MsStr, size: i32, out: *mut u8) -> c_int {
    if !(8..=512).contains(&size) || out.is_null() {
        return 0;
    }
    match crate::render::icons::rasterize_at(&path.string(), size as u32) {
        Some((px, w, h)) if w == size as u32 && h == size as u32 => {
            std::ptr::copy_nonoverlapping(px.as_ptr(), out, px.len());
            1
        }
        _ => 0,
    }
}

/// activation_token_new: an xdg-activation token for a launch (State::launch_activation_token).
unsafe extern "C" fn h_activation_token_new(ctx: *mut c_void, app_id: MsStr, out: *mut std::ffi::c_char, cap: u32) -> u32 {
    let s = st(ctx);
    let token = s.launch_activation_token(&app_id.string());
    if out.is_null() || token.len() + 1 > cap as usize {
        return 0;
    }
    std::ptr::copy_nonoverlapping(token.as_ptr(), out as *mut u8, token.len());
    *out.add(token.len()) = 0;
    token.len() as u32
}

unsafe extern "C" fn h_window_sandbox(ctx: *mut c_void, window: u64, out: *mut std::ffi::c_char, cap: u32) -> u32 {
    let Some(text) = st(ctx).plugin_window_sandbox(window) else { return 0 };
    if out.is_null() || text.len() + 1 > cap as usize {
        return 0;
    }
    std::ptr::copy_nonoverlapping(text.as_ptr(), out as *mut u8, text.len());
    *out.add(text.len()) = 0;
    text.len() as u32
}

/// window_min_size: what the client asked for with xdg_toplevel.set_min_size.
unsafe extern "C" fn h_window_min_size(ctx: *mut c_void, window: u64, w: *mut i32, h: *mut i32) -> c_int {
    let Some(size) = st(ctx).wm.min_size(window) else { return 0 };
    if !w.is_null() {
        *w = size.w.max(0);
    }
    if !h.is_null() {
        *h = size.h.max(0);
    }
    1
}

unsafe extern "C" fn h_proto_global_sandboxed(ctx: *mut c_void, global: Handle, visible: u32) -> c_int {
    st(ctx).plugin_proto_global_sandboxed(global, visible != 0) as c_int
}
