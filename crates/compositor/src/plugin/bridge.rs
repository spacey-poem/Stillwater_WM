//! The Wayland protocol bridge: a plugin names a protocol XML file and an
//! interface, the compositor builds the interface's descriptions from the
//! XML at runtime (the Rust ones wayland-backend dispatches with, and the C
//! `wl_interface`s libwayland-server needs: what wayland-scanner would have
//! generated), advertises the global, owns every object a client makes of
//! it, and forwards each request to the plugin. The objects belong to the
//! compositor, so they outlive plugin reloads.

use std::collections::HashMap;
use std::ffi::{c_char, c_int, CString};
use std::os::fd::{AsRawFd, OwnedFd};
use std::sync::Arc;

use smithay::reexports::wayland_server::backend::protocol::{AllowNull, Argument, ArgumentType, Interface, Message, MessageDesc};
use smithay::reexports::wayland_server::backend::{ClientId, GlobalHandler, GlobalId, Handle as WlHandle, ObjectData, ObjectId};
use smithay::reexports::wayland_server::Resource;
use wayland_sys::common::{wl_interface, wl_message};

use super::abi::*;
use crate::state::State;

#[derive(Clone, Debug)]
struct XmlArg {
    ty: String,
    interface: Option<String>,
    allow_null: bool,
}

#[derive(Clone, Debug)]
struct XmlMessage {
    name: String,
    since: u32,
    destructor: bool,
    args: Vec<XmlArg>,
}

#[derive(Clone, Debug)]
struct XmlInterface {
    name: String,
    version: u32,
    requests: Vec<XmlMessage>,
    events: Vec<XmlMessage>,
}

fn parse_protocol(text: &str) -> Result<Vec<XmlInterface>, String> {
    let doc = roxmltree::Document::parse(text).map_err(|e| e.to_string())?;
    let messages = |iface: roxmltree::Node, tag: &str| -> Vec<XmlMessage> {
        iface
            .children()
            .filter(|n| n.has_tag_name(tag))
            .map(|m| XmlMessage {
                name: m.attribute("name").unwrap_or("?").to_string(),
                since: m.attribute("since").and_then(|s| s.parse().ok()).unwrap_or(1),
                destructor: m.attribute("type") == Some("destructor"),
                args: m
                    .children()
                    .filter(|n| n.has_tag_name("arg"))
                    .map(|a| XmlArg {
                        ty: a.attribute("type").unwrap_or("").to_string(),
                        interface: a.attribute("interface").map(str::to_string),
                        allow_null: a.attribute("allow-null") == Some("true"),
                    })
                    .collect(),
            })
            .collect()
    };
    Ok(doc
        .root_element()
        .children()
        .filter(|n| n.has_tag_name("interface"))
        .map(|i| XmlInterface {
            name: i.attribute("name").unwrap_or("?").to_string(),
            version: i.attribute("version").and_then(|s| s.parse().ok()).unwrap_or(1),
            requests: messages(i, "request"),
            events: messages(i, "event"),
        })
        .collect())
}

fn leak_str(s: &str) -> &'static str {
    Box::leak(s.to_string().into_boxed_str())
}

fn leak_cstr(s: &str) -> *const c_char {
    CString::new(s).unwrap_or_default().into_raw()
}

fn leak_slice<T>(v: Vec<T>) -> &'static [T] {
    Box::leak(v.into_boxed_slice())
}

