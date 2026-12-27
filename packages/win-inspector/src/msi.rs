//! Pure-Rust MSI inspector (reads OLE2 Compound File Binary `\x05SummaryInformation` stream).
use crate::exports::stillwater::plugin::archive_provider::{
    InspectorAction, InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader;

const CFB_MAGIC: [u8; 8] = [0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1];
const ENDOFCHAIN: u32 = 0xffff_fffe;
const FREESECT: u32 = 0xffff_ffff;

fn u16le(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32le(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}
fn u64le(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3], b[o + 4], b[o + 5], b[o + 6], b[o + 7]])
}

fn read_sector(handle: u32, size: u64, sec_size: usize, sec_id: u32) -> Result<Vec<u8>, String> {
    let off = (sec_id as u64 + 1) * sec_size as u64;
    reader::read_range(handle, size, off, sec_size)
}

fn read_chain(handle: u32, size: u64, sec_size: usize, fat: &[u32], start: u32, max_bytes: usize) -> Vec<u8> {
    let mut out = Vec::new();
    let mut cur = start;
    let mut steps = 0usize;
    while cur != ENDOFCHAIN && cur != FREESECT && (cur as usize) < fat.len() && out.len() < max_bytes && steps < 4096 {
        let Ok(s) = read_sector(handle, size, sec_size, cur) else { break };
        out.extend_from_slice(&s);
        cur = fat[cur as usize];
        steps += 1;
    }
    out.truncate(max_bytes);
    out
}

fn read_summary_stream(handle: u32, size: u64) -> Result<Vec<u8>, String> {
    let hdr = reader::read_range(handle, size, 0, 512)?;
    if hdr.len() < 512 || hdr[0..8] != CFB_MAGIC {
        return Err("fallback:not a valid MSI / Compound File".into());
    }
    let sec_shift = u16le(&hdr, 30);
    if sec_shift != 9 && sec_shift != 12 {
        return Err("fallback:unsupported CFB sector size".into());
    }
    let sec_size = 1usize << sec_shift;
    let num_fat = u32le(&hdr, 44).min(109) as usize;
    let first_dir = u32le(&hdr, 48);
    let mini_cutoff = u32le(&hdr, 56) as usize;
    let first_minifat = u32le(&hdr, 60);

    let mut fat = Vec::new();
    for i in 0..num_fat {
        let fsec = u32le(&hdr, 76 + i * 4);
        if fsec == FREESECT { continue; }
        let sec = read_sector(handle, size, sec_size, fsec)?;
        for j in (0..sec.len()).step_by(4) {
            if j + 4 <= sec.len() {
                fat.push(u32le(&sec, j));
            }
        }
    }

    let dir_bytes = read_chain(handle, size, sec_size, &fat, first_dir, 512 * 1024);
    let mut root_start = ENDOFCHAIN;
    let mut root_size = 0usize;
    let mut sum_start = ENDOFCHAIN;
    let mut sum_size = 0usize;

    for off in (0..dir_bytes.len()).step_by(128) {
        if off + 128 > dir_bytes.len() { break; }
        let ent = &dir_bytes[off..off + 128];
        let name_len = (u16le(ent, 64) as usize).min(64);
        let obj_type = ent[66];
        let start = u32le(ent, 116);
        let st_size = (u64le(ent, 120) as usize).min(256 * 1024);
        if obj_type == 5 {
            root_start = start;
            root_size = st_size;
        } else if obj_type == 2 && name_len >= 2 {
            let mut u16s = Vec::new();
            for j in (0..name_len - 2).step_by(2) {
                u16s.push(u16le(ent, j));
            }
            let name = String::from_utf16_lossy(&u16s);
            if name == "\x05SummaryInformation" {
                sum_start = start;
                sum_size = st_size;
            }
        }
    }

    if sum_start == ENDOFCHAIN || sum_size == 0 {
        return Ok(Vec::new());
    }
    if sum_size >= mini_cutoff {
        return Ok(read_chain(handle, size, sec_size, &fat, sum_start, sum_size));
    }
    // Read from mini-stream.
    let mfat_bytes = read_chain(handle, size, sec_size, &fat, first_minifat, 128 * 1024);
    let mut mfat = Vec::new();
    for j in (0..mfat_bytes.len()).step_by(4) {
        if j + 4 <= mfat_bytes.len() { mfat.push(u32le(&mfat_bytes, j)); }
    }
    let mini_stream = read_chain(handle, size, sec_size, &fat, root_start, root_size);
    let mut out = Vec::new();
    let mut cur = sum_start;
    let mut steps = 0usize;
    while cur != ENDOFCHAIN && cur != FREESECT && (cur as usize) < mfat.len() && out.len() < sum_size && steps < 4096 {
        let off = cur as usize * 64;
        if off + 64 <= mini_stream.len() {
            out.extend_from_slice(&mini_stream[off..off + 64]);
        }
        cur = mfat[cur as usize];
        steps += 1;
    }
    out.truncate(sum_size);
    Ok(out)
}

