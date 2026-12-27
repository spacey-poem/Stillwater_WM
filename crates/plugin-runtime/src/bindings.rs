//! Typed bindings generated from sdk/wit at compile time. A change to the WIT that the runtime
//! doesn't follow is a compile error here, not a silent mismatch at run time.
//!
//! The host-side resources (surface, canvas, path, image) are mapped to our own structs in
//! state.rs. settings-ui and standalone reuse shell's interfaces, so each host function is written once.

pub mod shell {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "shell",
        with: {
            "stillwater:plugin/surface.surface": crate::state::SurfaceRep,
            "stillwater:plugin/draw.canvas": crate::state::CanvasRep,
            "stillwater:plugin/draw.path": crate::state::PathRep,
            "stillwater:plugin/draw.image": crate::state::ImageRep,
            "stillwater:plugin/draw.raster": crate::state::RasterRep,
        },
    });
}

pub mod settings_ui {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "settings-ui",
        with: {
            "stillwater:plugin/types": crate::bindings::shell::stillwater::plugin::types,
            "stillwater:plugin/host": crate::bindings::shell::stillwater::plugin::host,
            "stillwater:plugin/storage": crate::bindings::shell::stillwater::plugin::storage,
            "stillwater:plugin/settings": crate::bindings::shell::stillwater::plugin::settings,
            "stillwater:plugin/notify": crate::bindings::shell::stillwater::plugin::notify,
            "stillwater:plugin/theme": crate::bindings::shell::stillwater::plugin::theme,
            "stillwater:plugin/input-types": crate::bindings::shell::stillwater::plugin::input_types,
            "stillwater:plugin/surface": crate::bindings::shell::stillwater::plugin::surface,
            "stillwater:plugin/draw": crate::bindings::shell::stillwater::plugin::draw,
            "stillwater:plugin/controls": crate::bindings::shell::stillwater::plugin::controls,
        },
    });
}

pub mod standalone {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "standalone",
        with: {
            "stillwater:plugin/types": crate::bindings::shell::stillwater::plugin::types,
            "stillwater:plugin/host": crate::bindings::shell::stillwater::plugin::host,
            "stillwater:plugin/storage": crate::bindings::shell::stillwater::plugin::storage,
            "stillwater:plugin/settings": crate::bindings::shell::stillwater::plugin::settings,
            "stillwater:plugin/notify": crate::bindings::shell::stillwater::plugin::notify,
            "stillwater:plugin/launch": crate::bindings::shell::stillwater::plugin::launch,
            "stillwater:plugin/theme": crate::bindings::shell::stillwater::plugin::theme,
            "stillwater:plugin/input-types": crate::bindings::shell::stillwater::plugin::input_types,
            "stillwater:plugin/surface": crate::bindings::shell::stillwater::plugin::surface,
            "stillwater:plugin/draw": crate::bindings::shell::stillwater::plugin::draw,
            "stillwater:plugin/controls": crate::bindings::shell::stillwater::plugin::controls,
            "stillwater:plugin/feeds": crate::bindings::shell::stillwater::plugin::feeds,
        },
    });
}

pub mod ime {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "ime",
        with: {
            "stillwater:plugin/types": crate::bindings::shell::stillwater::plugin::types,
            "stillwater:plugin/host": crate::bindings::shell::stillwater::plugin::host,
            "stillwater:plugin/storage": crate::bindings::shell::stillwater::plugin::storage,
            "stillwater:plugin/settings": crate::bindings::shell::stillwater::plugin::settings,
            "stillwater:plugin/input-types": crate::bindings::shell::stillwater::plugin::input_types,
        },
    });
}

pub mod corrector {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "corrector",
        with: {
            "stillwater:plugin/types": crate::bindings::shell::stillwater::plugin::types,
            "stillwater:plugin/host": crate::bindings::shell::stillwater::plugin::host,
            "stillwater:plugin/settings": crate::bindings::shell::stillwater::plugin::settings,
            "stillwater:plugin/ime-assets": crate::bindings::ime::stillwater::plugin::ime_assets,
        },
    });
}

pub mod files_plugin {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "files-plugin",
        with: {
            "stillwater:plugin/types": crate::bindings::shell::stillwater::plugin::types,
            "stillwater:plugin/host": crate::bindings::shell::stillwater::plugin::host,
            "stillwater:plugin/storage": crate::bindings::shell::stillwater::plugin::storage,
            "stillwater:plugin/settings": crate::bindings::shell::stillwater::plugin::settings,
            "stillwater:plugin/notify": crate::bindings::shell::stillwater::plugin::notify,
            "stillwater:plugin/theme": crate::bindings::shell::stillwater::plugin::theme,
            "stillwater:plugin/input-types": crate::bindings::shell::stillwater::plugin::input_types,
            "stillwater:plugin/surface": crate::bindings::shell::stillwater::plugin::surface,
            "stillwater:plugin/draw": crate::bindings::shell::stillwater::plugin::draw,
            "stillwater:plugin/controls": crate::bindings::shell::stillwater::plugin::controls,
            "stillwater:plugin/http": crate::bindings::standalone::stillwater::plugin::http,
            "stillwater:plugin/clipboard": crate::bindings::standalone::stillwater::plugin::clipboard,
        },
    });
}

pub mod files_archive {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "files-archive",
        with: {
            "stillwater:plugin/types": crate::bindings::shell::stillwater::plugin::types,
            "stillwater:plugin/host": crate::bindings::shell::stillwater::plugin::host,
            "stillwater:plugin/storage": crate::bindings::shell::stillwater::plugin::storage,
            "stillwater:plugin/settings": crate::bindings::shell::stillwater::plugin::settings,
        },
    });
}

pub mod lock {
    wasmtime::component::bindgen!({
        path: "../../sdk/wit",
        world: "lock",
        with: {
            "stillwater:plugin/types": crate::bindings::shell::stillwater::plugin::types,
            "stillwater:plugin/host": crate::bindings::shell::stillwater::plugin::host,
            "stillwater:plugin/settings": crate::bindings::shell::stillwater::plugin::settings,
            "stillwater:plugin/theme": crate::bindings::shell::stillwater::plugin::theme,
            "stillwater:plugin/input-types": crate::bindings::shell::stillwater::plugin::input_types,
            "stillwater:plugin/surface": crate::bindings::shell::stillwater::plugin::surface,
            "stillwater:plugin/draw": crate::bindings::shell::stillwater::plugin::draw,
            "stillwater:plugin/controls": crate::bindings::shell::stillwater::plugin::controls,
            "stillwater:plugin/system": crate::bindings::shell::stillwater::plugin::system,
        },
    });
}

pub use corrector::stillwater::plugin::{corrector_types, lexicon};
pub use files_archive::exports::stillwater::plugin::archive_provider as files_archive_exp;
pub use files_archive::stillwater::plugin::files_archive_host;
pub use files_plugin::exports::stillwater::plugin::files_provider;
pub use files_plugin::stillwater::plugin::files_host;
pub use ime::exports::stillwater::plugin::ime_engine;
pub use ime::stillwater::plugin::ime_assets;
pub use settings_ui::stillwater::plugin::bar_settings;
pub use standalone::stillwater::plugin::{app_host, clipboard, files, frame, http, media, montage, player, sockets, stacks, video, web_resolver};

// bar-model is imported implicitly: the exported bar-style uses its types.
pub use shell::stillwater::plugin::{
    bar_layout, bar_model, bar_widget_host, controls, draw, feeds, host, input_types, launch, notify, settings, storage, surface,
    system, theme, types, window_motion, wm,
};