/// The core interfaces a custom protocol's arguments may name, with the
/// descriptions smithay's own objects carry.
fn core_interface(name: &str) -> Option<&'static Interface> {
    use smithay::reexports::wayland_protocols::xdg::shell::server::{xdg_popup, xdg_surface, xdg_toplevel};
    use smithay::reexports::wayland_protocols_wlr::layer_shell::v1::server::zwlr_layer_surface_v1;
    use smithay::reexports::wayland_server::protocol::*;
    Some(match name {
        "wl_surface" => wl_surface::WlSurface::interface(),
        "wl_output" => wl_output::WlOutput::interface(),
        "wl_seat" => wl_seat::WlSeat::interface(),
        "wl_pointer" => wl_pointer::WlPointer::interface(),
        "wl_keyboard" => wl_keyboard::WlKeyboard::interface(),
        "wl_buffer" => wl_buffer::WlBuffer::interface(),
        "wl_callback" => wl_callback::WlCallback::interface(),
        "wl_region" => wl_region::WlRegion::interface(),
        "xdg_surface" => xdg_surface::XdgSurface::interface(),
        "xdg_toplevel" => xdg_toplevel::XdgToplevel::interface(),
        "xdg_popup" => xdg_popup::XdgPopup::interface(),
        "zwlr_layer_surface_v1" => zwlr_layer_surface_v1::ZwlrLayerSurfaceV1::interface(),
        _ => return None,
    })
}

/// An interface known only by name (an argument's type from a protocol we
/// weren't given): enough for libwayland's type checks, which compare names.
fn stub_interface(name: &str) -> &'static Interface {
    let c = Box::leak(Box::new(wl_interface {
        name: leak_cstr(name),
        version: 1,
        request_count: 0,
        requests: std::ptr::null(),
        event_count: 0,
        events: std::ptr::null(),
    }));
    Box::leak(Box::new(Interface { name: leak_str(name), version: 1, requests: &[], events: &[], c_ptr: Some(c) }))
}

pub struct BridgedObject {
    pub id: ObjectId,
    pub iface: &'static Interface,
    pub version: u32,
    pub client: Handle,
    pub tag: Vec<u8>,
}

#[derive(Default)]
pub struct Bridge {
    files: HashMap<String, ()>,
    xml: HashMap<String, XmlInterface>,
    built: HashMap<String, &'static Interface>,
    /// By interface name: the global and its handle.
    pub globals: HashMap<String, (GlobalId, Handle)>,
    pub objects: HashMap<Handle, BridgedObject>,
    /// Who may see each global (by its handle).
    pub allows: HashMap<Handle, Arc<std::sync::RwLock<Allow>>>,
}

impl Bridge {
    fn load_file(&mut self, path: &str) -> Result<(), String> {
        if self.files.contains_key(path) {
            return Ok(());
        }
        let text = std::fs::read_to_string(path).map_err(|e| format!("{path}: {e}"))?;
        for iface in parse_protocol(&text).map_err(|e| format!("{path}: {e}"))? {
            self.xml.entry(iface.name.clone()).or_insert(iface);
        }
        self.files.insert(path.to_string(), ());
        Ok(())
    }