fn parse_summary_props(stream: &[u8]) -> (String, String, String, String, String, String) {
    let (mut title, mut subject, mut author, mut comments, mut template, mut app) =
        (String::new(), String::new(), String::new(), String::new(), String::new(), String::new());
    if stream.len() < 48 || u16le(stream, 0) != 0xfffe {
        return (title, subject, author, comments, template, app);
    }
    let sec_off = u32le(stream, 44) as usize;
    if sec_off + 8 > stream.len() {
        return (title, subject, author, comments, template, app);
    }
    let nprops = u32le(stream, sec_off + 4).min(64) as usize;
    for i in 0..nprops {
        let ioff = sec_off + 8 + i * 8;
        if ioff + 8 > stream.len() { break; }
        let pid = u32le(stream, ioff);
        let poff = sec_off + u32le(stream, ioff + 4) as usize;
        if poff + 8 > stream.len() { continue; }
        let ptype = u32le(stream, poff);
        if ptype != 30 && ptype != 31 { continue; } // VT_LPSTR / VT_LPWSTR
        let len = u32le(stream, poff + 4) as usize;
        let val = if ptype == 30 && poff + 8 + len <= stream.len() {
            let s = &stream[poff + 8..poff + 8 + len];
            let end = s.iter().position(|&c| c == 0).unwrap_or(s.len());
            String::from_utf8_lossy(&s[..end]).trim().to_string()
        } else if ptype == 31 && poff + 8 + len * 2 <= stream.len() {
            let mut u16s = Vec::new();
            for j in 0..len {
                let c = u16le(stream, poff + 8 + j * 2);
                if c == 0 { break; }
                u16s.push(c);
            }
            String::from_utf16_lossy(&u16s).trim().to_string()
        } else {
            String::new()
        };
        if val.is_empty() { continue; }
        match pid {
            2 => title = val,
            3 => subject = val,
            4 => author = val,
            6 => comments = val,
            7 => template = val,
            18 => app = val,
            _ => {}
        }
    }
    (title, subject, author, comments, template, app)
}

pub fn inspect(handle: u32, name: &str, size: u64) -> Result<InspectorDoc, String> {
    let stream = read_summary_stream(handle, size)?;
    let (title, subject, author, comments, template, app) = parse_summary_props(&stream);

    let product = if !subject.is_empty() { subject.clone() } else if !title.is_empty() { title.clone() } else { name.to_string() };
    let platform = template.split(';').next().unwrap_or("—").trim().to_string();

    let stats = vec![
        InspectorStat { label: "Format".into(), value: "MSI".into() },
        InspectorStat { label: "Platform".into(), value: if platform.is_empty() { "—".into() } else { platform.clone() } },
        InspectorStat { label: "Size".into(), value: reader::human_size(size) },
    ];

    let mut rows = vec![
        InspectorRow { label: "Product".into(), value: product.clone(), tone: "normal".into() },
    ];
    if !author.is_empty() {
        rows.push(InspectorRow { label: "Publisher".into(), value: author, tone: "normal".into() });
    }
    if !platform.is_empty() {
        rows.push(InspectorRow { label: "Platform".into(), value: platform, tone: "normal".into() });
    }
    if !app.is_empty() {
        rows.push(InspectorRow { label: "Created with".into(), value: app, tone: "normal".into() });
    }
    rows.push(InspectorRow { label: "File size".into(), value: reader::human_size(size), tone: "normal".into() });

    Ok(InspectorDoc {
        format: "Windows Installer (MSI)".into(),
        subtitle: product,
        stats,
        cards: vec![InspectorCard {
            title: "About this installer".into(),
            icon: "install_desktop".into(),
            tone: "normal".into(),
            body: comments,
            rows,
            actions: vec![],
        }],
        actions: vec![InspectorAction {
            id: "native-page".into(),
            label: "Open full page & install".into(),
            icon: "play_arrow".into(),
            primary: true,
        }],
    })
}
