//! Video container metadata inspector via `mp4` (MP4/MOV/M4V) and `matroska` (MKV/WebM).
use matroska::{Matroska, Tracktype};
use mp4::{MediaType, Mp4Reader};

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader::{self, HandleReader};

struct TrackInfo {
    kind: &'static str, // "Audio" | "Subtitles"
    label: String,
    detail: String,
}

fn friendly_mkv_codec(id: &str) -> String {
    match id {
        "V_MPEG4/ISO/AVC" => "H.264".into(),
        "V_MPEGH/ISO/HEVC" => "HEVC".into(),
        "V_VP8" => "VP8".into(),
        "V_VP9" => "VP9".into(),
        "V_AV1" => "AV1".into(),
        "A_AAC" => "AAC".into(),
        "A_OPUS" => "Opus".into(),
        "A_VORBIS" => "Vorbis".into(),
        "A_FLAC" => "FLAC".into(),
        "A_AC3" => "AC-3".into(),
        "A_EAC3" => "E-AC-3".into(),
        "A_MPEG/L3" => "MP3".into(),
        "S_TEXT/UTF8" => "SRT".into(),
        "S_TEXT/ASS" => "ASS".into(),
        "S_TEXT/SSA" => "SSA".into(),
        "S_HDMV/PGS" => "PGS".into(),
        other => other.to_string(),
    }
}

pub fn inspect_mp4(handle: u32, size: u64, ext: &str) -> Result<InspectorDoc, String> {
    let reader_io = HandleReader::new(handle, size);
    let mp4 = Mp4Reader::read_header(reader_io, size)
        .map_err(|e| format!("fallback:mp4 read failed: {e}"))?;

    let duration = mp4.duration().as_secs_f64();
    let mut w = 0u32;
    let mut h = 0u32;
    let mut fps = 0.0f64;
    let mut vcodec = String::new();
    let mut tracks_out = Vec::new();
    let mut audio_summary = Vec::new();
    let mut sub_count = 0usize;

    for tr in mp4.tracks().values() {
        let lang = reader::language_name(tr.language());
        match tr.media_type() {
            Ok(MediaType::H264) | Ok(MediaType::H265) | Ok(MediaType::VP9) => {
                if w == 0 {
                    w = tr.width() as u32;
                    h = tr.height() as u32;
                    fps = tr.frame_rate();
                    vcodec = match tr.media_type() {
                        Ok(MediaType::H264) => "H.264",
                        Ok(MediaType::H265) => "HEVC",
                        Ok(MediaType::VP9) => "VP9",
                        _ => "",
                    }
                    .into();
                }
            }
            Ok(MediaType::AAC) => {
                let name = if lang.is_empty() {
                    format!("Track {}", tracks_out.len() + 1)
                } else {
                    lang.clone()
                };
                let detail = "AAC".to_string();
                audio_summary.push(format!("{name}, {detail}"));
                tracks_out.push(TrackInfo {
                    kind: "Audio",
                    label: name,
                    detail,
                });
            }
            Ok(MediaType::TTXT) => {
                sub_count += 1;
                tracks_out.push(TrackInfo {
                    kind: "Subtitles",
                    label: if lang.is_empty() {
                        format!("Subtitles {sub_count}")
                    } else {
                        lang
                    },
                    detail: "Timed text".into(),
                });
            }
            _ => {}
        }
    }

    let container = match ext {
        "mov" => "MOV video",
        "m4v" => "M4V video",
        _ => "MP4 video",
    };
    let bitrate = if duration > 0.1 {
        ((size as f64 * 8.0) / duration) as u64
    } else {
        0
    };

    build_video_doc(container, size, duration, w, h, fps, &vcodec, bitrate, "", &tracks_out, &audio_summary, sub_count, &[])
}