    /// The interface's descriptions, built once (and leaked: they're
    /// referenced by live objects for as long as the compositor runs).
    pub fn interface(&mut self, name: &str) -> &'static Interface {
        let mut visiting = Vec::new();
        self.build(name, &mut visiting)
    }

    fn build(&mut self, name: &str, visiting: &mut Vec<String>) -> &'static Interface {
        if let Some(i) = self.built.get(name) {
            return i;
        }
        if let Some(i) = core_interface(name) {
            self.built.insert(name.to_string(), i);
            return i;
        }
        let Some(x) = self.xml.get(name).cloned() else {
            let i = stub_interface(name);
            self.built.insert(name.to_string(), i);
            return i;
        };
        if visiting.iter().any(|v| v == name) {
            tracing::warn!("protocol: {name} refers to itself through its arguments; using a name-only stand-in");
            return stub_interface(name);
        }
        visiting.push(name.to_string());
        let (requests, c_requests): (Vec<_>, Vec<_>) = x.requests.iter().map(|m| self.message(m, visiting)).unzip();
        let (events, c_events): (Vec<_>, Vec<_>) = x.events.iter().map(|m| self.message(m, visiting)).unzip();
        visiting.pop();
        let c = Box::leak(Box::new(wl_interface {
            name: leak_cstr(&x.name),
            version: x.version as c_int,
            request_count: c_requests.len() as c_int,
            requests: leak_slice(c_requests).as_ptr(),
            event_count: c_events.len() as c_int,
            events: leak_slice(c_events).as_ptr(),
        }));
        let i: &'static Interface = Box::leak(Box::new(Interface {
            name: leak_str(&x.name),
            version: x.version,
            requests: leak_slice(requests),
            events: leak_slice(events),
            c_ptr: Some(c),
        }));
        self.built.insert(name.to_string(), i);
        i
    }

    fn message(&mut self, m: &XmlMessage, visiting: &mut Vec<String>) -> (MessageDesc, wl_message) {
        let mut sig = Vec::new();
        let mut c_sig = if m.since > 1 { m.since.to_string() } else { String::new() };
        let mut types: Vec<*const wl_interface> = Vec::new();
        let mut child = None;
        let mut arg_ifaces = Vec::new();
        for a in &m.args {
            let nullable = if a.allow_null { AllowNull::Yes } else { AllowNull::No };
            let iface = a.interface.as_deref().map(|n| self.build(n, visiting));
            let c_iface = iface.and_then(|i| i.c_ptr).map_or(std::ptr::null(), |p| p as *const wl_interface);
            if a.allow_null {
                c_sig.push('?');
            }
            let (t, ch) = match a.ty.as_str() {
                "int" => (ArgumentType::Int, 'i'),
                "uint" => (ArgumentType::Uint, 'u'),
                "fixed" => (ArgumentType::Fixed, 'f'),
                "string" => (ArgumentType::Str(nullable), 's'),
                "object" => {
                    if let Some(i) = iface {
                        arg_ifaces.push(i);
                    }
                    (ArgumentType::Object(nullable), 'o')
                }
                "new_id" => {
                    if iface.is_none() {
                        tracing::warn!("protocol: {}: a new_id without an interface is not supported", m.name);
                    }
                    child = iface;
                    (ArgumentType::NewId, 'n')
                }
                "array" => (ArgumentType::Array, 'a'),
                "fd" => (ArgumentType::Fd, 'h'),
                other => {
                    tracing::warn!("protocol: {}: unknown argument type {other:?}", m.name);
                    (ArgumentType::Uint, 'u')
                }
            };
            sig.push(t);
            c_sig.push(ch);
            types.push(c_iface);
        }
        let desc = MessageDesc {
            name: leak_str(&m.name),
            signature: leak_slice(sig),
            since: m.since,
            is_destructor: m.destructor,
            child_interface: child,
            arg_interfaces: leak_slice(arg_ifaces),
        };
        let c = wl_message {
            name: leak_cstr(&m.name),
            signature: leak_cstr(&c_sig),
            types: if types.is_empty() { std::ptr::null() } else { leak_slice(types).as_ptr() },
        };
        (desc, c)
    }
}

struct BridgeGlobal {
    /// Whose interface has it (desks.rs): with a display manager each person's programs see their own only.
    uid: u32,
    iface: &'static Interface,
    allow: Arc<std::sync::RwLock<Allow>>,
}

/// Who may see a plugin global (proto_global_allow); unrestricted until
/// the first entry.
#[derive(Default)]
pub struct Allow {
    pub pids: std::collections::HashSet<u32>,
    pub exes: std::collections::HashSet<std::path::PathBuf>,
    /// Sandboxed clients (security-context-v1) see it too
    /// (proto_global_sandboxed); hidden from them by default.
    pub sandboxed: bool,
}

impl Allow {
    fn restricted(&self) -> bool {
        !self.pids.is_empty() || !self.exes.is_empty()
    }

