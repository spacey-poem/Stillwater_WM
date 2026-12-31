//! What the go-between knows of the protocols: the tables wayland-scanner makes of their XML. A global that isn't listed here is
//! not shown to the program: something nobody can say again to a new core is better never offered.

use wayland_backend::protocol::{Interface, MessageDesc};

mod own {
    pub mod effect {
        use wayland_client::protocol::__interfaces::*;
        wayland_scanner::generate_interfaces!("../../protocols/ext-background-effect-v1.xml");
    }
    pub mod touch {
        use wayland_client::protocol::__interfaces::*;
        wayland_scanner::generate_interfaces!("../../protocols/stillwater-touch-v1.xml");
    }
    pub mod appmenu {
        use wayland_client::protocol::__interfaces::*;
        wayland_scanner::generate_interfaces!("../../protocols/kde-appmenu.xml");
    }
}

pub use wayland_client::protocol::__interfaces::{WL_CALLBACK_INTERFACE as CALLBACK, WL_DISPLAY_INTERFACE as DISPLAY, WL_REGISTRY_INTERFACE as REGISTRY};
pub use wayland_client::protocol::__interfaces::WL_OUTPUT_INTERFACE as OUTPUT;

/// The global of this name, if programs behind the go-between may have it.
pub fn global(name: &str) -> Option<&'static Interface> {
    use wayland_client::protocol::__interfaces as wl;
    use wayland_protocols::{wp, xdg};
    let all: &[&'static Interface] = &[
        &wl::WL_COMPOSITOR_INTERFACE,
        &wl::WL_SUBCOMPOSITOR_INTERFACE,
        &wl::WL_SHM_INTERFACE,
        &wl::WL_SEAT_INTERFACE,
        &wl::WL_OUTPUT_INTERFACE,
        &wl::WL_DATA_DEVICE_MANAGER_INTERFACE,
        &xdg::shell::client::__interfaces::XDG_WM_BASE_INTERFACE,
        &xdg::decoration::zv1::client::__interfaces::ZXDG_DECORATION_MANAGER_V1_INTERFACE,
        &xdg::activation::v1::client::__interfaces::XDG_ACTIVATION_V1_INTERFACE,
        &xdg::toplevel_icon::v1::client::__interfaces::XDG_TOPLEVEL_ICON_MANAGER_V1_INTERFACE,
        &xdg::xdg_output::zv1::client::__interfaces::ZXDG_OUTPUT_MANAGER_V1_INTERFACE,
        &xdg::foreign::zv2::client::__interfaces::ZXDG_EXPORTER_V2_INTERFACE,
        &xdg::foreign::zv2::client::__interfaces::ZXDG_IMPORTER_V2_INTERFACE,
        &wp::viewporter::client::__interfaces::WP_VIEWPORTER_INTERFACE,
        &wp::fractional_scale::v1::client::__interfaces::WP_FRACTIONAL_SCALE_MANAGER_V1_INTERFACE,
        &wp::cursor_shape::v1::client::__interfaces::WP_CURSOR_SHAPE_MANAGER_V1_INTERFACE,
        &wp::presentation_time::client::__interfaces::WP_PRESENTATION_INTERFACE,
        &wp::single_pixel_buffer::v1::client::__interfaces::WP_SINGLE_PIXEL_BUFFER_MANAGER_V1_INTERFACE,
        &wp::linux_dmabuf::zv1::client::__interfaces::ZWP_LINUX_DMABUF_V1_INTERFACE,
        &wp::linux_drm_syncobj::v1::client::__interfaces::WP_LINUX_DRM_SYNCOBJ_MANAGER_V1_INTERFACE,
        &wp::idle_inhibit::zv1::client::__interfaces::ZWP_IDLE_INHIBIT_MANAGER_V1_INTERFACE,
        &wp::keyboard_shortcuts_inhibit::zv1::client::__interfaces::ZWP_KEYBOARD_SHORTCUTS_INHIBIT_MANAGER_V1_INTERFACE,
        &wp::pointer_constraints::zv1::client::__interfaces::ZWP_POINTER_CONSTRAINTS_V1_INTERFACE,
        &wp::pointer_gestures::zv1::client::__interfaces::ZWP_POINTER_GESTURES_V1_INTERFACE,
        &wp::relative_pointer::zv1::client::__interfaces::ZWP_RELATIVE_POINTER_MANAGER_V1_INTERFACE,
        &wp::primary_selection::zv1::client::__interfaces::ZWP_PRIMARY_SELECTION_DEVICE_MANAGER_V1_INTERFACE,
        &wp::text_input::zv3::client::__interfaces::ZWP_TEXT_INPUT_MANAGER_V3_INTERFACE,
        &wp::tablet::zv2::client::__interfaces::ZWP_TABLET_MANAGER_V2_INTERFACE,
        &wp::content_type::v1::client::__interfaces::WP_CONTENT_TYPE_MANAGER_V1_INTERFACE,
        &wp::tearing_control::v1::client::__interfaces::WP_TEARING_CONTROL_MANAGER_V1_INTERFACE,
        &wp::alpha_modifier::v1::client::__interfaces::WP_ALPHA_MODIFIER_V1_INTERFACE,
        &own::effect::EXT_BACKGROUND_EFFECT_MANAGER_V1_INTERFACE,
        &own::touch::STILLWATER_TOUCH_V1_INTERFACE,
        &own::appmenu::ORG_KDE_KWIN_APPMENU_MANAGER_INTERFACE,
    ];
    all.iter().copied().find(|i| i.name == name)
}

