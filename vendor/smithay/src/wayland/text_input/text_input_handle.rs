use std::mem;
use std::sync::{Arc, Mutex};

use tracing::debug;
use wayland_protocols::wp::text_input::zv3::server::zwp_text_input_v3::{
    self, ChangeCause, ContentHint, ContentPurpose, ZwpTextInputV3,
};
use wayland_server::backend::{ClientId, ObjectId};
use wayland_server::{protocol::wl_surface::WlSurface, Dispatch, Resource};

use crate::input::SeatHandler;
use crate::utils::{Logical, Rectangle};
use crate::wayland::input_method::InputMethodHandle;

use super::TextInputManagerState;

#[derive(Default, Debug)]
pub(crate) struct TextInput {
    instances: Vec<Instance>,
    focus: Option<WlSurface>,
    active_text_input_id: Option<ObjectId>,
    /// MyShell: what the input method was last sent (None after enable).
    last_sent: Option<SentState>,
    /// MyShell: how often a field was enabled, an enabled one again too.
    enables: u32,
}

/// MyShell: the text field that has the keyboard (TextInputHandle::field()).
#[derive(Debug, Clone)]
pub struct TextField {
    /// The surface with the keyboard.
    pub surface: WlSurface,
    /// Another number each time a field is enabled, this one again too.
    pub enables: u32,
    /// What is written in it, once the client has said.
    pub content_type: Option<(ContentHint, ContentPurpose)>,
    /// Its cursor, in the surface's coordinates, once the client has said.
    pub cursor: Option<Rectangle<i32, Logical>>,
}

impl TextInput {
    fn with_focused_client_all_text_inputs<F>(&mut self, mut f: F)
    where
        F: FnMut(&ZwpTextInputV3, &WlSurface, u32),
    {
        if let Some(surface) = self.focus.as_ref().filter(|surface| surface.is_alive()) {
            for text_input in self.instances.iter() {
                let instance_id = text_input.instance.id();
                if instance_id.same_client_as(&surface.id()) {
                    f(&text_input.instance, surface, text_input.serial);
                    break;
                }
            }
        };
    }

    fn with_active_text_input<F>(&mut self, mut f: F)
    where
        F: FnMut(&ZwpTextInputV3, &WlSurface, u32),
    {
        let active_id = match &self.active_text_input_id {
            Some(active_text_input_id) => active_text_input_id,
            None => return,
        };

        let surface = match self.focus.as_ref().filter(|surface| surface.is_alive()) {
            Some(surface) => surface,
            None => return,
        };

        let surface_id = surface.id();
        if let Some(text_input) = self
            .instances
            .iter()
            .filter(|instance| instance.instance.id().same_client_as(&surface_id))
            .find(|instance| &instance.instance.id() == active_id)
        {
            f(&text_input.instance, surface, text_input.serial);
        }
    }
}

/// Handle to text input instances
#[derive(Default, Debug, Clone)]
pub struct TextInputHandle {
    pub(crate) inner: Arc<Mutex<TextInput>>,
}

/// MyShell: a seat's text fields, set aside for a moment.
#[derive(Debug)]
pub struct TextInputsAside(TextInput);

impl TextInputHandle {
    /// MyShell: every text field out of reach until put_back(): for a request of an input method
    /// that isn't the one on screen, which must neither read nor write there.
    pub fn set_aside(&self) -> TextInputsAside {
        TextInputsAside(mem::take(&mut *self.inner.lock().unwrap()))
    }

    /// MyShell: as they were before set_aside().
    pub fn put_back(&self, aside: TextInputsAside) {
        *self.inner.lock().unwrap() = aside.0;
    }

    pub(super) fn add_instance(&self, instance: &ZwpTextInputV3) {
        let mut inner = self.inner.lock().unwrap();
        inner.instances.push(Instance {
            instance: instance.clone(),
            serial: 0,
            pending_state: Default::default(),
            current: Default::default(),
            cursor: None,
        });
    }

    fn increment_serial(&self, text_input: &ZwpTextInputV3) {
        if let Some(instance) = self
            .inner
            .lock()
            .unwrap()
            .instances
            .iter_mut()
            .find(|instance| instance.instance == *text_input)
        {
            instance.serial += 1
        }
    }

    /// Return the currently focused surface.
    pub fn focus(&self) -> Option<WlSurface> {
        self.inner.lock().unwrap().focus.clone()
    }

    /// Advance the focus for the client to `surface`.
    ///
    /// This doesn't send any 'enter' or 'leave' events.
    pub fn set_focus(&self, surface: Option<WlSurface>) {
        self.inner.lock().unwrap().focus = surface;
    }

