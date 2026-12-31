//! A theme as a picture, by hand: for who writes one, for Settings, for the tests. Not confined: it reads the files it is told.

use std::fs::{read_to_string, File};
use std::process::Command;

use crate::look::Look;
use crate::paint::Canvas;
use crate::screen::{self, Kept, Page, State, Ui};
use crate::serve::{part, person};
use crate::text::{FontUse, Text};

/// Fonts as the lock would name them, by fontconfig's own program.
fn fonts(t: &Text, family: &str) {
    let ask = |args: &[&str]| Command::new("fc-match").args(args).output().map(|o| String::from_utf8_lossy(&o.stdout).into_owned()).unwrap_or_default();
    let mut paths: Vec<String> = Vec::new();
    let mut uses = Vec::new();
    let mut add = |line: &str, weight: u32| {
        let Some((index, path)) = line.split_once(' ') else { return };
        let id = paths.iter().position(|p| p == path).unwrap_or_else(|| {
            if let Ok(f) = File::open(path) {
                t.file(paths.len() as u32, f);
            }
            paths.push(path.into());
            paths.len() - 1
        });
        uses.push(FontUse { id: id as u32, index: index.parse().unwrap_or(0), weight });
    };
    for (css, fc) in [(200, 40), (300, 50), (400, 80), (500, 100), (600, 180), (700, 200), (900, 210)] {
        add(ask(&["-f", "%{index} %{file}\n", &format!("{family}:weight={fc}")]).trim(), css);
    }
    for l in ask(&["-s", "-f", "%{index} %{file}\n", family]).lines().skip(1).take(12) {
        add(l, 0);
    }
    t.set(uses);
}

/// What there is to show, when no file says: just locked.
const STATE: &str = r#"[{"part":"lock","items":[{"id":"lock","f":[["phase","idle"],["prompt","true"],["title","Locked"],["clock","21:47"],["date","Monday, 28 December"]]}]},
{"part":"battery","items":[{"id":"battery","f":[["present","true"],["percent","82"]]}]}]"#;

pub fn run(args: &[String]) -> Result<(), String> {
    let of = |k: &str| args.iter().position(|a| a == k).and_then(|i| args.get(i + 1)).cloned();
    let read = |p: &str| read_to_string(p).map_err(|e| format!("{p}: {e}"));
    let file = args.get(1).ok_or("which theme?")?;
    let theme = read(file)?;
    let mut who = person(&of("--look").map_or(Ok("{\"dark\":true}".into()), |p| read(&p))?).map_err(|e| e.to_string())?;
    if args.iter().any(|a| a == "--light") {
        who.dark = false;
        if of("--look").is_none() {
            who.colors = crate::look::default_colors(false);
        }
    }
    who.theme = theme;
    if args[0] == "--check" {
        for (dark, w, h) in [(true, 1920.0, 1080.0), (false, 1920.0, 1080.0), (true, 1080.0, 1920.0), (false, 1080.0, 1920.0)] {
            who.dark = dark;
            let l = Look::new(&who, w, h).map_err(|e| format!("{file}: {e}"))?;
            if (dark, w) == (true, 1920.0) {
                println!("{}", l.name);
            }
        }
        return Ok(());
    }
    let size = of("--size").unwrap_or("1920x1080".into());
    let (w, h) = size.split_once('x').and_then(|(w, h)| Some((w.parse::<f32>().ok()?, h.parse::<f32>().ok()?))).filter(|(w, h)| (64.0..=8192.0).contains(w) && (64.0..=8192.0).contains(h)).ok_or("--size WxH")?;
    let scale: f32 = of("--scale").map_or(Ok(1.0), |s| s.parse()).map_err(|_| "--scale S")?;
    let (pw, ph) = ((w * scale).ceil() as usize, (h * scale).ceil() as usize);
    if !(0.05..=4.0).contains(&scale) || pw * ph > 64 << 20 {
        return Err("too large, or too small".into());
    }
    let look = Look::new(&who, w, h).map_err(|e| format!("{file}: {e}"))?;
    let text = Text::default();
    fonts(&text, &of("--font").unwrap_or("sans-serif".into()));
    let mut s = State::default();
    let parts = of("--state").map_or(Ok(STATE.into()), |p| read(&p))?;
    let parts: Vec<serde_json::Value> = serde_json::from_str(&parts).map_err(|e| e.to_string())?;
    let (mut ui, mut kept) = (Ui::default(), Kept::default());
    let mut c = Canvas::new(pw, ph, scale);
    // As it would come about: at rest, then what is asked for, and so many seconds after that.
    let at: f64 = of("--at").and_then(|v| v.parse().ok()).unwrap_or(3.0);
    ui.step(&s, &look, 100.0);
    parts.iter().for_each(|p| part(&mut s, &p.to_string()));
    let mut t = 100.02;
    while t < 100.02 + at {
        ui.step(&s, &look, t);
        t += 1.0 / 60.0;
    }
    if let Some(p) = of("--press") {
        for p in p.split(' ') {
            let (x, y) = p.split_once(',').and_then(|(x, y)| Some((x.parse().ok()?, y.parse().ok()?))).ok_or("--press \"X,Y ...\"")?;
            screen::draw(&mut c, &text, &look, &s, &mut ui, &mut kept, 0, false);
            ui.moved(Some((x, y)));
            for (a, to, v) in ui.press(&s) {
                println!("{a} {to} {v}");
            }
        }
    }
    let began = std::time::Instant::now();
    if let Some(p) = of("--page") {
        let page: Page = serde_json::from_str(&read(&p)?).map_err(|e| e.to_string())?;
        let small = page.cards.iter().map(|k| (k.uid, screen::small(&text, &look, &s.lock, &k.name, (k.w * scale) as usize, (k.h * scale) as usize).into())).collect();
        who.theme = crate::serve::HORIZON.into();
        let under = Look::new(&who, w, h)?;
        screen::draw_page(&mut c, &text, &under, &s, &page, &small, &mut ui, &mut kept, true);
    } else {
        screen::draw(&mut c, &text, &look, &s, &mut ui, &mut kept, 0, false);
    }
    if args.iter().any(|a| a == "--time") {
        let first = began.elapsed();
        ui.step(&s, &look, t + 0.1);
        let began = std::time::Instant::now();
        for i in 0..20 {
            ui.step(&s, &look, t + 0.2 + i as f64 / 60.0);
            screen::draw(&mut c, &text, &look, &s, &mut ui, &mut kept, 0, false);
        }
        println!("first {first:?}, then {:?} each", began.elapsed() / 20);
    }
    let rgb: Vec<u8> = c.px.chunks_exact(4).flat_map(|p| [p[2], p[1], p[0]]).collect();
    image::save_buffer(of("--to").ok_or("--to OUT.png")?, &rgb, pw as u32, ph as u32, image::ExtendedColorType::Rgb8).map_err(|e| e.to_string())
}
