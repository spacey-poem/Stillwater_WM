//! Every named animation curve, for each motion style, in one table — a port
//! of `compositor/include/motion_styles.hpp` (plus `Spring1D` from
//! `types.hpp`), shared by the compositor (its springs read it every frame)
//! and the shell (which samples the same springs for its own widgets).
//!
//! A curve is a spring: omega (rad/s; the stiffness is omega^2) and a damping
//! ratio zeta (1 = critically damped, the fastest approach with no overshoot;
//! below 1 it overshoots and settles back). The widget curves of the Brisk
//! style are Material 3 cubic beziers instead (omega 0).
//!
//! Overshoot is not safe everywhere — `can_overshoot()` is the rule, enforced
//! by `spec()` whatever the table says: anything faded, the popout hero box,
//! exits and state layers never bounce.

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, Default)]
#[serde(rename_all = "lowercase")]
pub enum Style {
    #[default]
    Glide,
    Brisk,
    Bouncy,
}

impl Style {
    pub const ALL: [Style; 3] = [Style::Glide, Style::Brisk, Style::Bouncy];

    pub fn name(self) -> &'static str {
        match self {
            Style::Glide => "glide",
            Style::Brisk => "brisk",
            Style::Bouncy => "bouncy",
        }
    }

    pub fn from_name(s: &str) -> Option<Style> {
        Style::ALL.into_iter().find(|st| st.name().eq_ignore_ascii_case(s))
    }

    pub fn next(self) -> Style {
        match self {
            Style::Glide => Style::Brisk,
            Style::Brisk => Style::Bouncy,
            Style::Bouncy => Style::Glide,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Curve {
    // Drawn by the compositor.
    /// maximize, unmaximize, fullscreen
    WindowMorph,
    /// a tile resizing/moving as the layout reflows
    WindowResize,
    /// a window appearing (and closing, firm)
    WindowOpen,
    /// minimize into the dock, restore out of it
    Minimize,
    /// the workspace camera stepping
    Workspace,
    /// the overview zooming out (in, firm)
    Overview,
    /// a popout's box growing out of its button and back; never overshoots
    Hero,
    /// the compositor's crossfades and fades; never overshoots
    WindowFade,
    // Drawn by the shell.
    Quick,
    Fade,
    Standard,
    Emphasized,
    Enter,
    Exit,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Spec {
    /// spring rate (rad/s); 0 = the bezier below
    pub omega: f32,
    /// damping ratio
    pub zeta: f32,
    pub bezier: [f32; 4],
    pub duration_ms: u32,
}

impl Spec {
    pub fn is_spring(&self) -> bool {
        self.omega > 0.0
    }
    pub fn stiffness(&self) -> f32 {
        self.omega * self.omega
    }
}

pub const fn can_overshoot(c: Curve) -> bool {
    !matches!(c, Curve::Hero | Curve::WindowFade | Curve::Quick | Curve::Fade | Curve::Exit)
}

const fn spring(omega: f32, zeta: f32) -> Spec {
    Spec { omega, zeta, bezier: [0.0; 4], duration_ms: 0 }
}
const fn crit(omega: f32) -> Spec {
    spring(omega, 1.0)
}
const fn m3(b: [f32; 4], ms: u32) -> Spec {
    Spec { omega: 0.0, zeta: 1.0, bezier: b, duration_ms: ms }
}

/// sqrt(200): the spring every compositor motion used before styles.
const GLIDE_OMEGA: f32 = 14.142136;
const M3_STANDARD: [f32; 4] = [0.2, 0.0, 0.0, 1.0];
const M3_EMPHASIZED_DECEL: [f32; 4] = [0.05, 0.7, 0.1, 1.0];
const M3_EMPHASIZED_ACCEL: [f32; 4] = [0.3, 0.0, 0.8, 0.15];

fn table(style: Style, c: Curve) -> Spec {
    use Curve::*;
    match style {
        // Glide: one material, critically damped throughout.
        Style::Glide => match c {
            WindowMorph | WindowResize | WindowOpen | Minimize | Workspace | Overview | Hero
            | WindowFade => crit(GLIDE_OMEGA),
            Quick => crit(53.0),
            Fade => crit(33.0),
            Standard => crit(25.0),
            Emphasized => crit(16.7),
            Enter => crit(19.0),
            Exit => crit(33.0),
        },
        // Brisk: Material 3 — stiffer springs for windows, M3 beziers for widgets.
        Style::Brisk => match c {
            WindowMorph => crit(20.5),
            WindowResize => crit(21.0),
            WindowOpen => crit(22.0),
            Minimize => crit(19.0),
            Workspace => crit(22.0),
            Overview => crit(20.0),
            Hero => crit(17.3),
            WindowFade => crit(20.0),
            Quick => m3(M3_STANDARD, 100),
            Fade => m3(M3_STANDARD, 150),
            Standard => m3(M3_STANDARD, 250),
            Emphasized => m3(M3_EMPHASIZED_DECEL, 400),
            Enter => m3(M3_EMPHASIZED_DECEL, 350),
            Exit => m3(M3_EMPHASIZED_ACCEL, 200),
        },
        // Bouncy: under-damped where a bounce is safe.
        Style::Bouncy => match c {
            WindowMorph => spring(15.0, 0.72),
            WindowResize => spring(16.0, 0.80),
            WindowOpen => spring(18.0, 0.60),
            Minimize => spring(14.0, 0.75),
            Workspace => spring(15.0, 0.75),
            Overview => spring(15.0, 0.72),
            Hero => crit(GLIDE_OMEGA),
            WindowFade => crit(16.0),
            Quick => crit(53.0),
            Fade => crit(33.0),
            Standard => spring(22.0, 0.70),
            Emphasized => spring(16.0, 0.65),
            Enter => spring(18.0, 0.58),
            Exit => crit(33.0),
        },
    }
}

/// The curve as the given style defines it, with `can_overshoot()` enforced.
pub fn spec(c: Curve, s: Style) -> Spec {
    let mut out = table(s, c);
    if !can_overshoot(c) {
        out.zeta = out.zeta.max(1.0);
    }
    out
}

/// The same curve without its overshoot: same pace, critically damped.
pub fn firm(c: Curve, s: Style) -> Spec {
    let mut out = spec(c, s);
    out.zeta = out.zeta.max(1.0);
    out
}

/// A damped spring integrated in fixed substeps (port of `Spring1D`).
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Spring {
    pub value: f32,
    pub velocity: f32,
    pub target: f32,
}

impl Spring {
    pub const STANDARD_STIFFNESS: f32 = 200.0;
    const MAX_STEP: f32 = 1.0 / 240.0;

    pub fn new(v: f32) -> Self {
        Spring { value: v, velocity: 0.0, target: v }
    }

    /// Jumps straight to a value with zero velocity.
    pub fn reset(&mut self, v: f32) {
        *self = Spring::new(v);
    }

    pub fn is_settled(&self, epsilon: f32) -> bool {
        (self.target - self.value).abs() < epsilon && self.velocity.abs() < epsilon * 2.0
    }

    pub fn update_raw(&mut self, dt: f32, stiffness: f32, epsilon: f32, damping_ratio: f32) {
        let damping = 2.0 * stiffness.sqrt() * damping_ratio;
        let steps = ((dt / Self::MAX_STEP).ceil() as i32).max(1);
        let h = dt / steps as f32;
        for _ in 0..steps {
            let force = stiffness * (self.target - self.value) - damping * self.velocity;
            self.velocity += force * h;
            self.value += self.velocity * h;
        }
        if self.is_settled(epsilon) {
            self.value = self.target;
            self.velocity = 0.0;
        }
    }

    /// One of the style's curves. A bezier curve has no stiffness, so it falls
    /// back to Glide's spring (as the compositor does).
    pub fn update(&mut self, dt: f32, curve: Spec, epsilon: f32) {
        let k = if curve.is_spring() { curve.stiffness() } else { Self::STANDARD_STIFFNESS };
        self.update_raw(dt, k, epsilon, curve.zeta);
    }
}

/// Four springs moving a rectangle (x, y, w, h) together.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct RectSpring {
    pub x: Spring,
    pub y: Spring,
    pub w: Spring,
    pub h: Spring,
}

impl RectSpring {
    pub fn new(r: [f32; 4]) -> Self {
        RectSpring { x: Spring::new(r[0]), y: Spring::new(r[1]), w: Spring::new(r[2]), h: Spring::new(r[3]) }
    }
    pub fn set_target(&mut self, r: [f32; 4]) {
        self.x.target = r[0];
        self.y.target = r[1];
        self.w.target = r[2];
        self.h.target = r[3];
    }
    pub fn reset(&mut self, r: [f32; 4]) {
        *self = RectSpring::new(r);
    }
    pub fn value(&self) -> [f32; 4] {
        [self.x.value, self.y.value, self.w.value, self.h.value]
    }
    pub fn target(&self) -> [f32; 4] {
        [self.x.target, self.y.target, self.w.target, self.h.target]
    }
    pub fn update(&mut self, dt: f32, curve: Spec) {
        for s in [&mut self.x, &mut self.y, &mut self.w, &mut self.h] {
            s.update(dt, curve, Self::SETTLE_PX);
        }
    }
    pub fn is_settled(&self) -> bool {
        [self.x, self.y, self.w, self.h].iter().all(|s| s.is_settled(Self::SETTLE_PX))
    }
    /// Close enough to land (and snap there). A quarter pixel was a visible
    /// jump on a contrasty antialiased edge (a window's glass inside its
    /// frame's light slab); a twentieth isn't.
    const SETTLE_PX: f32 = 0.05;
}

/// Evaluates a CSS-style cubic bezier easing at `t` in [0, 1].
pub fn cubic_bezier(b: [f32; 4], t: f32) -> f32 {
    let t = t.clamp(0.0, 1.0);
    let [x1, y1, x2, y2] = b;
    let bez = |a: f32, c: f32, u: f32| {
        let iu = 1.0 - u;
        3.0 * iu * iu * u * a + 3.0 * iu * u * u * c + u * u * u
    };
    // Solve x(u) = t by bisection; robust and cheap enough for UI use.
    let (mut lo, mut hi) = (0.0f32, 1.0f32);
    for _ in 0..24 {
        let mid = 0.5 * (lo + hi);
        if bez(x1, x2, mid) < t {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    bez(y1, y2, 0.5 * (lo + hi))
}

/// A widget animation following a style's curve: springs integrate, beziers
/// play over their duration. Used by the shell for every animated property.
#[derive(Debug, Clone, Copy)]
pub struct Tween {
    spring: Spring,
    from: f32,
    elapsed: f32,
    curve: Curve,
}

impl Tween {
    pub fn new(v: f32, curve: Curve) -> Self {
        Tween { spring: Spring::new(v), from: v, elapsed: 0.0, curve }
    }
    pub fn value(&self) -> f32 {
        self.spring.value
    }
    pub fn target(&self) -> f32 {
        self.spring.target
    }
    pub fn set(&mut self, target: f32) {
        if (target - self.spring.target).abs() > f32::EPSILON {
            self.from = self.spring.value;
            self.elapsed = 0.0;
            self.spring.target = target;
        }
    }
    pub fn set_curve(&mut self, curve: Curve) {
        self.curve = curve;
    }
    pub fn snap(&mut self, v: f32) {
        self.spring.reset(v);
        self.from = v;
    }
    pub fn is_animating(&self) -> bool {
        !self.spring.is_settled(0.001)
    }
    pub fn tick(&mut self, dt: f32, style: Style) {
        let s = spec(self.curve, style);
        if s.is_spring() {
            self.spring.update(dt, s, 0.001);
        } else {
            self.elapsed += dt;
            let d = (s.duration_ms as f32 / 1000.0).max(0.001);
            let p = cubic_bezier(s.bezier, self.elapsed / d);
            if self.elapsed >= d {
                self.spring.reset(self.spring.target);
            } else {
                self.spring.value = self.from + (self.spring.target - self.from) * p;
                self.spring.velocity = 1.0; // not settled until the duration ends
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn critically_damped_spring_never_overshoots() {
        let mut s = Spring::new(0.0);
        s.target = 1.0;
        let curve = spec(Curve::WindowOpen, Style::Glide);
        let mut max: f32 = 0.0;
        for _ in 0..240 {
            s.update(1.0 / 60.0, curve, 0.001);
            max = max.max(s.value);
        }
        assert!(max <= 1.0 + 1e-4, "overshoot {max}");
        assert!((s.value - 1.0).abs() < 1e-3);
    }

    #[test]
    fn bouncy_window_open_overshoots_but_hero_does_not() {
        let open = spec(Curve::WindowOpen, Style::Bouncy);
        assert!(open.zeta < 1.0);
        let hero = spec(Curve::Hero, Style::Bouncy);
        assert!(hero.zeta >= 1.0);
        let exit = spec(Curve::Exit, Style::Bouncy);
        assert!(exit.zeta >= 1.0);
        let mut s = Spring::new(0.85);
        s.target = 1.0;
        let mut max: f32 = 0.0;
        for _ in 0..240 {
            s.update(1.0 / 60.0, open, 0.002);
            max = max.max(s.value);
        }
        assert!(max > 1.001, "expected overshoot, max {max}");
    }

    #[test]
    fn long_frames_stay_stable() {
        let mut s = Spring::new(0.0);
        s.target = 1000.0;
        s.update(0.1, spec(Curve::Workspace, Style::Glide), 0.5);
        assert!(s.value < 1000.0 && s.value > 0.0);
    }

    #[test]
    fn bezier_endpoints() {
        assert!((cubic_bezier(M3_STANDARD, 0.0)).abs() < 1e-4);
        assert!((cubic_bezier(M3_STANDARD, 1.0) - 1.0).abs() < 1e-4);
        let mut t = Tween::new(0.0, Curve::Standard);
        t.set(1.0);
        for _ in 0..60 {
            t.tick(1.0 / 60.0, Style::Brisk);
        }
        assert_eq!(t.value(), 1.0);
        assert!(!t.is_animating());
    }
}