    /// Send `leave` on the text-input instance for the currently focused
    /// surface.
    pub fn leave(&self) {
        let mut inner = self.inner.lock().unwrap();
        // Leaving clears the active text input.
        inner.active_text_input_id = None;
        // NOTE: we implement it in a symmetrical way with `enter`.
        inner.with_focused_client_all_text_inputs(|text_input, focus, _| {
            text_input.leave(focus);
        });
    }

    /// Send `enter` on the text-input instance for the currently focused
    /// surface.
    pub fn enter(&self) {
        let mut inner = self.inner.lock().unwrap();
        // NOTE: protocol states that if we have multiple text inputs enabled, `enter` must
        // be send for each of them.
        inner.with_focused_client_all_text_inputs(|text_input, focus, _| {
            text_input.enter(focus);
        });
    }

    /// The `discard_state` is used when the input-method signaled that
    /// the state should be discarded and wrong serial sent.
    pub fn done(&self, discard_state: bool) {
        let mut inner = self.inner.lock().unwrap();
        inner.with_active_text_input(|text_input, _, serial| {
            if discard_state {
                debug!("discarding text-input state due to serial");
                // Discarding is done by sending non-matching serial.
                text_input.done(0);
            } else {
                text_input.done(serial);
            }
        });
    }

    /// Access the text-input instance for the currently focused surface.
    pub fn with_focused_text_input<F>(&self, mut f: F)
    where
        F: FnMut(&ZwpTextInputV3, &WlSurface),
    {
        let mut inner = self.inner.lock().unwrap();
        inner.with_focused_client_all_text_inputs(|ti, surface, _| {
            f(ti, surface);
        });
    }

    /// Access the active text-input instance for the currently focused surface.
    pub fn with_active_text_input<F>(&self, mut f: F)
    where
        F: FnMut(&ZwpTextInputV3, &WlSurface),
    {
        let mut inner = self.inner.lock().unwrap();
        inner.with_active_text_input(|ti, surface, _| {
            f(ti, surface);
        });
    }

    /// MyShell: the field that is active now.
    pub fn field(&self) -> Option<TextField> {
        let inner = self.inner.lock().unwrap();
        let active = inner.active_text_input_id.as_ref()?;
        let surface = inner.focus.as_ref().filter(|s| s.is_alive() && s.id().same_client_as(active))?;
        let i = inner.instances.iter().find(|i| &i.instance.id() == active)?;
        Some(TextField { surface: surface.clone(), enables: inner.enables, content_type: i.current.content_type, cursor: i.cursor })
    }

    /// MyShell: the active text-input's current surrounding text `(text, cursor, anchor)`.
    pub fn surrounding_text(&self) -> Option<(String, u32, u32)> {
        let inner = self.inner.lock().unwrap();
        let active_id = inner.active_text_input_id.as_ref()?;
        let surface = inner.focus.as_ref().filter(|s| s.is_alive())?;
        let surface_id = surface.id();
        inner
            .instances
            .iter()
            .filter(|i| i.instance.id().same_client_as(&surface_id))
            .find(|i| &i.instance.id() == active_id)
            .and_then(|i| i.current.surrounding_text.clone())
    }

    /// Call the callback with the serial of the active text_input or with the passed
    /// `default` one when empty.
    pub(crate) fn active_text_input_serial_or_default<F>(&self, default: u32, mut callback: F)
    where
        F: FnMut(u32),
    {
        let mut inner = self.inner.lock().unwrap();
        let mut should_default = true;
        inner.with_active_text_input(|_, _, serial| {
            should_default = false;
            callback(serial);
        });
        if should_default {
            callback(default)
        }
    }
}

/// User data of ZwpTextInputV3 object
#[derive(Debug)]
pub struct TextInputUserData {
    pub(super) handle: TextInputHandle,
    pub(crate) input_method_handle: InputMethodHandle,
}

