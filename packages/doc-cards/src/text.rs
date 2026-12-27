//! Pure-Rust Markdown and plain text / source code metadata inspector.
use std::collections::BTreeMap;

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

const MAX_TEXT_BYTES: usize = 4 * 1024 * 1024;

pub fn is_markdown(ext: &str) -> bool {
    matches!(ext, "md" | "markdown" | "mdown" | "mkd")
}

pub fn text_format(name: &str) -> &'static str {
    let base = name.rsplit('/').next().unwrap_or(name).to_ascii_lowercase();
    let ext = reader::ext_lower(&base);
    if base == "cmakelists.txt" || ext == "cmake" {
        return "CMake";
    }
    if base == "makefile" || base == "gnumakefile" {
        return "Makefile";
    }
    if base == "dockerfile" {
        return "Dockerfile";
    }
    match ext.as_str() {
        "md" | "markdown" | "mdown" | "mkd" => "Markdown",
        "c" => "C source",
        "h" => "C/C++ header",
        "hpp" | "hh" => "C++ header",
        "cpp" | "cc" | "cxx" => "C++ source",
        "py" => "Python",
        "rs" => "Rust source",
        "go" => "Go source",
        "java" => "Java source",
        "kt" | "kts" => "Kotlin source",
        "js" | "mjs" | "jsx" => "JavaScript",
        "ts" | "tsx" => "TypeScript",
        "sh" | "bash" | "zsh" | "fish" => "Shell script",
        "json" => "JSON",
        "yaml" | "yml" => "YAML",
        "toml" => "TOML",
        "xml" => "XML",
        "html" | "htm" => "HTML",
        "css" | "scss" | "sass" | "less" => "CSS",
        "qml" => "QML",
        "lua" => "Lua",
        "rb" => "Ruby",
        "php" => "PHP",
        "sql" => "SQL",
        "txt" => "Plain text",
        "log" => "Log",
        "csv" => "CSV",
        "tsv" => "TSV",
        "ini" | "conf" | "cfg" | "env" => "Settings file",
        "desktop" => "Desktop entry",
        "service" => "systemd unit",
        "patch" | "diff" => "Patch",
        "tex" => "LaTeX",
        "srt" | "vtt" | "sub" => "Subtitles",
        "wit" => "WIT",
        "glsl" | "sksl" => "Shader",
        _ => "Text",
    }
}

fn unquote_yaml(v: &str) -> String {
    let v = v.trim();
    if v.len() >= 2 && ((v.starts_with('"') && v.ends_with('"')) || (v.starts_with('\'') && v.ends_with('\''))) {
        return v[1..v.len() - 1].trim().to_string();
    }
    if v.starts_with('[') && v.ends_with(']') {
        return v[1..v.len() - 1]
            .split(',')
            .map(|p| p.trim().trim_matches('"').trim_matches('\''))
            .filter(|p| !p.is_empty())
            .collect::<Vec<_>>()
            .join(", ");
    }
    v.to_string()
}

/// Parses optional YAML front matter at the start of a Markdown document.
/// Returns `(byte_offset_of_body, fields_map)`.
fn parse_front_matter(text: &str) -> (usize, BTreeMap<String, String>) {
    let mut map = BTreeMap::new();
    let stripped = text.strip_prefix('\u{feff}').unwrap_or(text);
    let bom_len = text.len() - stripped.len();
    let Some(rest) = stripped.strip_prefix("---") else {
        return (0, map);
    };
    let Some(nl) = rest.find('\n') else {
        return (0, map);
    };
    if !rest[..nl].trim().is_empty() {
        return (0, map);
    }
    let mut pos = nl + 1;
    let mut last_key = String::new();
    while pos <= rest.len() {
        let end = rest[pos..].find('\n').map_or(rest.len(), |r| pos + r);
        let line = rest[pos..end].trim_end_matches('\r');
        let t = line.trim();
        if t == "---" || t == "..." {
            let body_at = bom_len + 3 + if end < rest.len() { end + 1 } else { end };
            return (body_at, map);
        }
        if (line.starts_with(' ') || line.starts_with('\t')) && t.starts_with("- ") && !last_key.is_empty() {
            let item = unquote_yaml(&t[2..]);
            if !item.is_empty() {
                map.entry(last_key.clone())
                    .and_modify(|cur| {
                        if !cur.is_empty() {
                            cur.push_str(", ");
                        }
                        cur.push_str(&item);
                    })
                    .or_insert(item);
            }
        } else if let Some(colon) = line.find(':') {
            if !line.starts_with('#') && colon > 0 {
                let k = line[..colon].trim().to_ascii_lowercase();
                let v = unquote_yaml(&line[colon + 1..]);
                last_key = k.clone();
                if !v.is_empty() {
                    map.insert(k, v);
                }
            }
        }
        if end == rest.len() {
            break;
        }
        pos = end + 1;
    }
    (0, BTreeMap::new())
}

