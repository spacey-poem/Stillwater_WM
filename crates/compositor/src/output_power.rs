//! wlr-output-power-management-unstable-v1: swayidle's "screen off after N
//! minutes" (and its resume). An output switched off stops being drawn; on
//! the udev backend its CRTC is cleared (DPMS off, planes off) and the next
//! frame queued after switching it on brings it back.

use std::collections::HashSet;

use smithay::output::Output;
use smithay::reexports::wayland_protocols_wlr::output_power_management::v1::server::{
    zwlr_output_power_manager_v1::{self, ZwlrOutputPowerManagerV1},
    zwlr_output_power_v1::{self, Mode, ZwlrOutputPowerV1},
};
use smithay::reexports::wayland_server::{Client, DataInit, Dispatch, DisplayHandle, GlobalDispatch, New, Resource};

use crate::state::State;

const VERSION: u32 = 1;

pub struct OutputPower {
    /// Every power object, with the output it controls.
    objects: Vec<(ZwlrOutputPowerV1, Output)>,
    /// Outputs switched off, by name.
    off: HashSet<String>,
}

impl OutputPower {
    pub fn new(dh: &DisplayHandle) -> OutputPower {
        dh.create_global::<State, ZwlrOutputPowerManagerV1, _>(VERSION, ());
        OutputPower { objects: Vec::new(), off: HashSet::new() }
    }

    pub fn is_off(&self, output: &Output) -> bool {
        self.off.contains(&output.name())
    }

    fn mode_of(&self, output: &Output) -> Mode {
        if self.is_off(output) {
            Mode::Off
        } else {
            Mode::On
        }
    }
}

impl State {
    /// Switches an output's power; every client watching it hears the mode.
    pub fn set_output_power(&mut self, output: &Output, on: bool) {
        let changed = if on { self.output_power.off.remove(&output.name()) } else { self.output_power.off.insert(output.name()) };
        if !changed {
            return;
        }
        tracing::info!("output {}: power {}", output.name(), if on { "on" } else { "off" });
        if !on {
            self.backend_output_off(output);
        }
        self.needs_redraw = true;
        let mode = self.output_power.mode_of(output);
        self.output_power.objects.retain(|(o, _)| o.is_alive());
        for (o, out) in &self.output_power.objects {
            if out == output {
                o.mode(mode);
            }
        }
    }
}

impl GlobalDispatch<ZwlrOutputPowerManagerV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<ZwlrOutputPowerManagerV1>, _: &(), init: &mut DataInit<'_, State>) {
        init.init(resource, ());
    }

    /// The outputs are the machine's: the primary account's alone (users.rs).
    fn can_view(client: Client, _: &()) -> bool {
        crate::users::trusted(&client)
    }
}

impl Dispatch<ZwlrOutputPowerManagerV1, ()> for State {
    fn request(
        state: &mut State,
        _: &Client,
        _: &ZwlrOutputPowerManagerV1,
        request: zwlr_output_power_manager_v1::Request,
        _: &(),
        _: &DisplayHandle,
        init: &mut DataInit<'_, State>,
    ) {
        if let zwlr_output_power_manager_v1::Request::GetOutputPower { id, output } = request {
            match Output::from_resource(&output) {
                Some(out) => {
                    let power = init.init(id, Some(out.clone()));
                    power.mode(state.output_power.mode_of(&out));
                    state.output_power.objects.push((power, out));
                }
                None => {
                    // An output that's gone: the object fails at once.
                    let power = init.init(id, None);
                    power.failed();
                }
            }
        }
    }
}

impl Dispatch<ZwlrOutputPowerV1, Option<Output>> for State {
    fn request(
        state: &mut State,
        client: &Client,
        power: &ZwlrOutputPowerV1,
        request: zwlr_output_power_v1::Request,
        output: &Option<Output>,
        _: &DisplayHandle,
        _: &mut DataInit<'_, State>,
    ) {
        match request {
            zwlr_output_power_v1::Request::SetMode { mode } => {
                let Some(output) = output else {
                    power.failed();
                    return;
                };
                // Somebody's idle timer goes on while they are away: not over who is on screen.
                if !crate::users::sees_screen(client) {
                    return;
                }
                let on = !matches!(mode.into_result(), Ok(Mode::Off));
                state.set_output_power(output, on);
            }
            zwlr_output_power_v1::Request::Destroy => {
                state.output_power.objects.retain(|(o, _)| o != power);
            }
            _ => {}
        }
    }
}
