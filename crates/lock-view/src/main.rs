//! stillwater-lock-view: what the lock screen and the login screen look like. stillwater-lock (tools/lock) starts it, tells it
//! what there is to show, and puts its pictures on the monitors; the password, the checks and unlocking are the lock's. What
//! a screen looks like is a theme, a JSON file (docs/lock-themes.md): data, for a person who hasn't signed in too.
//!
//!   stillwater-lock-view --serve           for the lock, its standard input the socket (tools/lock/view.md: what is said)
//!   stillwater-lock-view --draw THEME.json --to OUT.png [--size WxH] [--scale S] [--light] [--state FILE.json] [--at SECONDS]
//!                                          a theme as a picture: its author's, and Settings' (`--check`: only whether it is one)
//!
//! For the lock it has nothing but its socket (confine.rs), and no `unsafe` of ours. When it goes, the lock has a plain screen
//! of its own and starts it again.
#![forbid(unsafe_code)]

mod confine;
mod light;
mod look;
mod paint;
mod screen;
mod serve;
mod sketch;
mod text;

use std::process::ExitCode;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let r = match args.first().map(String::as_str) {
        Some("--serve") => serve::run(),
        Some("--draw" | "--check") => sketch::run(&args),
        Some("--check-confined") => confine::confine().and_then(|()| match confine::leaks() {
            l if l.is_empty() => Ok(()),
            l => Err(format!("still possible: {}", l.join(", "))),
        }),
        _ => Err("the lock starts it; by hand: --draw THEME.json --to OUT.png, --check THEME.json".into()),
    };
    match r {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("stillwater-lock-view: {e}");
            ExitCode::FAILURE
        }
    }
}