fn detect_indent(text: &str) -> &'static str {
    let mut tabs = 0u32;
    let mut s2 = 0u32;
    let mut s4 = 0u32;
    for line in text.lines().take(400) {
        if line.starts_with('\t') {
            tabs += 1;
        } else if line.starts_with("    ") {
            s4 += 1;
        } else if line.starts_with("  ") && !line.starts_with("   ") {
            s2 += 1;
        }
    }
    if tabs > s4 && tabs > s2 && tabs >= 2 {
        "Tabs"
    } else if s4 >= s2 && s4 >= 2 {
        "4 spaces"
    } else if s2 >= 2 {
        "2 spaces"
    } else {
        ""
    }
}

pub fn inspect(handle: u32, size: u64, name: &str) -> Result<InspectorDoc, String> {
    let ext = reader::ext_lower(name);
    let md = is_markdown(&ext);
    let format = text_format(name);
    let truncated = size > MAX_TEXT_BYTES as u64;
    let bytes = reader::read_range(handle, size, 0, MAX_TEXT_BYTES.min(size as usize))?;

    let mut crlf = 0u64;
    let mut lf = 0u64;
    for (i, &b) in bytes.iter().enumerate() {
        if b == b'\n' {
            if i > 0 && bytes[i - 1] == b'\r' {
                crlf += 1;
            } else {
                lf += 1;
            }
        }
    }
    let mut lines = crlf + lf;
    if !bytes.is_empty() && *bytes.last().unwrap() != b'\n' {
        lines += 1;
    }
    let line_ends = if crlf > 0 && lf > 0 {
        "Mixed"
    } else if crlf > 0 {
        "CRLF"
    } else if lf > 0 {
        "LF"
    } else {
        ""
    };

    let has_bom = bytes.starts_with(&[0xEF, 0xBB, 0xBF]);
    let valid_utf8 = match std::str::from_utf8(&bytes) {
        Ok(_) => true,
        Err(e) => truncated && e.error_len().is_none(),
    };
    let encoding = if valid_utf8 {
        if has_bom { "UTF-8 with BOM" } else { "UTF-8" }
    } else {
        "Not UTF-8"
    };

    let text = String::from_utf8_lossy(&bytes);
    let (body_off, fm) = if md {
        parse_front_matter(&text)
    } else {
        (0, BTreeMap::new())
    };
    let body = if body_off > 0 && body_off <= text.len() {
        &text[body_off..]
    } else {
        &text
    };
    let words = if truncated { 0 } else { reader::count_words(body) };

    let mut headings = 0u64;
    let mut code_fences = 0u64;
    if md {
        let mut in_fence = false;
        for line in body.lines() {
            let t = line.trim_start();
            if t.starts_with("```") || t.starts_with("~~~") {
                if !in_fence {
                    code_fences += 1;
                }
                in_fence = !in_fence;
            } else if !in_fence && t.starts_with('#') {
                let hashes = t.bytes().take_while(|&b| b == b'#').count();
                if (1..=6).contains(&hashes) && t.as_bytes().get(hashes) == Some(&b' ') {
                    headings += 1;
                }
            }
        }
    }

    let shebang = if !md && text.starts_with("#!") {
        text.lines()
            .next()
            .map(|l| l[2..].trim().to_string())
            .unwrap_or_default()
    } else {
        String::new()
    };
    let indent = if !md { detect_indent(&text) } else { "" };

    let mut stats = Vec::new();
    if !truncated {
        stats.push(InspectorStat {
            label: if lines == 1 { "Line".into() } else { "Lines".into() },
            value: reader::thousands(lines),
        });
        stats.push(InspectorStat {
            label: if words == 1 { "Word".into() } else { "Words".into() },
            value: reader::thousands(words),
        });
        if md && words > 0 {
            stats.push(InspectorStat {
                label: "To read".into(),
                value: reader::read_time(words),
            });
        }
    }
    stats.push(InspectorStat {
        label: "Encoding".into(),
        value: encoding.into(),
    });

    let mut about_rows = vec![InspectorRow {
        label: "Size".into(),
        value: reader::human_size(size),
        tone: String::new(),
    }];
    if truncated {
        about_rows.push(InspectorRow {
            label: "Lines".into(),
            value: "More than 4 MB".into(),
            tone: String::new(),
        });
    } else {
        about_rows.push(InspectorRow {
            label: "Lines".into(),
            value: reader::thousands(lines),
            tone: String::new(),
        });
        about_rows.push(InspectorRow {
            label: "Words".into(),
            value: reader::thousands(words),
            tone: String::new(),
        });
        if md && words > 0 {
            about_rows.push(InspectorRow {
                label: "To read".into(),
                value: reader::read_time(words),
                tone: String::new(),
            });
        }
    }
    about_rows.push(InspectorRow {
        label: "Encoding".into(),
        value: encoding.into(),
        tone: if valid_utf8 { String::new() } else { "warn".into() },
    });
    if !line_ends.is_empty() {
        about_rows.push(InspectorRow {
            label: "Line ends".into(),
            value: line_ends.into(),
            tone: if line_ends == "Mixed" { "warn".into() } else { String::new() },
        });
    }
    if !indent.is_empty() {
        about_rows.push(InspectorRow {
            label: "Indentation".into(),
            value: indent.into(),
            tone: String::new(),
        });
    }
    if !shebang.is_empty() {
        about_rows.push(InspectorRow {
            label: "Interpreter".into(),
            value: shebang,
            tone: String::new(),
        });
    }
    if let Some(date) = fm.get("date") {
        let pretty = reader::iso_day(date);
        about_rows.push(InspectorRow {
            label: "Date".into(),
            value: if pretty.is_empty() { date.clone() } else { pretty },
            tone: String::new(),
        });
    }

    let mut cards = vec![InspectorCard {
        title: "About".into(),
        icon: "info".into(),
        tone: String::new(),
        body: String::new(),
        rows: about_rows,
        actions: Vec::new(),
    }];

    if md {
        let mut struct_rows = Vec::new();
        if headings > 0 {
            struct_rows.push(InspectorRow {
                label: "Headings".into(),
                value: reader::thousands(headings),
                tone: String::new(),
            });
        }
        if code_fences > 0 {
            struct_rows.push(InspectorRow {
                label: "Code blocks".into(),
                value: reader::thousands(code_fences),
                tone: String::new(),
            });
        }
        if body_off > 0 {
            struct_rows.push(InspectorRow {
                label: "Front matter".into(),
                value: format!("{} {}", fm.len(), if fm.len() == 1 { "field" } else { "fields" }),
                tone: String::new(),
            });
        }
        if !struct_rows.is_empty() {
            cards.push(InspectorCard {
                title: "Structure".into(),
                icon: "toc".into(),
                tone: String::new(),
                body: String::new(),
                rows: struct_rows,
                actions: Vec::new(),
            });
        }

        let mut prop_rows = Vec::new();
        let get_any = |keys: &[&str]| -> Option<String> {
            keys.iter().find_map(|k| fm.get(*k).cloned())
        };
        for (label, keys) in [
            ("Title", &["title"][..]),
            ("Author", &["author", "authors"][..]),
            ("Subject", &["subject", "description"][..]),
            ("Keywords", &["keywords", "tags"][..]),
        ] {
            if let Some(val) = get_any(keys) {
                prop_rows.push(InspectorRow {
                    label: label.into(),
                    value: val,
                    tone: String::new(),
                });
            }
        }
        if !prop_rows.is_empty() {
            cards.push(InspectorCard {
                title: "Properties".into(),
                icon: "description".into(),
                tone: String::new(),
                body: String::new(),
                rows: prop_rows,
                actions: Vec::new(),
            });
        }
    } else if matches!(ext.as_str(), "csv" | "tsv") && !truncated {
        let sep = if ext == "tsv" { '\t' } else { ',' };
        if let Some(first) = text.lines().next() {
            let cols = first.split(sep).count();
            cards.push(InspectorCard {
                title: "Table".into(),
                icon: "table_chart".into(),
                tone: String::new(),
                body: String::new(),
                rows: vec![
                    InspectorRow {
                        label: "Columns".into(),
                        value: cols.to_string(),
                        tone: String::new(),
                    },
                    InspectorRow {
                        label: "Data rows".into(),
                        value: reader::thousands(lines.saturating_sub(1)),
                        tone: String::new(),
                    },
                ],
                actions: Vec::new(),
            });
        }
    }

    let mut sub_parts = vec![encoding.to_string()];
    if !line_ends.is_empty() {
        sub_parts.push(line_ends.to_string());
    }
    if md && headings > 0 {
        sub_parts.push(format!(
            "{} {}",
            reader::thousands(headings),
            if headings == 1 { "heading" } else { "headings" }
        ));
    }

    Ok(InspectorDoc {
        format: format.into(),
        subtitle: sub_parts.join(" · "),
        stats,
        cards,
        actions: Vec::new(),
    })
}
