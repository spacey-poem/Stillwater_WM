//! When a monitor shows its pictures (docs/frames-plan.md, stage 1). The only place that turns a mode's refresh rate into times.
//!
//! In C terms: each Output carries a small struct (its user data): when its last picture came, and whether it can wait for a
//! picture (variable refresh). A monitor with a fixed rate shows pictures on a grid counted from the last one; one that waits shows a
//! picture when it is ready, but never sooner than its shortest interval after the last.

use std::sync::Mutex;
use std::time::{Duration, Instant};

use smithay::output::Output;
use smithay::wayland::presentation::Refresh;

/// Closer than this to the next picture, a frame made now won't make it.
const TOO_LATE: Duration = Duration::from_micros(500);
/// A last picture longer ago than this says nothing about the next.
const STALE: Duration = Duration::from_secs(2);

#[derive(Clone, Copy, Debug, Default)]
struct Pace {
    /// When the last picture came.
    last: Option<Instant>,
    /// The same, one that tore too.
    seen: Option<Instant>,
    /// It waits for a picture (variable refresh is on).
    waits: bool,
    /// The time `next` gave last, while waiting: motions are stepped to it, and once only.
    aimed: Option<Instant>,
}

impl Pace {
    fn next(&mut self, shortest: Duration, now: Instant) -> Instant {
        if !self.waits {
            return now + on_grid(self.last, shortest, now);
        }
        if let Some(aimed) = self.aimed.filter(|a| *a > now && *a <= now + shortest * 2) {
            return aimed;
        }
        // Not sooner than the monitor can, nor than one interval after the last time given (a frame
        // that drew nothing has no picture to count from).
        let at = [self.last, self.aimed].into_iter().flatten().map(|t| t + shortest).max().map_or(now, |t| t.clamp(now, now + shortest));
        self.aimed = Some(at);
        at
    }
}

/// How long until the next point of the grid (a whole interval when there was no picture yet, or
/// it's too old to trust the phase).
fn on_grid(last: Option<Instant>, interval: Duration, now: Instant) -> Duration {
    let Some(last) = last.filter(|_| !interval.is_zero()) else { return interval };
    // The kernel's time of a picture may lie a little ahead.
    if let Some(ahead) = last.checked_duration_since(now).filter(|d| !d.is_zero()) {
        return if ahead < interval { ahead + interval } else { interval };
    }
    let since = now.duration_since(last);
    if since > STALE {
        return interval;
    }
    let left = interval - Duration::from_nanos((since.as_nanos() % interval.as_nanos()) as u64);
    if left < TOO_LATE { left + interval } else { left }
}

fn with<R>(output: &Output, f: impl FnOnce(&mut Pace) -> R) -> R {
    output.user_data().insert_if_missing_threadsafe(|| Mutex::new(Pace::default()));
    f(&mut output.user_data().get::<Mutex<Pace>>().unwrap().lock().unwrap())
}

/// The shortest time between two of its pictures: its mode's rate.
pub fn shortest(output: &Output) -> Duration {
    let mhz = output.current_mode().map_or(60_000, |m| m.refresh).max(1);
    Duration::from_nanos(1_000_000_000_000 / mhz as u64)
}

/// A picture came at `at`; how long after the one before it (None: the first in a while).
pub fn shown(output: &Output, at: Instant) -> Option<Duration> {
    with(output, |p| {
        p.last = Some(at);
        p.seen.replace(at)
    })
    .and_then(|before| at.checked_duration_since(before))
    .filter(|d| *d < STALE)
}

/// The same for one that didn't wait for the monitor (tearing): it says nothing about when the next whole one can be shown.
pub fn torn(output: &Output, at: Instant) -> Option<Duration> {
    with(output, |p| p.seen.replace(at)).and_then(|before| at.checked_duration_since(before)).filter(|d| *d < STALE)
}

/// The soonest another picture can be shown.
pub fn soonest(output: &Output) -> Option<Instant> {
    let shortest = shortest(output);
    with(output, |p| p.last).map(|t| t + shortest)
}

/// When a frame made now will be seen.
pub fn next(output: &Output, now: Instant) -> Instant {
    with(output, |p| p.next(shortest(output), now))
}

/// How long a program waits that asked for a frame and changed nothing.
pub fn idle(output: &Output, now: Instant) -> Duration {
    let shortest = shortest(output);
    with(output, |p| if p.waits { shortest } else { on_grid(p.last, shortest, now) })
}

/// What programs are told of its rate.
pub fn refresh(output: &Output) -> Refresh {
    let shortest = shortest(output);
    if with(output, |p| p.waits) { Refresh::variable(shortest) } else { Refresh::fixed(shortest) }
}

/// Variable refresh goes on or off (vrr.rs).
pub fn set_waits(output: &Output, on: bool) {
    with(output, |p| (p.waits, p.aimed) = (on, None));
}