/// What nobody can say again to a new core, but some do need: a connection that takes one of these ends with its core, as it would have
/// without us. Everybody: sandboxes (Flatpak asks for a socket of its own with it, which is the core's, not ours: so the core knows
/// it for one). A tool run in a terminal (wl-copy, a picker): what the core would let it have.
pub fn brief(name: &str, tool: bool) -> Option<&'static Interface> {
    use wayland_protocols::{ext, wp};
    use wayland_protocols_wlr as wlr;
    let sandbox = &wp::security_context::v1::client::__interfaces::WP_SECURITY_CONTEXT_MANAGER_V1_INTERFACE;
    if !tool {
        return (name == sandbox.name).then_some(sandbox);
    }
    let all: &[&'static Interface] = &[
        sandbox,
        &ext::data_control::v1::client::__interfaces::EXT_DATA_CONTROL_MANAGER_V1_INTERFACE,
        &ext::foreign_toplevel_list::v1::client::__interfaces::EXT_FOREIGN_TOPLEVEL_LIST_V1_INTERFACE,
        &wlr::data_control::v1::client::__interfaces::ZWLR_DATA_CONTROL_MANAGER_V1_INTERFACE,
        &wlr::layer_shell::v1::client::__interfaces::ZWLR_LAYER_SHELL_V1_INTERFACE,
    ];
    all.iter().copied().find(|i| i.name == name)
}

/// The number of the request (event) of this name.
pub fn number(of: &[MessageDesc], name: &str) -> Option<u16> {
    of.iter().position(|m| m.name == name).map(|n| n as u16)
}

#[cfg(test)]
mod tests {
    use super::*;
    use wayland_backend::protocol::ArgumentType as Is;

    #[test]
    fn a_bind_says_what_it_binds() {
        assert!(matches!(REGISTRY.requests[0].signature, [Is::Uint, Is::Str(_), Is::Uint, Is::NewId]));
        assert_eq!(global("wl_seat").unwrap().version >= 9, true);
        assert!(global("zwlr_data_control_manager_v1").is_none());
        assert!(brief("zwlr_data_control_manager_v1", true).is_some() && brief("zwlr_data_control_manager_v1", false).is_none());
        assert!(brief("wp_security_context_manager_v1", false).is_some() && brief("wl_seat", true).is_none());
    }
}
