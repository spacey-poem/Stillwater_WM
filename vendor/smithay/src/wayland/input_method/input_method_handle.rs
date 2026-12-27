use std::{
    fmt,
    sync::{Arc, Mutex},
};

use tracing::{debug, warn};
use wayland_protocols_misc::zwp_input_method_v2::server::{
    zwp_input_method_keyboard_grab_v2::ZwpInputMethodKeyboardGrabV2,
    zwp_input_method_v2::{self, ZwpInputMethodV2},
    zwp_input_popup_surface_v2::ZwpInputPopupSurfaceV2,
};
use wayland_server::{backend::ClientId, protocol::wl_surface::WlSurface};
use wayland_server::{
    protocol::wl_keyboard::KeymapFormat, Client, DataInit, Dispatch, DisplayHandle, Resource,
};

use crate::{
    input::{keyboard::KeyboardHandle, SeatHandler},
    utils::{alive_tracker::AliveTracker, Logical, Rectangle, SERIAL_COUNTER},
    wayland::{compositor, seat::WaylandFocus, text_input::TextInputHandle},
};

use super::{
    input_method_keyboard_grab::InputMethodKeyboardGrab,
    input_method_popup_surface::{PopupHandle, PopupParent, PopupSurface},
    InputMethodHandler, InputMethodKeyboardUserData, InputMethodManagerState,
    InputMethodPopupSurfaceUserData, INPUT_POPUP_SURFACE_ROLE,
};

#[derive(Default, Debug)]
pub(crate) struct InputMethod {
    pub instance: Option<Instance>,
    pub popup_handle: PopupHandle,
    pub keyboard_grab: InputMethodKeyboardGrab,
}

#[derive(Debug)]
pub(crate) struct Instance {
    pub object: ZwpInputMethodV2,
    pub serial: u32,
    /// MyShell: the double-buffered state, applied on commit (the protocol
    /// says so; upstream forwarded each request at once).
    pub pending: PendingCommit,
    /// MyShell: the preedit of the last applied commit, re-sent before a
    /// text input's commit is acknowledged (its `done` would clear it).
    pub preedit: Option<(String, i32, i32)>,
}

/// What the input method has asked for since its last commit.
#[derive(Debug, Default)]
pub(crate) struct PendingCommit {
    commit_string: Option<String>,
    preedit: Option<(String, i32, i32)>,
    delete: Option<(u32, u32)>,
}

impl Instance {
    /// Send the done incrementing the serial.
    pub(crate) fn done(&mut self) {
        self.object.done();
        self.serial += 1;
    }
}

/// Handle to an input method instance
#[derive(Default, Debug, Clone)]
pub struct InputMethodHandle {
    pub(crate) inner: Arc<Mutex<InputMethod>>,
}

/// MyShell: the input method of somebody who isn't on screen, with its popup and its grab.
#[derive(Default, Debug)]
pub struct ParkedInputMethod(InputMethod);

impl ParkedInputMethod {
    /// Whether nobody holds this slot.
    pub fn is_empty(&self) -> bool {
        self.0.instance.is_none()
    }

    /// Whether `object` holds this slot.
    pub fn holds(&self, object: &ZwpInputMethodV2) -> bool {
        self.0.instance.as_ref().is_some_and(|i| i.object == *object)
    }
}

impl InputMethodHandle {
    /// MyShell: the seat's slot and `parked` change places. Nothing is told: leave the text field first.
    pub fn trade(&self, parked: &mut ParkedInputMethod) {
        std::mem::swap(&mut *self.inner.lock().unwrap(), &mut parked.0);
    }

    pub(super) fn add_instance(&self, instance: &ZwpInputMethodV2) {
        let mut inner = self.inner.lock().unwrap();
        if inner.instance.as_ref().is_some_and(|i| i.object.is_alive()) {
            // MyShell: the newcomer is the one turned away (upstream told
            // the input method already holding the seat, and kept neither).
            instance.unavailable();
        } else {
            inner.instance = Some(Instance {
                object: instance.clone(),
                serial: 0,
                pending: PendingCommit::default(),
                preedit: None,
            });
        }
    }

