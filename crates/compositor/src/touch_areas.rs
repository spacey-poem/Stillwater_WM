//! stillwater_touch_v1 (protocols/): where on its surface a client that only knows a pointer wants a finger to drag at once
//! (touch.rs). Kept with the surface; read when a finger comes down on it.

use std::sync::Mutex;

use smithay::reexports::wayland_server::protocol::wl_region::WlRegion;
use smithay::reexports::wayland_server::protocol::wl_surface::WlSurface;
use smithay::reexports::wayland_server::{Client, DataInit, Dispatch, DisplayHandle, GlobalDispatch, New, Resource, Weak};
use smithay::utils::{Logical, Point};
use smithay::wayland::compositor::{get_region_attributes, with_states, RegionAttributes};

use crate::state::State;
use crate::touch::Grab;

#[allow(dead_code, non_camel_case_types, unused_unsafe, unused_variables, non_upper_case_globals, non_snake_case, unused_imports, missing_docs, clippy::all)]
mod wire {
    use smithay::reexports::wayland_server;
    use wayland_server::protocol::*;
    pub mod __interfaces {
        use smithay::reexports::wayland_server;
        use wayland_server::protocol::__interfaces::*;
        wayland_scanner::generate_interfaces!("../../protocols/stillwater-touch-v1.xml");
    }
    use self::__interfaces::*;
    wayland_scanner::generate_server_code!("../../protocols/stillwater-touch-v1.xml");
}
use wire::stillwater_touch_surface_v1::{self, StillwaterTouchSurfaceV1};
use wire::stillwater_touch_v1::{self, StillwaterTouchV1};

/// More boxes than this in a region: a finger only scrolls there.
const MOST_RECTS: usize = 512;

#[derive(Default)]
struct Areas {
    any: Option<RegionAttributes>,
    sideways: Option<RegionAttributes>,
}

pub fn create_global(dh: &DisplayHandle) {
    dh.create_global::<State, StillwaterTouchV1, _>(1, ());
}

/// What a finger does at once at a point of `surface` (its own coordinates).
pub fn grab_at(surface: &WlSurface, at: Point<f64, Logical>) -> Grab {
    with_states(surface, |s| {
        let Some(a) = s.data_map.get::<Mutex<Areas>>() else { return Grab::No };
        let a = a.lock().unwrap();
        let has = |r: &Option<RegionAttributes>| r.as_ref().is_some_and(|r| r.contains(at.to_i32_floor()));
        if has(&a.any) {
            Grab::Any
        } else if has(&a.sideways) {
            Grab::Sideways
        } else {
            Grab::No
        }
    })
}

fn set(surface: &WlSurface, areas: Areas) {
    if !surface.is_alive() {
        return;
    }
    with_states(surface, |s| {
        s.data_map.insert_if_missing_threadsafe(|| Mutex::new(Areas::default()));
        *s.data_map.get::<Mutex<Areas>>().unwrap().lock().unwrap() = areas;
    });
}

impl GlobalDispatch<StillwaterTouchV1, ()> for State {
    fn bind(_: &mut State, _: &DisplayHandle, _: &Client, resource: New<StillwaterTouchV1>, _: &(), init: &mut DataInit<'_, State>) {
        init.init(resource, ());
    }
}

impl Dispatch<StillwaterTouchV1, ()> for State {
    fn request(_: &mut State, _: &Client, _: &StillwaterTouchV1, request: stillwater_touch_v1::Request, _: &(), _: &DisplayHandle, init: &mut DataInit<'_, State>) {
        if let stillwater_touch_v1::Request::GetSurface { id, surface } = request {
            init.init(id, surface.downgrade());
        }
    }
}

impl Dispatch<StillwaterTouchSurfaceV1, Weak<WlSurface>> for State {
    fn request(
        _: &mut State,
        _: &Client,
        _: &StillwaterTouchSurfaceV1,
        request: stillwater_touch_surface_v1::Request,
        surface: &Weak<WlSurface>,
        _: &DisplayHandle,
        _: &mut DataInit<'_, State>,
    ) {
        let Ok(surface) = surface.upgrade() else { return };
        match request {
            stillwater_touch_surface_v1::Request::SetDragRegions { any, sideways } => {
                let of = |r: Option<WlRegion>| r.map(|r| get_region_attributes(&r)).filter(|r| r.rects.len() <= MOST_RECTS);
                set(&surface, Areas { any: of(any), sideways: of(sideways) });
            }
            stillwater_touch_surface_v1::Request::Destroy => set(&surface, Areas::default()),
        }
    }
}