    /// The process, or the one that started it (a `sh -c`), is allowed.
    fn permits(&self, pid: u32) -> bool {
        if !self.restricted() {
            return true;
        }
        if pid == 0 {
            return false;
        }
        let exe = |p: u32| std::fs::read_link(format!("/proc/{p}/exe")).ok();
        let parent = std::fs::read_to_string(format!("/proc/{pid}/stat"))
            .ok()
            .and_then(|s| s.rsplit_once(')').and_then(|(_, rest)| rest.split_whitespace().nth(1).and_then(|p| p.parse::<u32>().ok())))
            .unwrap_or(0);
        [pid, parent].iter().any(|p| *p != 0 && (self.pids.contains(p) || exe(*p).is_some_and(|e| self.exes.contains(&e))))
    }
}

impl GlobalHandler<State> for BridgeGlobal {
    fn can_view(
        &self,
        _client: ClientId,
        data: &Arc<dyn smithay::reexports::wayland_server::backend::ClientData>,
        _global: GlobalId,
    ) -> bool {
        let cs = data.downcast_ref::<crate::state::ClientState>();
        let pid = cs.map(|c| c.pid).unwrap_or(0);
        let sandboxed = cs.is_some_and(|c| c.security.is_some());
        if crate::users::display() && cs.is_none_or(|c| c.uid != self.uid) {
            return false;
        }
        self.allow.read().map(|a| (!sandboxed || a.sandboxed) && a.permits(pid)).unwrap_or(false)
    }

    fn bind(
        self: Arc<Self>,
        handle: &WlHandle,
        state: &mut State,
        client: ClientId,
        _global: GlobalId,
        object: ObjectId,
    ) -> Arc<dyn ObjectData<State>> {
        let version = handle.object_info(object.clone()).map(|i| i.version).unwrap_or(1);
        state.on_desk(self.uid, |state| {
            let h = state.bridge_adopt(object, self.iface, version, &client);
            state.bridge_announce(h);
        });
        Arc::new(BridgeObject { uid: self.uid, iface: self.iface })
    }
}

struct BridgeObject {
    uid: u32,
    iface: &'static Interface,
}

impl ObjectData<State> for BridgeObject {
    fn request(
        self: Arc<Self>,
        _handle: &WlHandle,
        state: &mut State,
        client: ClientId,
        msg: Message<ObjectId, OwnedFd>,
    ) -> Option<Arc<dyn ObjectData<State>>> {
        // (Theirs being gone, so is the client, or it soon is. A new object has to be somebody's all the same.)
        let made = msg.args.iter().any(|a| matches!(a, Argument::NewId(id) if !id.is_null()));
        match state.on_desk(self.uid, |s| s.bridge_request(self.iface, &client, msg)) {
            Some(made) => made,
            None => made.then(|| Arc::new(BridgeObject { uid: self.uid, iface: stub_interface("<gone>") }) as Arc<dyn ObjectData<State>>),
        }
    }

    fn destroyed(self: Arc<Self>, _handle: &WlHandle, state: &mut State, _client: ClientId, object: ObjectId) {
        state.on_desk(self.uid, |s| s.bridge_destroyed(object));
    }
}

impl State {
    /// Takes a new bridged object on (a bind, a request's new_id).
    fn bridge_adopt(&mut self, id: ObjectId, iface: &'static Interface, version: u32, client: &ClientId) -> Handle {
        let h = self.plugin.handles.object(&id);
        let client = self.plugin.handles.client(client);
        self.plugin.bridge.objects.insert(h, BridgedObject { id, iface, version, client, tag: Vec::new() });
        h
    }

    /// Tells the plugin about a bridged object.
    pub fn bridge_announce(&mut self, h: Handle) {
        let Some(o) = self.plugin.bridge.objects.get(&h) else { return };
        let (name, version, client, tag) = (o.iface.name, o.version, o.client, o.tag.clone());
        self.plugin.now.client_pid = self.plugin.handles.client_id(client).map_or(0, |c| self.client_pid(&c));
        self.plugin_call(|m| {
            if let Some(f) = m.proto_object {
                unsafe { f(m.this, h, MsStr::new(name), version, client, MsStr::from_bytes(&tag)) }
            }
        });
    }

