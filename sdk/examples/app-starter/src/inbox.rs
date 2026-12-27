//! The Inbox page: a stack in Files (`stacks` interface, docs/apps.md "Stacks in Files").
//!
//! The app keeps text files in its own storage ("app" in `files`, folder `inbox/`) and shows them
//! in Files as the stack "Starter inbox" (`stack://dev.example.starter/inbox`). People can drop or
//! paste text files on it there: the app is activated with
//! `--offer inbox --files <id>...`, copies each one into `inbox/` and answers, or turns it down
//! with a reason Files shows. The stack lasts as long as the app runs, so it is
//! published at every start, and again whenever the folder changes.
//!
//! The storage exists only once the app is installed (`stillwater-app --install Starter.swapp`, or
//! from Files); without it `files::granted("app")` is none and the page says so.

use crate::stillwater::plugin::files;
use crate::stillwater::plugin::stacks::{self, Item, Stack};

const STACK: &str = "inbox";
const DIR: &str = "inbox";
const MAX: u64 = 1 << 20; // the biggest file the inbox takes

/// The storage is open (installed, and the person is signed in).
pub fn available() -> bool {
    files::granted("app") == Some(true)
}

/// The inbox's file names, sorted.
pub fn names() -> Vec<String> {
    let mut v: Vec<String> = files::list("app", DIR)
        .unwrap_or_default()
        .into_iter()
        .filter(|e| !e.is_dir)
        .map(|e| e.name)
        .collect();
    v.sort();
    v
}

/// Shows the inbox in Files as it is now (a publish with the same id replaces the last one).
pub fn publish() {
    if !available() {
        return;
    }
    let items = names()
        .into_iter()
        .map(|n| Item { path: format!("{DIR}/{n}"), name: String::new() }) // "": Files shows the file's name
        .collect();
    let s = Stack {
        id: STACK.into(),
        title: "Starter inbox".into(),
        items,
        accepts: vec!["text/*".into()], // what Files lets people add; [] would make it read-only
    };
    if let Err(e) = stacks::publish(&s) {
        crate::log(&format!("couldn't publish the inbox: {e}"));
    }
}

/// Empties the inbox (its files in storage, and so the stack).
pub fn clear() {
    for n in names() {
        let _ = files::remove("app", &format!("{DIR}/{n}"));
    }
    publish();
}

/// The stack an `activate` call offers files to: `--offer <stack>`.
pub fn offered(args: &[String]) -> Option<String> {
    args.iter().position(|a| a == "--offer").and_then(|i| args.get(i + 1)).cloned()
}

/// The opened files' ids: what follows `--files`.
pub fn opened(args: &[String]) -> Vec<String> {
    args.iter()
        .skip_while(|a| *a != "--files")
        .skip(1)
        .take_while(|a| !a.starts_with("--"))
        .cloned()
        .collect()
}

/// Takes in what Files offers to `stack`: every file gets an answer (one not answered within 30 s
/// counts as turned down). Returns how many were taken.
pub fn offer(stack: &str, ids: &[String]) -> usize {
    let mut taken = 0;
    for id in ids {
        let r = if stack == STACK { take(id) } else { Err("The Starter has no such stack".into()) };
        match r {
            Ok(()) => {
                stacks::answer(id, true, "");
                taken += 1;
            }
            Err(why) => stacks::answer(id, false, &why), // Files shows `why` beside the file's name
        }
    }
    if taken > 0 {
        publish();
    }
    taken
}

/// Copies opened file `id` into the inbox, or says why not.
fn take(id: &str) -> Result<(), String> {
    if !available() {
        return Err("The Starter's storage is locked".into());
    }
    let name = files::name(id).ok_or("The file is gone")?;
    let size = files::stat(id, "").map_err(|e| format!("Couldn't read it: {e}"))?.size;
    if size > MAX {
        return Err("Bigger than 1 MiB".into());
    }
    // An opened file is read with path "" (it is the file itself).
    let mut data = Vec::new();
    while (data.len() as u64) < size {
        let part = files::read(id, "", data.len() as u64, (size - data.len() as u64) as u32)
            .map_err(|e| format!("Couldn't read it: {e}"))?;
        if part.is_empty() {
            break;
        }
        data.extend_from_slice(&part);
    }
    if std::str::from_utf8(&data).is_err() {
        return Err("Not plain text".into());
    }
    let _ = files::make_dir("app", DIR); // already there: an error, fine
    files::write("app", &format!("{DIR}/{}", free_name(&name)), 0, &data, true)
        .map_err(|e| format!("Couldn't keep it: {e}"))
}

/// `name`, or "name (2).txt", "name (3).txt"... if the inbox has it already.
fn free_name(name: &str) -> String {
    let have = names();
    if !have.iter().any(|n| n == name) {
        return name.to_string();
    }
    let (stem, ext) = match name.rfind('.') {
        Some(i) if i > 0 => (&name[..i], &name[i..]),
        _ => (name, ""),
    };
    (2..).map(|k| format!("{stem} ({k}){ext}")).find(|n| !have.contains(n)).unwrap()
}