    /// MyShell: `f` on the holder's pending state, if `object` is the holder.
    fn with_pending(&self, object: &ZwpInputMethodV2, f: impl FnOnce(&mut PendingCommit)) {
        let mut inner = self.inner.lock().unwrap();
        if let Some(instance) = inner.instance.as_mut().filter(|i| i.object == *object) {
            f(&mut instance.pending);
        }
    }

    /// MyShell: the holder's pending state, taken, with its current serial.
    fn take_pending(&self, object: &ZwpInputMethodV2) -> Option<(PendingCommit, u32)> {
        let mut inner = self.inner.lock().unwrap();
        let instance = inner.instance.as_mut().filter(|i| i.object == *object)?;
        Some((std::mem::take(&mut instance.pending), instance.serial))
    }

    /// MyShell: the input method's preedit as last committed.
    pub(crate) fn current_preedit(&self) -> Option<(String, i32, i32)> {
        let inner = self.inner.lock().unwrap();
        inner.instance.as_ref().and_then(|i| i.preedit.clone())
    }

    /// MyShell: remember the committed preedit.
    fn set_preedit(&self, object: &ZwpInputMethodV2, preedit: Option<(String, i32, i32)>) {
        let mut inner = self.inner.lock().unwrap();
        if let Some(instance) = inner.instance.as_mut().filter(|i| i.object == *object) {
            instance.preedit = preedit;
        }
    }

    /// Whether there's an active instance of input-method.
    pub fn has_instance(&self) -> bool {
        self.inner.lock().unwrap().instance.is_some()
    }

    /// Callback function to access the input method object
    pub(crate) fn with_instance<F>(&self, f: F)
    where
        F: FnOnce(&mut Instance),
    {
        let mut inner = self.inner.lock().unwrap();
        if let Some(instance) = inner.instance.as_mut() {
            f(instance);
        }
    }

    /// Callback function to access the input method.
    pub(crate) fn with_input_method<F>(&self, mut f: F)
    where
        F: FnMut(&mut InputMethod),
    {
        let mut inner = self.inner.lock().unwrap();
        f(&mut inner);
    }

    /// Indicates that an input method has grabbed a keyboard
    pub fn keyboard_grabbed(&self) -> bool {
        let inner = self.inner.lock().unwrap();
        let keyboard = inner.keyboard_grab.inner.lock().unwrap();
        keyboard.grab.is_some()
    }

    pub(crate) fn set_text_input_rectangle<D: SeatHandler + 'static>(
        &self,
        state: &mut D,
        rect: Rectangle<i32, Logical>,
    ) {
        let mut inner = self.inner.lock().unwrap();
        inner.popup_handle.rectangle = rect;

        let mut popup_surface = match inner.popup_handle.surface.clone() {
            Some(popup_surface) => popup_surface,
            None => return,
        };

        popup_surface.set_text_input_rectangle(rect.loc.x, rect.loc.y, rect.size.w, rect.size.h);

        if let Some(instance) = &inner.instance {
            let data = instance.object.data::<InputMethodUserData<D>>().unwrap();
            (data.popup_repositioned)(state, popup_surface);
        };
    }

    /// Activate input method on the given surface.
    pub(crate) fn activate_input_method<D: SeatHandler + 'static>(&self, state: &mut D, surface: &WlSurface) {
        self.with_input_method(|im| {
            if let Some(instance) = im.instance.as_ref() {
                instance.object.activate();
                if let Some(popup) = im.popup_handle.surface.as_mut() {
                    let data = instance.object.data::<InputMethodUserData<D>>().unwrap();
                    let location = (data.popup_geometry_callback)(state, surface);
                    // Remove old popup.
                    (data.dismiss_popup)(state, popup.clone());

                    // Add a new one with updated parent.
                    let parent = PopupParent {
                        surface: surface.clone(),
                        location,
                    };
                    popup.set_parent(Some(parent));
                    (data.new_popup)(state, popup.clone());
                }
            }
        });
    }

    /// Deactivate the active input method.
    ///
    /// The `done` is always send when deactivating IME.
    pub(crate) fn deactivate_input_method<D: SeatHandler + 'static>(&self, state: &mut D) {
        self.with_input_method(|im| {
            if let Some(instance) = im.instance.as_mut() {
                instance.object.deactivate();
                instance.done();
                instance.preedit = None;
                if let Some(popup) = im.popup_handle.surface.as_mut() {
                    let data = instance.object.data::<InputMethodUserData<D>>().unwrap();
                    if popup.get_parent().is_some() {
                        (data.dismiss_popup)(state, popup.clone());
                    }
                    popup.set_parent(None);
                }
            }
        });
    }
}