    fn bridge_request(
        &mut self,
        iface: &'static Interface,
        client: &ClientId,
        msg: Message<ObjectId, OwnedFd>,
    ) -> Option<Arc<dyn ObjectData<State>>> {
        let obj = self.plugin.handles.object(&msg.sender_id);
        let desc = iface.requests.get(msg.opcode as usize)?;
        let version = self.plugin.bridge.objects.get(&obj).map_or(1, |o| o.version);
        let mut created = None;
        let mut args = Vec::with_capacity(msg.args.len());
        for a in &msg.args {
            let mut arg = MsArg::default();
            match a {
                Argument::Int(i) => {
                    arg.ty = ARG_INT;
                    arg.i = *i;
                }
                Argument::Uint(u) => {
                    arg.ty = ARG_UINT;
                    arg.u = *u;
                }
                Argument::Fixed(f) => {
                    arg.ty = ARG_FIXED;
                    arg.f = *f as f64 / 256.0;
                }
                Argument::Str(s) => {
                    arg.ty = ARG_STRING;
                    if let Some(s) = s {
                        arg.data = s.as_ptr();
                        arg.len = s.as_bytes().len();
                    }
                }
                Argument::Object(id) => {
                    arg.ty = ARG_OBJECT;
                    arg.object = if id.is_null() { 0 } else { self.plugin.handles.object(id) };
                }
                Argument::NewId(id) => {
                    arg.ty = ARG_NEW_ID;
                    if !id.is_null() {
                        let child = desc.child_interface.unwrap_or_else(|| stub_interface("<unknown>"));
                        let h = self.bridge_adopt(id.clone(), child, version, client);
                        created = Some((h, child));
                        arg.object = h;
                    }
                }
                Argument::Array(bytes) => {
                    arg.ty = ARG_ARRAY;
                    arg.data = bytes.as_ptr() as *const c_char;
                    arg.len = bytes.len();
                }
                Argument::Fd(fd) => {
                    arg.ty = ARG_FD;
                    arg.i = fd.as_raw_fd();
                }
            }
            args.push(arg);
        }
        if let Some((h, _)) = created {
            self.bridge_announce(h);
        }
        let opcode = msg.opcode as u32;
        // The wl_region it names, for the plugin to read (ms_now).
        let region = msg.args.iter().find_map(|a| match a {
            Argument::Object(id) if !id.is_null() && id.interface().name == "wl_region" => self.plugin.handles.find_object(id),
            _ => None,
        });
        self.plugin.now_region = region.map(|r| self.plugin_region(r)).unwrap_or_default();
        self.plugin.now.client_pid = self.client_pid(client);
        let now = &mut self.plugin.now;
        now.region = region.unwrap_or(0);
        now.region_count = self.plugin.now_region.len() as u32;
        now.region_rects = self.plugin.now_region.as_ptr();
        let delivered = self
            .plugin_call(|m| {
                if let Some(f) = m.proto_request {
                    unsafe { f(m.this, obj, opcode, args.as_ptr(), args.len() as u32) }
                }
            })
            .is_some();
        self.plugin.now.region = 0;
        self.plugin.now.region_count = 0;
        if !delivered {
            tracing::debug!("protocol: {}.{} with no plugin loaded", iface.name, desc.name);
        }
        created.map(|(_, child)| Arc::new(BridgeObject { uid: self.plugin.uid, iface: child }) as Arc<dyn ObjectData<State>>)
    }

    fn bridge_destroyed(&mut self, id: ObjectId) {
        let Some(h) = self.plugin.handles.find_object(&id) else { return };
        if self.plugin.bridge.objects.remove(&h).is_some() {
            self.plugin_call(|m| {
                if let Some(f) = m.proto_destroyed {
                    unsafe { f(m.this, h) }
                }
            });
        }
        self.plugin.handles.forget_object(&id);
    }