impl<D> Dispatch<ZwpTextInputV3, TextInputUserData, D> for TextInputManagerState
where
    D: Dispatch<ZwpTextInputV3, TextInputUserData>,
    D: SeatHandler,
    D: 'static,
{
    fn request(
        state: &mut D,
        _client: &wayland_server::Client,
        resource: &ZwpTextInputV3,
        request: zwp_text_input_v3::Request,
        data: &TextInputUserData,
        _dhandle: &wayland_server::DisplayHandle,
        _data_init: &mut wayland_server::DataInit<'_, D>,
    ) {
        // Always increment serial to not desync with clients.
        let commit = matches!(request, zwp_text_input_v3::Request::Commit);
        if commit {
            data.handle.increment_serial(resource);
        }

        handle_request(state, resource, request, data);

        // MyShell: answer every commit with a `done` carrying its serial, as
        // wlroots-based compositors, Mutter and KWin do. Clients may hold
        // further state until they see it, and Chromium/Electron do: if only
        // input-method commits ever produce a `done`, Chromium's first
        // commit after enable is never answered and it stops sending
        // surrounding text (upstream sent none). `done` also applies the
        // pending preedit, empty unless just sent: re-send the input
        // method's composition first so the acknowledgement keeps it.
        if commit {
            let preedit = data.input_method_handle.current_preedit();
            let inner = data.handle.inner.lock().unwrap();
            if let Some(instance) = inner.instances.iter().find(|i| i.instance == *resource) {
                if inner.active_text_input_id == Some(resource.id()) {
                    if let Some((text, begin, end)) = preedit {
                        resource.preedit_string(Some(text), begin, end);
                    }
                }
                resource.done(instance.serial);
            }
        }
    }

    fn destroyed(state: &mut D, _client: ClientId, text_input: &ZwpTextInputV3, data: &TextInputUserData) {
        destroyed(state, text_input, data)
    }
}

fn handle_request<D>(
    state: &mut D,
    resource: &ZwpTextInputV3,
    request: zwp_text_input_v3::Request,
    data: &TextInputUserData,
) where
    D: SeatHandler,
    D: 'static,
{
    {

        // Discard requsets without any active input method instance.
        if !data.input_method_handle.has_instance() {
            debug!("discarding text-input request without IME running");
            return;
        }

        let focus = match data.handle.focus() {
            Some(focus) if focus.id().same_client_as(&resource.id()) => focus,
            _ => {
                debug!("discarding text-input request for unfocused client");
                return;
            }
        };

        let mut guard = data.handle.inner.lock().unwrap();
        let pending_state = match guard.instances.iter_mut().find_map(|instance| {
            if instance.instance == *resource {
                Some(&mut instance.pending_state)
            } else {
                None
            }
        }) {
            Some(pending_state) => pending_state,
            None => {
                debug!("got request for untracked text-input");
                return;
            }
        };

        match request {
            zwp_text_input_v3::Request::Enable => {
                pending_state.enable = Some(true);
            }
            zwp_text_input_v3::Request::Disable => {
                pending_state.enable = Some(false);
            }
            zwp_text_input_v3::Request::SetSurroundingText { text, cursor, anchor } => {
                pending_state.surrounding_text = Some((text, cursor as u32, anchor as u32));
            }
            zwp_text_input_v3::Request::SetTextChangeCause { cause } => {
                pending_state.text_change_cause = Some(cause.into_result().unwrap());
            }
            zwp_text_input_v3::Request::SetContentType { hint, purpose } => {
                pending_state.content_type =
                    Some((hint.into_result().unwrap(), purpose.into_result().unwrap()));
            }
            zwp_text_input_v3::Request::SetCursorRectangle { x, y, width, height } => {
                pending_state.cursor_rectangle = Some(Rectangle::new((x, y).into(), (width, height).into()));
            }
            zwp_text_input_v3::Request::Commit => {
                let mut new_state = mem::take(pending_state);
                let _ = pending_state;
                // MyShell: keep the client's whole current state (enable
                // resets it): the input method's surrounding text and
                // content type are set to initial values on each `done`, so
                // every `done` must carry them all (upstream sent only what
                // this commit changed, blanking the rest).
                let changed = {
                    let instance = guard
                        .instances
                        .iter_mut()
                        .find(|i| i.instance == *resource)
                        .unwrap();
                    if new_state.enable == Some(true) {
                        instance.current = SentState::default();
                        instance.cursor = None;
                    }
                    if new_state.cursor_rectangle.is_some() {
                        instance.cursor = new_state.cursor_rectangle;
                    }
                    if let Some(surrounding) = new_state.surrounding_text.take() {
                        instance.current.surrounding_text = Some(surrounding);
                    }
                    instance.current.text_change_cause =
                        new_state.text_change_cause.take().unwrap_or(ChangeCause::InputMethod);
                    if let Some(content_type) = new_state.content_type.take() {
                        instance.current.content_type = Some(content_type);
                    }
                    instance.current.clone()
                };
                let active_text_input_id = &mut guard.active_text_input_id;

                if active_text_input_id.is_some() && *active_text_input_id != Some(resource.id()) {
                    debug!("discarding text_input request since we already have an active one");
                    return;
                }

                match new_state.enable {
                    Some(true) => {
                        *active_text_input_id = Some(resource.id());
                        guard.last_sent = None;
                        guard.enables = guard.enables.wrapping_add(1);
                        // Drop the guard before calling to other subsystem.
                        drop(guard);
                        data.input_method_handle.activate_input_method(state, &focus);
                    }
                    Some(false) => {
                        *active_text_input_id = None;
                        guard.last_sent = None;
                        // Drop the guard before calling to other subsystem.
                        drop(guard);
                        data.input_method_handle.deactivate_input_method(state);
                        return;
                    }
                    None => {
                        if *active_text_input_id != Some(resource.id()) {
                            debug!("discarding text_input requests before enabling it");
                            return;
                        }

                        // Drop the guard before calling to other subsystems later on.
                        drop(guard);
                    }
                }

                if let Some(rect) = new_state.cursor_rectangle.take() {
                    data.input_method_handle
                        .set_text_input_rectangle::<D>(state, rect);
                }

                // MyShell: a commit that changes nothing the input method
                // sees (Chromium follows every text change with a
                // cursor-rectangle-only commit) gets no `done`: each one
                // bumps the serial the input method's commit must echo, so
                // a redundant one landing while it works out a correction
                // would make that correction stale (as wlroots).
                {
                    let mut inner = data.handle.inner.lock().unwrap();
                    if inner.last_sent.as_ref() == Some(&changed) {
                        return;
                    }
                    inner.last_sent = Some(changed.clone());
                }
                let SentState {
                    surrounding_text,
                    text_change_cause,
                    content_type,
                } = changed;
                data.input_method_handle.with_instance(move |input_method| {
                    if let Some((text, cursor, anchor)) = surrounding_text {
                        input_method.object.surrounding_text(text, cursor, anchor);
                        input_method.object.text_change_cause(text_change_cause);
                    }
                    if let Some((hint, purpose)) = content_type {
                        input_method.object.content_type(hint, purpose);
                    }
                    input_method.done();
                });
            }
            zwp_text_input_v3::Request::Destroy => {
                // Nothing to do
            }
            _ => unreachable!(),
        }
    }
}