pub fn inspect_mkv(handle: u32, size: u64, ext: &str) -> Result<InspectorDoc, String> {
    let reader_io = HandleReader::new(handle, size);
    let mkv = Matroska::open(reader_io).map_err(|e| format!("fallback:mkv read failed: {e}"))?;

    let duration = mkv.info.duration.map(|d| d.as_secs_f64()).unwrap_or(0.0);
    let mut w = 0u32;
    let mut h = 0u32;
    let mut vcodec = String::new();
    let mut tracks_out = Vec::new();
    let mut audio_summary = Vec::new();
    let mut sub_count = 0usize;

    for tr in &mkv.tracks {
        let lang = tr
            .language
            .as_ref()
            .map(|l| match l {
                matroska::Language::ISO639(s) => reader::language_name(s),
                matroska::Language::IETF(s) => reader::language_name(s),
            })
            .unwrap_or_default();
        let codec = friendly_mkv_codec(&tr.codec_id);
        match tr.tracktype {
            Tracktype::Video => {
                if w == 0 {
                    vcodec = codec;
                    if let matroska::Settings::Video(vs) = &tr.settings {
                        w = vs.display_width.unwrap_or(vs.pixel_width) as u32;
                        h = vs.display_height.unwrap_or(vs.pixel_height) as u32;
                    }
                }
            }
            Tracktype::Audio => {
                let name = tr
                    .name
                    .clone()
                    .filter(|s| !s.is_empty())
                    .or_else(|| if lang.is_empty() { None } else { Some(lang.clone()) })
                    .unwrap_or_else(|| format!("Track {}", audio_summary.len() + 1));
                let mut parts = Vec::new();
                if !codec.is_empty() {
                    parts.push(codec);
                }
                if let matroska::Settings::Audio(a) = &tr.settings {
                    let ch = reader::channels_text(a.channels as u32);
                    if !ch.is_empty() {
                        parts.push(ch.into());
                    }
                }
                let detail = parts.join(", ");
                audio_summary.push(if detail.is_empty() {
                    name.clone()
                } else {
                    format!("{name}, {detail}")
                });
                tracks_out.push(TrackInfo {
                    kind: "Audio",
                    label: name,
                    detail,
                });
            }
            Tracktype::Subtitle => {
                sub_count += 1;
                let name = tr
                    .name
                    .clone()
                    .filter(|s| !s.is_empty())
                    .or_else(|| if lang.is_empty() { None } else { Some(lang) })
                    .unwrap_or_else(|| format!("Subtitles {sub_count}"));
                tracks_out.push(TrackInfo {
                    kind: "Subtitles",
                    label: name,
                    detail: codec,
                });
            }
            _ => {}
        }
    }

    let container = if ext == "webm" {
        "WebM video"
    } else {
        "MKV video"
    };
    let bitrate = if duration > 0.1 {
        ((size as f64 * 8.0) / duration) as u64
    } else {
        0
    };

    let mut chapters = Vec::new();
    let edition = mkv
        .chapters
        .iter()
        .find(|ed| ed.default && !ed.hidden)
        .or_else(|| mkv.chapters.first());
    if let Some(ed) = edition {
        for ch in ed.chapters.iter().take(24) {
            if ch.hidden {
                continue;
            }
            let label = ch
                .display
                .first()
                .map(|d| d.string.clone())
                .unwrap_or_else(|| format!("Chapter {}", chapters.len() + 1));
            chapters.push((ch.time_start.as_secs_f64(), label));
        }
    }

    build_video_doc(container, size, duration, w, h, 0.0, &vcodec, bitrate, "", &tracks_out, &audio_summary, sub_count, &chapters)
}