/// User data of ZwpInputMethodV2 object
pub struct InputMethodUserData<D: SeatHandler> {
    pub(super) handle: InputMethodHandle,
    pub(crate) text_input_handle: TextInputHandle,
    pub(crate) keyboard_handle: KeyboardHandle<D>,
    pub(crate) popup_geometry_callback: fn(&D, &WlSurface) -> Rectangle<i32, Logical>,
    pub(crate) new_popup: fn(&mut D, PopupSurface),
    pub(crate) popup_repositioned: fn(&mut D, PopupSurface),
    pub(crate) dismiss_popup: fn(&mut D, PopupSurface),
}

impl<D: SeatHandler> fmt::Debug for InputMethodUserData<D> {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("InputMethodUserData")
            .field("handle", &self.handle)
            .field("text_input_handle", &self.text_input_handle)
            .field("keyboard_handle", &self.keyboard_handle)
            .finish()
    }
}

impl<D> Dispatch<ZwpInputMethodV2, InputMethodUserData<D>, D> for InputMethodManagerState
where
    D: Dispatch<ZwpInputMethodV2, InputMethodUserData<D>>,
    D: Dispatch<ZwpInputPopupSurfaceV2, InputMethodPopupSurfaceUserData>,
    D: Dispatch<ZwpInputMethodKeyboardGrabV2, InputMethodKeyboardUserData<D>>,
    D: SeatHandler,
    D: InputMethodHandler,
    <D as SeatHandler>::KeyboardFocus: WaylandFocus,
    D: 'static,
{
    fn request(
        state: &mut D,
        _client: &Client,
        seat: &ZwpInputMethodV2,
        request: zwp_input_method_v2::Request,
        data: &InputMethodUserData<D>,
        _dh: &DisplayHandle,
        data_init: &mut DataInit<'_, D>,
    ) {
        match request {
            // MyShell: buffered until commit, and only for the input method
            // holding the seat (one turned away is inert).
            zwp_input_method_v2::Request::CommitString { text } => {
                data.handle.with_pending(seat, |p| p.commit_string = Some(text));
            }
            zwp_input_method_v2::Request::SetPreeditString {
                text,
                cursor_begin,
                cursor_end,
            } => {
                data.handle
                    .with_pending(seat, |p| p.preedit = Some((text, cursor_begin, cursor_end)));
            }
            zwp_input_method_v2::Request::DeleteSurroundingText {
                before_length,
                after_length,
            } => {
                data.handle
                    .with_pending(seat, |p| p.delete = Some((before_length, after_length)));
            }
            zwp_input_method_v2::Request::Commit { serial } => {
                let Some((pending, current_serial)) = data.handle.take_pending(seat) else {
                    return;
                };
                // MyShell: a deletion worked out against text that has
                // changed since (typing ran ahead of the input method)
                // would remove the wrong characters: drop the whole commit,
                // the input method gets the new state anyway (as wlroots).
                // Upstream applied it and sent the client a wrong serial,
                // which clients apply all the same.
                if serial != current_serial && pending.delete.is_some_and(|(before, _)| before > 0) {
                    debug!(serial, current_serial, "dropping a stale input-method commit");
                    return;
                }
                // MyShell: a composition is a field's: one that comes late, with no field
                // active any more, isn't kept for the next.
                let mut active = false;
                data.text_input_handle.with_active_text_input(|ti, _surface| {
                    active = true;
                    if let Some((before, after)) = pending.delete {
                        ti.delete_surrounding_text(before, after);
                    }
                    if let Some(text) = pending.commit_string.clone() {
                        ti.commit_string(Some(text));
                    }
                    if let Some((text, begin, end)) = pending.preedit.clone() {
                        ti.preedit_string(Some(text), begin, end);
                    }
                });
                data.handle.set_preedit(seat, pending.preedit.filter(|_| active));
                data.text_input_handle.done(false);
            }
            zwp_input_method_v2::Request::GetInputPopupSurface { id, surface } => {
                if compositor::give_role(&surface, INPUT_POPUP_SURFACE_ROLE).is_err()
                    && compositor::get_role(&surface) != Some(INPUT_POPUP_SURFACE_ROLE)
                {
                    // Protocol requires this raise an error, but doesn't define an error enum
                    seat.post_error(0u32, "Surface already has a role.");
                    return;
                }

                let parent = match data.text_input_handle.focus().clone() {
                    Some(parent) => {
                        let location = state.parent_geometry(&parent);
                        Some(PopupParent {
                            surface: parent,
                            location,
                        })
                    }
                    None => None,
                };
                let mut input_method = data.handle.inner.lock().unwrap();

                let instance = data_init.init(
                    id,
                    InputMethodPopupSurfaceUserData {
                        alive_tracker: AliveTracker::default(),
                    },
                );
                let popup_rect = Arc::new(Mutex::new(input_method.popup_handle.rectangle));
                let popup = PopupSurface::new(instance, surface, popup_rect, parent);
                input_method.popup_handle.surface = Some(popup.clone());
                if popup.get_parent().is_some() {
                    state.new_popup(popup);
                }
            }
            zwp_input_method_v2::Request::GrabKeyboard { keyboard } => {
                let input_method = data.handle.inner.lock().unwrap();
                data.keyboard_handle.set_grab(
                    state,
                    input_method.keyboard_grab.clone(),
                    SERIAL_COUNTER.next_serial(),
                );
                let instance = data_init.init(
                    keyboard,
                    InputMethodKeyboardUserData {
                        handle: input_method.keyboard_grab.clone(),
                        keyboard_handle: data.keyboard_handle.clone(),
                    },
                );
                let mut keyboard = input_method.keyboard_grab.inner.lock().unwrap();
                keyboard.grab = Some(instance.clone());
                keyboard.on = true;
                keyboard.text_input_handle = data.text_input_handle.clone();
                let guard = data.keyboard_handle.arc.internal.lock().unwrap();
                instance.repeat_info(guard.repeat_rate, guard.repeat_delay);
                let keymap_file = data.keyboard_handle.arc.keymap.lock().unwrap();
                let res = keymap_file.with_fd(false, |fd, size| {
                    instance.keymap(KeymapFormat::XkbV1, fd, size as u32);
                });

                if let Err(err) = res {
                    warn!(err = ?err, "Failed to send keymap to client");
                } else {
                    // Modifiers can be latched when taking the grab, thus we must send them to keep
                    // them in sync.
                    let mods = guard.mods_state.serialized;
                    instance.modifiers(
                        SERIAL_COUNTER.next_serial().into(),
                        mods.depressed,
                        mods.latched,
                        mods.locked,
                        mods.layout_effective,
                    );
                }
            }
            zwp_input_method_v2::Request::Destroy => {
                // Nothing to do
            }
            _ => unreachable!(),
        }
    }

    fn destroyed(
        _state: &mut D,
        _client: ClientId,
        _input_method: &ZwpInputMethodV2,
        data: &InputMethodUserData<D>,
    ) {
        // MyShell: only the holder's end frees the seat (upstream: any
        // input method's, the turned-away ones included).
        let mut inner = data.handle.inner.lock().unwrap();
        if inner.instance.as_ref().is_some_and(|i| i.object == *_input_method) {
            inner.instance = None;
            drop(inner);
            data.text_input_handle.leave();
        }
    }
}
