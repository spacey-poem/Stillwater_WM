//! A monitor that is turned: its last picture turns to stand upright again and fades into the new one behind it, as on a
//! phone. In C terms: when the rotation changes, a copy of the screen is taken; until the motion is over every frame of
//! that monitor is one box with two textures on it, the copy and the new scene (drawn small steps behind the scenes, its
//! tiles put in place at once), and only that box moves.
//!
//! The box starts as what the panel shows already (the old picture, turned as the panel is) and ends as the whole screen.

use std::time::{Duration, Instant};

use smithay::backend::renderer::gles::{GlesRenderer, GlesTexture, Uniform};
use smithay::output::Output;
use smithay::utils::{Physical, Point, Rectangle, Size, Transform};

use super::elements::FxTexture;
use super::{blur, compose_apart, Fx, FrameInput, OutputElement};
use crate::state::State;

/// Still, while the windows draw at their new sizes: this long at least, and at most.
const HOLD: (Duration, Duration) = (Duration::from_millis(90), Duration::from_millis(400));
const TURN: Duration = Duration::from_millis(380);

pub struct Turn {
    output: String,
    old: GlesTexture,
    now: Option<GlesTexture>,
    /// The old picture's size, px, and how it lies on the new screen (radians, y down).
    size: (f32, f32),
    angle: f32,
    begun: Instant,
    moving: Option<Instant>,
    /// 0 to 1.
    at: f32,
    serial: u64,
    els: [FxTexture; 2],
}

/// How what stood upright under `from` lies under `to` (radians, clockwise on the screen). None: as before, or mirrored.
fn angle_between(from: Transform, to: Transform) -> Option<f32> {
    let one: Size<f64, Physical> = (1.0, 1.0).into();
    let map = |x: f64, y: f64| -> Point<f64, Physical> { to.transform_point_in(from.invert().transform_point_in(Point::from((x, y)), &one), &one) };
    let (o, x, y) = (map(0.0, 0.0), map(1.0, 0.0), map(0.0, 1.0));
    let (ax, ay) = ((x.x - o.x, x.y - o.y), (y.x - o.x, y.y - o.y));
    let upright = ax.0 * ay.1 - ax.1 * ay.0 > 0.0;
    let a = ax.1.atan2(ax.0) as f32;
    (upright && a.abs() > 0.01).then_some(a)
}

fn ease(t: f32) -> f32 {
    let u = 1.0 - t.clamp(0.0, 1.0);
    if t < 0.5 { 4.0 * t.max(0.0).powi(3) } else { 1.0 - 4.0 * u.powi(3) }
}

impl Fx {
    pub fn turning(&self) -> bool {
        self.turn.is_some()
    }

    /// The frame of a monitor that turns, in place of `els` (front first). The pointer isn't in it: it has no place in between.
    pub(super) fn turned(&mut self, renderer: &mut GlesRenderer, output: &Output, out: Size<i32, Physical>, els: Vec<OutputElement>) -> Vec<OutputElement> {
        let Some(mut t) = self.turn.take_if(|t| t.output == output.name()) else { return els };
        let Some(program) = self.shaders.as_ref().map(|s| s.turned.clone()) else { return els };
        let want = Size::from((out.w.max(1), out.h.max(1)));
        if t.now.as_ref().is_none_or(|n| smithay::backend::renderer::Texture::size(n) != want) {
            t.now = blur::new_texture(renderer, want);
        }
        let back: Vec<&OutputElement> = els.iter().rev().collect();
        let scale = output.current_scale().fractional_scale();
        let drawn = t.now.as_mut().and_then(|n| blur::capture(renderer, n, Rectangle::from_size(out), 1.0, &back, scale, None));
        let (Some(()), Some(now)) = (drawn, t.now.clone()) else { return els };
        t.serial += 1;
        let e = ease(t.at);
        let (w, h) = (t.size.0 + (out.w as f32 - t.size.0) * e, t.size.1 + (out.h as f32 - t.size.1) * e);
        let a = t.angle * (1.0 - e);
        // The old picture goes over the middle of the way, while everything moves the fastest.
        let fade = 1.0 - ((e - 0.15) / 0.6).clamp(0.0, 1.0);
        let old = t.old.clone();
        let full = Rectangle::from_size(out);
        for (i, (tex, alpha)) in [(&old, fade), (&now, 1.0)].into_iter().enumerate() {
            let src = Rectangle::from_size(smithay::backend::renderer::Texture::size(tex).to_f64());
            let uniforms = [
                Uniform::new("screen", (out.w as f32, out.h as f32)),
                Uniform::new("box", (w, h)),
                Uniform::new("turn", (a.cos(), a.sin())),
            ];
            t.els[i].update(tex, if i == 0 { 1 } else { t.serial }, src, full, alpha, Some(&program), &uniforms, false);
        }
        if let Some(c) = self.covers.get_mut(&t.output) {
            // Not the game's own buffer to the monitor meanwhile.
            (c.over, c.backed) = (1, false);
        }
        let frame = t.els.iter().filter(|e| smithay::backend::renderer::element::Element::alpha(*e) > 0.003).cloned().map(OutputElement::from).collect();
        self.turn = Some(t);
        frame
    }
}