    /// Its globals are advertised no more (its desk goes: desks.rs).
    pub fn plugin_drop_globals(&mut self) {
        for (_, (global, _)) in self.plugin.bridge.globals.drain() {
            self.display_handle.backend_handle().remove_global::<State>(global);
        }
    }

    pub fn plugin_proto_global(&mut self, xml: &str, name: &str, version: u32) -> Handle {
        let picked = self.plugin.handles.take_picked();
        let bridge = &mut self.plugin.bridge;
        if let Some((_, h)) = bridge.globals.get_mut(name) {
            // Advertised by the last version already: it goes by this one's number from now on.
            if let Some(p) = picked {
                if let Some(allow) = bridge.allows.remove(h) {
                    bridge.allows.insert(p, allow);
                }
                *h = p;
            }
            return *h;
        }
        if let Err(e) = self.plugin.bridge.load_file(xml) {
            tracing::warn!("protocol: {e}");
            return 0;
        }
        if !self.plugin.bridge.xml.contains_key(name) {
            tracing::warn!("protocol: no interface {name} in {xml}");
            return 0;
        }
        let iface = self.plugin.bridge.interface(name);
        let version = if version == 0 { iface.version } else { version.min(iface.version) };
        let allow = Arc::new(std::sync::RwLock::new(Allow::default()));
        let global = self.display_handle.backend_handle().create_global::<State>(iface, version, Arc::new(BridgeGlobal { uid: self.plugin.uid, iface, allow: allow.clone() }));
        let h = picked.unwrap_or_else(|| self.plugin.handles.fresh());
        self.plugin.bridge.globals.insert(name.to_string(), (global, h));
        self.plugin.bridge.allows.insert(h, allow);
        tracing::info!("protocol: advertising {name} v{version}");
        h
    }

    pub fn plugin_proto_send(&mut self, obj: Handle, opcode: u32, args: &[MsArg]) -> bool {
        let Some(o) = self.plugin.bridge.objects.get(&obj) else {
            tracing::warn!(target: "plugin", "proto_send: no protocol object {obj}");
            return false;
        };
        let (id, iface, version) = (o.id.clone(), o.iface, o.version);
        let Some(desc) = iface.events.get(opcode as usize) else {
            tracing::warn!(target: "plugin", "proto_send: {} has no event {opcode}", iface.name);
            return false;
        };
        if desc.since > version {
            tracing::warn!(target: "plugin", "proto_send: {}.{} needs version {} (object is v{version})", iface.name, desc.name, desc.since);
            return false;
        }
        if desc.signature.len() != args.len() {
            tracing::warn!(
                target: "plugin",
                "proto_send: {}.{} takes {} arguments, got {}",
                iface.name,
                desc.name,
                desc.signature.len(),
                args.len()
            );
            return false;
        }
        let mut out: Vec<Argument<ObjectId, std::os::fd::RawFd>> = Vec::with_capacity(args.len());
        for (n, (ty, a)) in desc.signature.iter().zip(args).enumerate() {
            let bytes = || unsafe { MsStr { ptr: a.data, len: a.len }.bytes() };
            let arg = match (*ty, a.ty) {
                (ArgumentType::Int, ARG_INT) => Argument::Int(a.i),
                (ArgumentType::Uint, ARG_UINT) => Argument::Uint(a.u),
                (ArgumentType::Fixed, ARG_FIXED) => Argument::Fixed((a.f * 256.0).round() as i32),
                (ArgumentType::Str(allow), ARG_STRING) => {
                    if a.data.is_null() {
                        if allow == AllowNull::No {
                            tracing::warn!(target: "plugin", "proto_send: {}.{} argument {n} can't be null", iface.name, desc.name);
                            return false;
                        }
                        Argument::Str(None)
                    } else {
                        let s: Vec<u8> = bytes().iter().copied().take_while(|b| *b != 0).collect();
                        Argument::Str(Some(Box::new(CString::new(s).unwrap_or_default())))
                    }
                }
                (ArgumentType::Object(allow), ARG_OBJECT) => {
                    if a.object == 0 {
                        if allow == AllowNull::No {
                            tracing::warn!(target: "plugin", "proto_send: {}.{} argument {n} can't be null", iface.name, desc.name);
                            return false;
                        }
                        Argument::Object(ObjectId::null())
                    } else {
                        let Some(id) = self.plugin.handles.object_id(a.object) else {
                            tracing::warn!(target: "plugin", "proto_send: no object {}", a.object);
                            return false;
                        };
                        Argument::Object(id)
                    }
                }
                (ArgumentType::NewId, ARG_NEW_ID) => {
                    let Some(id) = self.plugin.handles.object_id(a.object) else {
                        tracing::warn!(target: "plugin", "proto_send: new_id {} wasn't made by proto_create", a.object);
                        return false;
                    };
                    Argument::NewId(id)
                }
                (ArgumentType::Array, ARG_ARRAY) => Argument::Array(Box::new(bytes().to_vec())),
                (ArgumentType::Fd, ARG_FD) => Argument::Fd(a.i),
                (want, got) => {
                    tracing::warn!(target: "plugin", "proto_send: {}.{} argument {n} is {want:?}, got ms_arg type {got}", iface.name, desc.name);
                    return false;
                }
            };
            out.push(arg);
        }
        let msg = Message { sender_id: id, opcode: opcode as u16, args: out.into() };
        self.display_handle.backend_handle().send_event(msg).is_ok()
    }