#[allow(clippy::too_many_arguments)]
fn build_video_doc(
    container: &str,
    size: u64,
    duration: f64,
    w: u32,
    h: u32,
    fps: f64,
    vcodec: &str,
    bitrate: u64,
    created: &str,
    tracks: &[TrackInfo],
    audio_summary: &[String],
    sub_count: usize,
    chapters: &[(f64, String)],
) -> Result<InspectorDoc, String> {
    let mut stats = Vec::new();
    if duration > 0.0 {
        stats.push(InspectorStat {
            label: "Length".into(),
            value: reader::length_text(duration),
        });
    }
    if w > 0 && h > 0 {
        let res = reader::resolution_name(w, h);
        stats.push(InspectorStat {
            label: "Resolution".into(),
            value: if res.is_empty() {
                format!("{w} × {h}")
            } else {
                res.into()
            },
        });
    }
    if fps > 0.5 {
        let val = if (fps - fps.round()).abs() < 0.05 {
            format!("{:.0} fps", fps)
        } else {
            format!("{:.2} fps", fps)
        };
        stats.push(InspectorStat {
            label: "Frame rate".into(),
            value: val,
        });
    }

    let mut about_rows = Vec::new();
    if duration > 0.0 {
        about_rows.push(InspectorRow {
            label: "Length".into(),
            value: reader::clock(duration),
            tone: String::new(),
        });
    }
    if w > 0 && h > 0 {
        let res = reader::resolution_name(w, h);
        let val = if res.is_empty() {
            format!("{w} × {h}")
        } else {
            format!("{res} ({w} × {h})")
        };
        about_rows.push(InspectorRow {
            label: "Resolution".into(),
            value: val,
            tone: String::new(),
        });
    }
    if fps > 0.5 {
        let val = if (fps - fps.round()).abs() < 0.05 {
            format!("{:.0} fps", fps)
        } else {
            format!("{:.2} fps", fps)
        };
        about_rows.push(InspectorRow {
            label: "Frame rate".into(),
            value: val,
            tone: String::new(),
        });
    }
    if !vcodec.is_empty() {
        let mut s = vcodec.to_string();
        if bitrate > 0 {
            s.push_str(&format!(", {}", reader::bitrate_text(bitrate)));
        }
        about_rows.push(InspectorRow {
            label: "Video".into(),
            value: s,
            tone: String::new(),
        });
    }
    if !audio_summary.is_empty() {
        let mut s = audio_summary.iter().take(2).cloned().collect::<Vec<_>>().join(" · ");
        if audio_summary.len() > 2 {
            s.push_str(&format!(" · +{} more", audio_summary.len() - 2));
        }
        about_rows.push(InspectorRow {
            label: "Sound".into(),
            value: s,
            tone: String::new(),
        });
    }
    if sub_count > 0 {
        about_rows.push(InspectorRow {
            label: "Subtitles".into(),
            value: format!(
                "{sub_count} {}",
                if sub_count == 1 { "track" } else { "tracks" }
            ),
            tone: String::new(),
        });
    }
    if !created.is_empty() {
        about_rows.push(InspectorRow {
            label: "Recorded".into(),
            value: created.into(),
            tone: String::new(),
        });
    }
    about_rows.push(InspectorRow {
        label: "Size".into(),
        value: reader::human_size(size),
        tone: String::new(),
    });

    let mut cards = vec![InspectorCard {
        title: "About".into(),
        icon: "info".into(),
        tone: String::new(),
        body: String::new(),
        rows: about_rows,
        actions: Vec::new(),
    }];

    if !tracks.is_empty() {
        let rows = tracks
            .iter()
            .take(8)
            .map(|t| InspectorRow {
                label: format!("{} · {}", t.kind, t.label),
                value: t.detail.clone(),
                tone: String::new(),
            })
            .collect();
        cards.push(InspectorCard {
            title: "Tracks".into(),
            icon: "subtitles".into(),
            tone: String::new(),
            body: String::new(),
            rows,
            actions: Vec::new(),
        });
    }

    if !chapters.is_empty() {
        let rows = chapters
            .iter()
            .take(12)
            .map(|(at, title)| InspectorRow {
                label: if *at <= 0.0 {
                    "0:00".into()
                } else {
                    reader::clock(*at)
                },
                value: title.clone(),
                tone: String::new(),
            })
            .collect();
        cards.push(InspectorCard {
            title: "Chapters".into(),
            icon: "bookmarks".into(),
            tone: String::new(),
            body: String::new(),
            rows,
            actions: Vec::new(),
        });
    }

    let mut sub_parts = Vec::new();
    if duration > 0.0 {
        sub_parts.push(reader::length_text(duration));
    }
    if w > 0 && h > 0 {
        let res = reader::resolution_name(w, h);
        sub_parts.push(if res.is_empty() {
            format!("{w}×{h}")
        } else {
            res.into()
        });
    }
    if !vcodec.is_empty() {
        sub_parts.push(vcodec.into());
    }

    Ok(InspectorDoc {
        format: container.into(),
        subtitle: sub_parts.join(" · "),
        stats,
        cards,
        actions: Vec::new(),
    })
}