impl State {
    /// Before an output's rotation changes: its picture, to turn from.
    pub fn turn_begin(&mut self, out: &Output, to: Transform) {
        let Some(angle) = angle_between(out.current_transform(), to) else { return };
        if self.fx.turn.as_ref().is_some_and(|t| t.output != out.name()) || !self.wm.effects.animations || self.output_power.is_off(out) {
            return;
        }
        let Some(size) = out.current_mode().map(|m| out.current_transform().transform_size(m.size)) else { return };
        let (geo, primary) = (self.output_geometry(out), self.primary_output() == Some(out));
        let State { backend, fx, wm, cursors, plugin, .. } = self;
        let Some(renderer) = backend.renderer() else { return };
        let input = FrameInput {
            output: out,
            output_geo: geo,
            primary,
            pointer: (0.0, 0.0).into(),
            cursor: &smithay::input::pointer::CursorImageStatus::Hidden,
            dnd: None,
            compose_fn: plugin.compose_fn(),
            cursor_only: false,
        };
        let mut apart = Fx::new(&crate::config::Config::default());
        let els = compose_apart(renderer, fx, &mut apart, wm, cursors, input);
        let Some(mut old) = blur::new_texture(renderer, (size.w.max(1), size.h.max(1)).into()) else { return };
        let back: Vec<&OutputElement> = els.iter().rev().collect();
        if blur::capture(renderer, &mut old, Rectangle::from_size(size), 1.0, &back, out.current_scale().fractional_scale(), None).is_none() {
            return;
        }
        self.fx.turn = Some(Turn {
            output: out.name(),
            old,
            now: None,
            size: (size.w as f32, size.h as f32),
            angle,
            begun: Instant::now(),
            moving: None,
            at: 0.0,
            serial: 1,
            els: Default::default(),
        });
        self.needs_redraw = true;
    }

    /// A step of it; true while it goes on. What is behind it is put in its place at once.
    pub fn turn_tick(&mut self, now: Instant) -> bool {
        let Some(t) = &self.fx.turn else { return false };
        let (begun, moving) = (t.begun, t.moving);
        for _ in 0..40 {
            if !self.wm.tick(0.05) {
                break;
            }
        }
        let waited = now.saturating_duration_since(begun);
        let go = moving.is_some() || waited >= HOLD.1 || waited >= HOLD.0 && self.windows_fit();
        let gone = !self.outputs.iter().any(|o| Some(o.name()) == self.fx.turn.as_ref().map(|t| t.output.clone()));
        let Some(t) = &mut self.fx.turn else { return false };
        if go {
            let since = *t.moving.get_or_insert(now);
            t.at = now.saturating_duration_since(since).as_secs_f32() / TURN.as_secs_f32();
        }
        if t.at >= 1.0 || gone {
            self.fx.turn = None;
        }
        self.needs_redraw = true;
        self.fx.turn.is_some()
    }

    /// Every window in view has drawn at the size it was given.
    fn windows_fit(&self) -> bool {
        self.wm.lock_hides_desktop()
            || self.wm.wins.iter().filter(|w| w.mapped && !w.minimized && (w.output != 0 || w.ws == self.wm.active_ws)).all(|w| {
                let (has, want) = (w.window.geometry().size, w.target.size);
                (has.w - want.w).abs() <= 2 && (has.h - want.h).abs() <= 2
            })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::f32::consts::{FRAC_PI_2, PI};

    #[test]
    fn it_turns_the_short_way() {
        let near = |a: Option<f32>, b: f32| (a.unwrap() - b).abs() < 1e-4;
        let there = angle_between(Transform::Normal, Transform::_90).unwrap();
        assert!((there.abs() - FRAC_PI_2).abs() < 1e-4);
        assert!(near(angle_between(Transform::_90, Transform::Normal), -there));
        assert!(near(angle_between(Transform::Normal, Transform::_270), -there));
        assert!((angle_between(Transform::Normal, Transform::_180).unwrap().abs() - PI).abs() < 1e-4);
        assert!(near(angle_between(Transform::_270, Transform::Normal), there));
        assert_eq!(angle_between(Transform::_90, Transform::_90), None);
        assert_eq!(angle_between(Transform::Normal, Transform::Flipped), None);
    }

    #[test]
    fn it_starts_and_ends_at_rest() {
        assert_eq!((ease(0.0), ease(0.5), ease(1.0)), (0.0, 0.5, 1.0));
    }
}