    pub fn plugin_proto_create(&mut self, client: Handle, name: &str, version: u32) -> Handle {
        let picked = self.plugin.handles.take_picked();
        let h = self.proto_create(client, name, version, picked);
        // The plugin has its number already: an object that didn't come to be is one that is gone.
        if let (0, Some(p)) = (h, picked) {
            let uid = self.desk_uid();
            self.loop_handle.insert_idle(move |state| {
                state.on_desk(uid, |s| {
                    s.plugin_call(|m| {
                        if let Some(f) = m.proto_destroyed {
                            unsafe { f(m.this, p) }
                        }
                    })
                });
            });
        }
        h
    }

    fn proto_create(&mut self, client: Handle, name: &str, version: u32, picked: Option<Handle>) -> Handle {
        let Some(client_id) = self.plugin.handles.client_id(client) else {
            tracing::warn!(target: "plugin", "proto_create: no client {client}");
            return 0;
        };
        if !self.plugin.bridge.xml.contains_key(name) {
            tracing::warn!(target: "plugin", "proto_create: {name} isn't in a registered protocol");
            return 0;
        }
        let iface = self.plugin.bridge.interface(name);
        let version = version.clamp(1, iface.version);
        let data: Arc<dyn ObjectData<State>> = Arc::new(BridgeObject { uid: self.plugin.uid, iface });
        match self.display_handle.backend_handle().create_object::<State>(client_id.clone(), iface, version, data) {
            Ok(id) => {
                if let Some(p) = picked {
                    self.plugin.handles.name_object(&id, p);
                }
                self.bridge_adopt(id, iface, version, &client_id)
            }
            Err(e) => {
                tracing::warn!(target: "plugin", "proto_create {name}: {e:?}");
                0
            }
        }
    }

    pub fn plugin_proto_destroy(&mut self, obj: Handle) {
        if let Some(o) = self.plugin.bridge.objects.get(&obj) {
            let id = o.id.clone();
            let _ = self.display_handle.backend_handle().destroy_object::<State>(&id);
        }
    }