fn destroyed<D>(state: &mut D, text_input: &ZwpTextInputV3, data: &TextInputUserData)
where
    D: SeatHandler,
    D: 'static,
{
    {
        let destroyed_id = text_input.id();
        let deactivate_im = {
            let mut inner = data.handle.inner.lock().unwrap();
            inner.instances.retain(|inst| inst.instance.id() != destroyed_id);
            // MyShell: an active field destroyed without a disable is over. Upstream kept it as the
            // active one, and every other field was refused until the keyboard went elsewhere.
            let was_active = inner.active_text_input_id.as_ref() == Some(&destroyed_id);
            if was_active {
                inner.active_text_input_id = None;
                inner.last_sent = None;
            }
            let destroyed_focused = inner
                .focus
                .as_ref()
                .map(|focus| focus.id().same_client_as(&destroyed_id))
                .unwrap_or(true);

            // Deactivate IM when we either lost focus entirely or destroyed text-input for the
            // currently focused client.
            was_active
                || destroyed_focused
                    && !inner
                        .instances
                        .iter()
                        .any(|inst| inst.instance.id().same_client_as(&destroyed_id))
        };

        if deactivate_im {
            data.input_method_handle.deactivate_input_method(state);
        }
    }
}

#[derive(Debug)]
struct Instance {
    instance: ZwpTextInputV3,
    serial: u32,
    pending_state: TextInputState,
    /// MyShell: the state as of the last commit.
    current: SentState,
    /// MyShell: where its cursor is, as last said.
    cursor: Option<Rectangle<i32, Logical>>,
}

/// MyShell: what the input method is told on `done`.
#[derive(Debug, Clone, PartialEq)]
struct SentState {
    surrounding_text: Option<(String, u32, u32)>,
    text_change_cause: ChangeCause,
    content_type: Option<(ContentHint, ContentPurpose)>,
}

impl Default for SentState {
    fn default() -> Self {
        Self {
            surrounding_text: None,
            text_change_cause: ChangeCause::InputMethod,
            content_type: None,
        }
    }
}

#[derive(Debug, Default)]
struct TextInputState {
    enable: Option<bool>,
    surrounding_text: Option<(String, u32, u32)>,
    content_type: Option<(ContentHint, ContentPurpose)>,
    cursor_rectangle: Option<Rectangle<i32, Logical>>,
    text_change_cause: Option<ChangeCause>,
}
