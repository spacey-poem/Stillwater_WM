//! One light model for every drop shadow — a port of shadow_model.hpp.
//!
//! Things sit at a continuous height z above the desktop, and the shadow one
//! casts grows with the gap: blur and offset in proportion to it, as a real
//! penumbra does. Besides the drop shadow, everything casts ambient
//! occlusion: a tight, unshifted crease, darkest when the two all but touch.

use crate::config::ShadowConfig;

#[allow(dead_code)] // the full set of named heights, as in shadow_model.hpp
pub mod level {
    pub const DESKTOP: f32 = 0.0;
    pub const WINDOW: f32 = 1.0;
    pub const CHROME: f32 = 1.25;
    pub const CARRIED: f32 = 1.4;
    pub const PIP: f32 = 1.5;
    pub const POPOUT: f32 = 2.0;
    pub const NOTICE: f32 = 3.0;
}

#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct ShadowLook {
    pub blur_px: f32,
    pub offset_y: f32,
    pub alpha: f32,
}

impl ShadowLook {
    pub fn visible(&self) -> bool {
        self.blur_px > 0.0 && self.alpha > 0.002
    }
}

const CONTACT_FADE_Z: f32 = 0.25;
const AMBIENT_BLUR_PX: f32 = 8.0;
const AMBIENT_BLUR_PER_Z: f32 = 12.0;
const AMBIENT_REACH_Z: f32 = 0.6;

pub fn z_for_level(cfg: &ShadowConfig, lv: f32) -> f32 {
    let wz = cfg.window_z.max(0.0);
    if lv <= level::WINDOW {
        return lv.max(0.0) * wz;
    }
    let step = wz.max(cfg.popout_z) - wz;
    if lv <= level::POPOUT {
        return wz + (lv - level::WINDOW) * step;
    }
    wz + step + (lv - level::POPOUT) * step
}

/// The shadow something at `z_caster` casts on a surface at `z_receiver`.
pub fn cast(cfg: &ShadowConfig, z_caster: f32, z_receiver: f32, receiver_alpha: f32, scale: f32) -> ShadowLook {
    let dz = z_caster - z_receiver;
    if dz <= 0.0 || cfg.blur_per_z <= 0.0 {
        return ShadowLook::default();
    }
    ShadowLook {
        blur_px: (cfg.blur_per_z * cfg.spread.max(0.05) * dz * scale).round().max(1.0),
        offset_y: (cfg.offset_per_z * dz * scale).round(),
        alpha: cfg.alpha * receiver_alpha * (dz / CONTACT_FADE_Z).clamp(0.0, 1.0),
    }
}

/// The occlusion crease the same caster leaves on that receiver.
pub fn occlude(cfg: &ShadowConfig, z_caster: f32, z_receiver: f32, receiver_alpha: f32, scale: f32) -> ShadowLook {
    let dz = z_caster - z_receiver;
    if dz <= 0.0 || cfg.ambient <= 0.0 {
        return ShadowLook::default();
    }
    ShadowLook {
        blur_px: ((AMBIENT_BLUR_PX + AMBIENT_BLUR_PER_Z * dz) * scale).round().max(1.0),
        offset_y: 0.0,
        alpha: cfg.ambient * receiver_alpha * (-dz / AMBIENT_REACH_Z).exp() * (dz / 0.05).clamp(0.0, 1.0),
    }
}


#[cfg(test)]
mod tests {
    use super::*;

    fn over_desktop(cfg: &ShadowConfig, lv: f32) -> (ShadowLook, ShadowLook) {
        let z = z_for_level(cfg, lv);
        (cast(cfg, z, 0.0, 1.0, 1.0), occlude(cfg, z, 0.0, 1.0, 1.0))
    }

    #[test]
    fn window_casts_its_own_settings() {
        let cfg = ShadowConfig::default();
        let (drop, ao) = over_desktop(&cfg, level::WINDOW);
        assert_eq!(drop.blur_px, 24.0);
        assert_eq!(drop.offset_y, 8.0);
        assert!((drop.alpha - 0.45).abs() < 1e-6);
        assert!(ao.visible());
        let (pop, _) = over_desktop(&cfg, level::POPOUT);
        assert_eq!(pop.blur_px, 36.0);
        assert_eq!(pop.offset_y, 12.0);
    }

    #[test]
    fn penumbra_follows_the_height_difference() {
        let cfg = ShadowConfig::default();
        let pip = z_for_level(&cfg, level::PIP);
        let win = z_for_level(&cfg, level::WINDOW);
        let on_desktop = cast(&cfg, pip, 0.0, 1.0, 1.0);
        let on_window = cast(&cfg, pip, win, 1.0, 1.0);
        assert!(on_window.blur_px < on_desktop.blur_px);
        assert!(on_window.offset_y < on_desktop.offset_y);
        assert!(!cast(&cfg, win, win, 1.0, 1.0).visible());
    }

    #[test]
    fn spread_softens_the_penumbra() {
        let mut cfg = ShadowConfig::default();
        let z = z_for_level(&cfg, level::WINDOW);
        let base = cast(&cfg, z, 0.0, 1.0, 1.0);
        cfg.spread = 2.0;
        assert_eq!(cast(&cfg, z, 0.0, 1.0, 1.0).blur_px, base.blur_px * 2.0);
    }
}
