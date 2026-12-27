//! Pure-Rust code project + Git card generator over host `dir-list` / `dir-read` handles.
use std::collections::BTreeSet;

use crate::exports::stillwater::plugin::archive_provider::{InspectorAction, InspectorCard, InspectorRow};
use crate::stillwater::plugin::files_archive_host::{self, DirEntry};

fn read_text(h: u32, rel: &str, max: u32) -> Option<String> {
    let bytes = files_archive_host::dir_read(h, rel, 0, max).ok()?;
    Some(String::from_utf8_lossy(&bytes).into_owned())
}

fn untrusted_git_config(cfg: &str) -> Option<&'static str> {
    for raw in cfg.lines() {
        let l = raw.trim().to_ascii_lowercase();
        if l.is_empty() || l.starts_with('#') || l.starts_with(';') {
            continue;
        }
        if l.starts_with("[include") {
            return Some("includes another config file");
        }
        if l.starts_with("fsmonitor") && !l.ends_with("false") {
            return Some("defines core.fsmonitor");
        }
        if (l.starts_with("clean ") || l.starts_with("clean=") || l.starts_with("process ") || l.starts_with("process=") || l.starts_with("smudge "))
            && l.contains('=')
        {
            return Some("defines a filter command");
        }
        if l.starts_with("sshcommand") || l.starts_with("hookspath") || l.starts_with("pager ") || l.starts_with("pager=") {
            return Some("overrides a git command");
        }
    }
    None
}

fn parse_package_json_scripts(text: &str) -> Vec<(String, String)> {
    let mut out = Vec::new();
    let Some(start) = text.find("\"scripts\"") else { return out };
    let rest = &text[start..];
    let Some(open) = rest.find('{') else { return out };
    let body = &rest[open + 1..];
    let mut depth = 1i32;
    let mut end = body.len();
    for (i, ch) in body.char_indices() {
        if ch == '{' { depth += 1; }
        else if ch == '}' {
            depth -= 1;
            if depth == 0 { end = i; break; }
        }
    }
    for line in body[..end].lines() {
        let t = line.trim().trim_end_matches(',');
        if let Some((k, _)) = t.split_once(':') {
            let name = k.trim().trim_matches('"');
            if !name.is_empty() && name.len() <= 32 && name.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_' || c == ':') {
                out.push((format!("npm run {name}"), format!("npm run {name}")));
                if out.len() >= 4 { break; }
            }
        }
    }
    out
}

pub fn inspect(h: u32, top: &[DirEntry]) -> (Vec<String>, Vec<InspectorCard>) {
    let names: BTreeSet<&str> = top.iter().map(|e| e.name.as_str()).collect();
    let dirs: BTreeSet<&str> = top.iter().filter(|e| e.is_dir).map(|e| e.name.as_str()).collect();

    let mut kinds = Vec::new();
    let mut cmds: Vec<(String, String)> = Vec::new(); // (label, shell cmd)
    let mut cards = Vec::new();

    if names.contains("Cargo.toml") {
        kinds.push("Cargo".to_string());
        cmds.push(("cargo build".into(), "cargo build".into()));
        cmds.push(("cargo test".into(), "cargo test".into()));
    }
    if names.contains("CMakeLists.txt") {
        kinds.push("CMake".to_string());
        if dirs.contains("build") {
            cmds.push(("cmake --build build".into(), "cmake --build build".into()));
            cmds.push(("ctest --test-dir build".into(), "ctest --test-dir build --output-on-failure".into()));
        } else {
            cmds.push(("cmake -B build".into(), "cmake -B build && cmake --build build".into()));
        }
    }
    if names.contains("package.json") {
        kinds.push("Node.js".to_string());
        if let Some(txt) = read_text(h, "package.json", 64 * 1024) {
            cmds.extend(parse_package_json_scripts(&txt));
        }
    }
    if names.contains("meson.build") {
        kinds.push("Meson".to_string());
        cmds.push(("meson compile".into(), "meson compile -C build".into()));
    }
    if names.contains("go.mod") {
        kinds.push("Go".to_string());
        cmds.push(("go build".into(), "go build ./...".into()));
        cmds.push(("go test".into(), "go test ./...".into()));
    }
    if names.contains("pyproject.toml") {
        kinds.push("Python".to_string());
        cmds.push(("pytest".into(), "pytest".into()));
    }
    if names.contains("Makefile") || names.contains("makefile") {
        kinds.push("Make".to_string());
        cmds.push(("make".into(), "make".into()));
    }
    if names.contains("build.sh") {
        cmds.push(("./build.sh".into(), "./build.sh".into()));
    }

    // Git repository detection (pure file reads, never executes git).
    let has_git = dirs.contains(".git");
    if has_git {
        kinds.insert(0, "Git repository".into());
        let head = read_text(h, ".git/HEAD", 4096).unwrap_or_default();
        let head_trim = head.trim();
        let (branch, detached) = if let Some(b) = head_trim.strip_prefix("ref: refs/heads/") {
            (b.to_string(), false)
        } else if !head_trim.is_empty() {
            (head_trim.chars().take(10).collect(), true)
        } else {
            ("unknown".into(), false)
        };
        let cfg = read_text(h, ".git/config", 64 * 1024).unwrap_or_default();
        let untrusted = untrusted_git_config(&cfg);
        let remote = cfg
            .lines()
            .find_map(|l| l.trim().strip_prefix("url = ").or_else(|| l.trim().strip_prefix("url=")))
            .map(|s| s.trim().to_string());

        let mut rows = vec![
            InspectorRow {
                label: if detached { "HEAD (detached)".into() } else { "Branch".into() },
                value: branch,
                tone: "ok".into(),
            },
        ];
        if let Some(u) = remote {
            rows.push(InspectorRow { label: "Remote".into(), value: u, tone: "normal".into() });
        }
        let (tone, body) = if let Some(why) = untrusted {
            ("warn".into(), format!("Untrusted .git/config ({why}). Git commands stay manual."))
        } else {
            ("normal".into(), String::new())
        };
        cards.push(InspectorCard {
            title: "Git repository".into(),
            icon: "commit".into(),
            tone,
            body,
            rows,
            actions: vec![InspectorAction {
                id: "run:git status -sb".into(),
                label: "git status".into(),
                icon: "terminal".into(),
                primary: false,
            }],
        });
    }

    if !cmds.is_empty() {
        let actions: Vec<InspectorAction> = cmds
            .into_iter()
            .take(5)
            .enumerate()
            .map(|(i, (label, cmd))| InspectorAction {
                id: format!("run:{cmd}"),
                label,
                icon: "play_arrow".into(),
                primary: i == 0,
            })
            .collect();
        cards.push(InspectorCard {
            title: "Project".into(),
            icon: "code".into(),
            tone: "normal".into(),
            body: format!("Detected: {}", kinds.join(" · ")),
            rows: vec![],
            actions,
        });
    }

    (kinds, cards)
}
