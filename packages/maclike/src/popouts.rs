//! The popouts the host opens in the built-in ones' place (docs/plugins.md "Bars that draw their popouts").

use std::cell::{Cell, RefCell};
use std::rc::Rc;

use stillwater_egui::egui::{self, vec2, Pos2, Rect};

use crate::apps::{Launcher, Menu};
use crate::exports::stillwater::plugin::bar_widget;
use crate::kit::Pen;
use crate::panels::{self, Media, Month, Notes};
use crate::stillwater::plugin::bar_layout;
use crate::stillwater::plugin::draw::Canvas;
use crate::stillwater::plugin::host;
use crate::stillwater::plugin::input_types::{ControlValue, KeyEvent, Modifiers, PointerEvent};
use crate::stillwater::plugin::surface::Surface;
use crate::{sys, EguiSurface};

thread_local! {
    static SHOWN: RefCell<String> = const { RefCell::new(String::new()) };
    static FRAMES: Cell<(u32, u64, u64)> = const { Cell::new((0, 0, 0)) };
}

/// The `popout` command, for the tests.
pub fn report() -> String {
    let (n, sum, max) = FRAMES.with(|f| f.replace((0, 0, 0)));
    format!("{}\n{}\nframes={n} mean={:.2}ms max={max}ms", SHOWN.with(|s| s.borrow().clone()), sys::report(), sum as f64 / f64::from(n.max(1)))
}

enum View {
    Control(String),
    Calendar(Month),
    Media(Media),
    Notes(Notes),
    Launcher(Launcher),
    Menu(Menu),
    AppMenu(Menu),
}

pub struct Popout {
    egui: Rc<EguiSurface>,
    view: RefCell<View>,
    /// The height the manifest gives it, which is the most it may have: that of its first paint.
    most: Cell<egui::Vec2>,
}

impl bar_widget::GuestPopout for Popout {
    fn new(widget_id: String, host: Surface) -> Self {
        let mut parts = widget_id.split(':').skip(1);
        let kind = parts.next().unwrap_or("").to_owned();
        let view = match kind.as_str() {
            "calendar" => View::Calendar(Month::default()),
            "media" => View::Media(Media::default()),
            "launcher" => View::Launcher(Launcher::default()),
            "notifications" => View::Notes(Notes::default()),
            "menu" => View::Menu(Menu::default()),
            "app-menu" => View::AppMenu(Menu::of_app()),
            _ => View::Control(parts.next().filter(|t| panels::PAGES.contains(t)).unwrap_or("overview").to_owned()),
        };
        let egui = Rc::new(EguiSurface::new(&kind, host));
        sys::opened(&egui);
        Popout { egui, view: RefCell::new(view), most: Cell::new(egui::Vec2::ZERO) }
    }
    fn frame(&self, _now_ms: u64) {}
    fn paint(&self, c: &Canvas) {
        let t0 = host::now_ms();
        let pen = Pen::now();
        let mut view = self.view.borrow_mut();
        let pad = if matches!(*view, View::Menu(_) | View::AppMenu(_)) { vec2(6.0, 0.0) } else { vec2(12.0, 12.0) };
        let mut high = 0.0;
        self.egui.paint(c, |ui| {
            // egui may lay a frame out twice: only the last one's spots stand.
            sys::forget_spots();
            // Laid out in the most there can be, and then made as high as it came to.
            let now = ui.ctx().content_rect();
            self.most.set(self.most.get().max(now.size()));
            let fits = !matches!(*view, View::Menu(_) | View::Launcher(_));
            let all = Rect::from_min_size(Pos2::ZERO, if fits { self.most.get() } else { now.size() });
            let mut ui = ui.new_child(egui::UiBuilder::new().max_rect(all.shrink2(pad)).id_salt("popout"));
            ui.set_clip_rect(now);
            ui.spacing_mut().item_spacing = vec2(0.0, 2.0);
            match &mut *view {
                View::Control(page) => panels::control(&mut ui, &pen, page),
                View::Calendar(m) => m.show(&mut ui, &pen),
                View::Media(m) => m.show(&mut ui, &pen),
                View::Notes(n) => n.show(&mut ui, &pen),
                View::Launcher(l) => l.show(&mut ui, &pen),
                View::Menu(m) | View::AppMenu(m) => m.show(&mut ui, &pen),
            }
            high = ui.min_rect().height() + 2.0 * pad.y;
            if pen.more.get() {
                ui.ctx().request_repaint();
            }
        });
        match &*view {
            View::Menu(_) | View::Launcher(_) => {}
            View::AppMenu(m) => _ = bar_layout::fit_popout(self.egui.surface(), m.size().x + 2.0 * pad.x, m.size().y),
            _ => _ = bar_layout::fit_popout(self.egui.surface(), 0.0, high),
        }
        SHOWN.with(|s| {
            *s.borrow_mut() = match &*view {
                View::Control(page) => format!("control {page} high {high:.0}"),
                View::Calendar(m) => m.state(),
                View::Media(_) => format!("media players {} cover {}", sys::part("players").len(), panels::covered()),
                View::Notes(_) => Notes::state(),
                View::Launcher(l) => l.state(),
                View::Menu(m) | View::AppMenu(m) => m.state(),
            }
        });
        let ms = host::now_ms() - t0;
        FRAMES.with(|f| f.set((f.get().0 + 1, f.get().1 + ms, f.get().2.max(ms))));
    }
    fn pointer(&self, e: PointerEvent) -> bool {
        if let View::Menu(m) | View::AppMenu(m) = &mut *self.view.borrow_mut() {
            m.moved();
        }
        self.egui.pointer(&e)
    }
    fn key(&self, e: KeyEvent) -> bool {
        const ESCAPE: u32 = 0xff1b;
        let own = match &mut *self.view.borrow_mut() {
            View::Launcher(l) => l.key(e.sym, e.mods.contains(Modifiers::CTRL)),
            View::Menu(m) | View::AppMenu(m) => m.key(e.sym),
            _ if e.sym == ESCAPE => Some(false), // the host closes it
            _ => None,
        };
        if let Some(took) = own {
            self.egui.invalidate();
            return took;
        }
        self.egui.key(&e, false);
        true
    }
    fn control(&self, _id: String, _v: ControlValue) {}
}

impl Drop for Popout {
    fn drop(&mut self) {
        SHOWN.with(|s| *s.borrow_mut() = "closed".into());
        panels::forget();
    }
}