    pub fn plugin_proto_error(&mut self, obj: Handle, code: u32, message: &str) {
        if let Some(id) = self.plugin.handles.object_id(obj) {
            // (wayland-backend hands the text to libwayland as a printf format.)
            let message = CString::new(message.replace('%', "%%")).unwrap_or_default();
            self.display_handle.backend_handle().post_error(id, code, message);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const XML: &str = r#"<protocol name="t">
      <interface name="t_manager" version="3">
        <request name="destroy" type="destructor"/>
        <request name="get_thing" since="2">
          <arg name="id" type="new_id" interface="t_thing"/>
          <arg name="surface" type="object" interface="wl_surface" allow-null="true"/>
          <arg name="scope" type="string"/>
        </request>
        <event name="done"><arg name="serial" type="uint"/><arg name="x" type="fixed"/></event>
      </interface>
      <interface name="t_thing" version="1">
        <request name="set" ><arg name="a" type="array"/><arg name="fd" type="fd"/></request>
      </interface>
    </protocol>"#;

    #[test]
    fn builds_rust_and_c_descriptions_from_xml() {
        let mut b = Bridge::default();
        for i in parse_protocol(XML).unwrap() {
            b.xml.insert(i.name.clone(), i);
        }
        let m = b.interface("t_manager");
        assert_eq!(m.version, 3);
        assert_eq!(m.requests.len(), 2);
        assert!(m.requests[0].is_destructor);
        let get = &m.requests[1];
        assert_eq!(get.since, 2);
        assert_eq!(get.child_interface.unwrap().name, "t_thing");
        assert_eq!(get.arg_interfaces[0].name, "wl_surface");
        let c = m.c_ptr.unwrap();
        assert_eq!(c.request_count, 2);
        let sig = unsafe { std::ffi::CStr::from_ptr((*c.requests.add(1)).signature) };
        assert_eq!(sig.to_str().unwrap(), "2n?os");
        let ev = unsafe { std::ffi::CStr::from_ptr((*c.events).signature) };
        assert_eq!(ev.to_str().unwrap(), "uf");
        let thing = b.interface("t_thing");
        let sig = unsafe { std::ffi::CStr::from_ptr((*thing.c_ptr.unwrap().requests).signature) };
        assert_eq!(sig.to_str().unwrap(), "ah");
    }
}

impl State {
    /// proto_global_allow: restricts a plugin global to these processes
    /// (pid, or the executable's path); pid 0 with no path lifts it.
    pub fn plugin_proto_global_allow(&mut self, global: Handle, pid: u32, exe: &str) -> bool {
        let Some(allow) = self.plugin.bridge.allows.get(&global) else { return false };
        let Ok(mut a) = allow.write() else { return false };
        if pid == 0 && exe.is_empty() {
            *a = Allow { sandboxed: a.sandboxed, ..Allow::default() };
        }
        if pid != 0 {
            a.pids.insert(pid);
        }
        if !exe.is_empty() {
            a.exes.insert(std::fs::canonicalize(exe).unwrap_or_else(|_| exe.into()));
        }
        true
    }

    /// proto_global_sandboxed: whether sandboxed clients see a plugin global.
    pub fn plugin_proto_global_sandboxed(&mut self, global: Handle, visible: bool) -> bool {
        let Some(allow) = self.plugin.bridge.allows.get(&global) else { return false };
        let Ok(mut a) = allow.write() else { return false };
        a.sandboxed = visible;
        true
    }

    /// window_sandbox: "engine\napp_id\ninstance_id" of a window's client
    /// when it came through a security context, else None.
    pub fn plugin_window_sandbox(&self, id: u64) -> Option<String> {
        let w = self.wm.get(id)?;
        let client = w.window.toplevel()?.wl_surface().client()?;
        let ctx = client.get_data::<crate::state::ClientState>()?.security.clone()?;
        Some(format!(
            "{}\n{}\n{}",
            ctx.sandbox_engine.unwrap_or_default(),
            ctx.app_id.unwrap_or_default(),
            ctx.instance_id.unwrap_or_default()
        ))
    }
}