/// The kernel's time of a picture (CLOCK_MONOTONIC, `clock_now` read together with `now`) as an
/// Instant; `now` when a driver gives none that makes sense.
pub fn from_kernel(at: Duration, clock_now: Duration, now: Instant) -> Instant {
    let near = |d: Duration| d < Duration::from_secs(1);
    match clock_now.checked_sub(at) {
        Some(ago) if near(ago) => now.checked_sub(ago).unwrap_or(now),
        None if near(at - clock_now) => now + (at - clock_now),
        _ => now,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const MS: Duration = Duration::from_millis(1);

    #[test]
    fn a_fixed_rate_keeps_its_phase() {
        let iv = Duration::from_micros(16_667);
        let t0 = Instant::now();
        assert_eq!(on_grid(None, iv, t0), iv);
        // 5 ms after a picture: the rest of the interval.
        assert_eq!(on_grid(Some(t0), iv, t0 + 5 * MS), iv - 5 * MS);
        // Two and a bit intervals later: still on the grid.
        assert_eq!(on_grid(Some(t0), iv, t0 + iv * 2 + 3 * MS), iv - 3 * MS);
        // Right on the boundary: the next one.
        assert_eq!(on_grid(Some(t0), iv, t0 + iv - Duration::from_micros(100)), Duration::from_micros(100) + iv);
        // Stale: a whole interval.
        assert_eq!(on_grid(Some(t0), iv, t0 + Duration::from_secs(5)), iv);
        // A picture's time a little ahead of now: one interval after it.
        assert_eq!(on_grid(Some(t0 + MS), iv, t0), iv + MS);
        assert_eq!(on_grid(Some(t0 + Duration::from_secs(1)), iv, t0), iv);
    }

    #[test]
    fn the_kernels_time() {
        let now = Instant::now();
        let clock = Duration::from_secs(1000);
        assert_eq!(from_kernel(clock - 2 * MS, clock, now), now - 2 * MS);
        assert_eq!(from_kernel(clock + MS, clock, now), now + MS);
        assert_eq!(from_kernel(Duration::ZERO, clock, now), now);
        assert_eq!(from_kernel(clock * 2, clock, now), now);
    }

    #[test]
    fn one_that_waits() {
        let iv = 7 * MS;
        let t0 = Instant::now();
        let mut p = Pace { last: Some(t0), waits: true, ..Default::default() };
        // Right after a picture: as soon as the monitor can.
        assert_eq!(p.next(iv, t0 + MS), t0 + iv);
        // Woken again before that: the same time, so nothing is stepped twice.
        assert_eq!(p.next(iv, t0 + 3 * MS), t0 + iv);
        // The frame came late, and its picture with it: counted from there, not on a grid.
        p.last = Some(t0 + 19 * MS);
        assert_eq!(p.next(iv, t0 + 20 * MS), t0 + 26 * MS);
        // At rest for a while: at once.
        assert_eq!(p.next(iv, t0 + 500 * MS), t0 + 500 * MS);
        // It drew nothing (no picture): one interval later, however often the loop wakes.
        assert_eq!(p.next(iv, t0 + 501 * MS), t0 + 507 * MS);
        assert_eq!(p.next(iv, t0 + 502 * MS), t0 + 507 * MS);
    }

    /// Frames of uneven length on a simulated monitor. A motion is stepped to the time `next` gives: how
    /// far that is from the time its picture is seen, at worst, for frames made in time and for the
    /// one after a late one.
    fn worst(waits: bool, iv: Duration, costs_us: &[u64]) -> Duration {
        let mut p = Pace { last: Some(Instant::now()), waits, ..Default::default() };
        let mut now = p.last.unwrap();
        let (mut before, mut off) = (now, Duration::ZERO);
        for us in costs_us.iter().cycle().take(600) {
            let at = p.next(iv, now);
            assert!(at > before, "every frame moves on");
            before = at;
            // Seen when it is ready, but not before `last + iv`; a fixed rate: at a point of its grid.
            let ready = now + Duration::from_micros(*us);
            let mut seen = p.last.unwrap() + iv;
            if waits {
                seen = seen.max(ready);
            } else {
                while seen < ready { seen += iv }
            }
            if Duration::from_micros(*us) < iv {
                off = off.max(seen.max(at) - seen.min(at));
            }
            p.last = Some(seen);
            now = seen;
        }
        off
    }

    #[test]
    fn motions_keep_time() {
        for hz in [48, 60, 75, 144, 165] {
            let iv = Duration::from_nanos(1_000_000_000 / hz);
            let us = iv.as_micros() as u64;
            for waits in [false, true] {
                assert_eq!(worst(waits, iv, &[us / 3]), Duration::ZERO, "{hz} {waits}");
                // Now and then a frame takes two or three intervals.
                assert_eq!(worst(waits, iv, &[900, 900, 3 * us, 1_000, 2 * us + 700, us / 2]), Duration::ZERO, "uneven {hz} {waits}");
            }
        }
    }
}
