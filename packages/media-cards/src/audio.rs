//! Audio metadata inspector via `lofty` (ID3v1/v2, Vorbis, FLAC, Ogg, Opus, MP4, WAV, AIFF, APE).
use lofty::config::ParseOptions;
use lofty::file::{AudioFile, FileType, TaggedFileExt};
use lofty::probe::Probe;
use lofty::tag::{Accessor, ItemKey, TagType};

use crate::exports::stillwater::plugin::archive_provider::{
    InspectorCard, InspectorDoc, InspectorRow, InspectorStat,
};
use crate::reader::{self, HandleReader};

fn format_info(ft: FileType) -> (&'static str, &'static str, bool) {
    match ft {
        FileType::Mpeg => ("MP3 audio", "MP3", false),
        FileType::Flac => ("FLAC audio", "FLAC", true),
        FileType::Opus => ("Opus audio", "Opus", false),
        FileType::Vorbis => ("Ogg Vorbis audio", "Vorbis", false),
        FileType::Mp4 => ("M4A audio", "AAC/ALAC", false),
        FileType::Wav => ("WAV audio", "PCM", true),
        FileType::Aiff => ("AIFF audio", "PCM", true),
        FileType::Ape => ("Monkey's Audio", "APE", true),
        FileType::WavPack => ("WavPack audio", "WavPack", true),
        FileType::Speex => ("Speex audio", "Speex", false),
        FileType::Mpc => ("Musepack audio", "MPC", false),
        _ => ("Audio file", "", false),
    }
}

fn tag_format_name(tt: TagType) -> &'static str {
    match tt {
        TagType::Id3v2 => "ID3v2",
        TagType::Id3v1 => "ID3v1",
        TagType::VorbisComments => "Vorbis comments",
        TagType::Mp4Ilst => "MP4 tags",
        TagType::Ape => "APE tags",
        TagType::RiffInfo => "RIFF INFO",
        TagType::AiffText => "AIFF text",
        _ => "",
    }
}

pub fn inspect(handle: u32, size: u64, _name: &str) -> Result<InspectorDoc, String> {
    let reader_io = HandleReader::new(handle, size);
    let opts = ParseOptions::new().read_cover_art(true).read_tags(true).read_properties(true);
    let tagged = Probe::new(reader_io)
        .guess_file_type()
        .map_err(|e| format!("fallback:audio probe failed: {e}"))?
        .options(opts)
        .read()
        .map_err(|e| format!("fallback:audio read failed: {e}"))?;

    let ft = tagged.file_type();
    let (format_label, codec, lossless) = format_info(ft);
    let props = tagged.properties();
    let duration = props.duration().as_secs_f64();
    let bitrate_bps = props.overall_bitrate().or_else(|| props.audio_bitrate()).unwrap_or(0) as u64 * 1000;
    let sample_rate = props.sample_rate().unwrap_or(0);
    let bit_depth = props.bit_depth().unwrap_or(0);
    let channels = props.channels().unwrap_or(0) as u32;

    let tag = tagged.primary_tag().or_else(|| tagged.first_tag());
    let tag_fmt = tag.map(|t| tag_format_name(t.tag_type())).unwrap_or("");
    let covers = tag.map(|t| t.picture_count()).unwrap_or(0);

    let mut stats = Vec::new();
    if duration > 0.0 {
        stats.push(InspectorStat {
            label: "Duration".into(),
            value: reader::clock(duration),
        });
    }
    if sample_rate > 0 {
        let khz = if sample_rate % 1000 == 0 {
            format!("{} kHz", sample_rate / 1000)
        } else {
            format!("{:.1} kHz", sample_rate as f64 / 1000.0)
        };
        stats.push(InspectorStat {
            label: "Sample rate".into(),
            value: khz,
        });
    }
    if bitrate_bps > 0 {
        stats.push(InspectorStat {
            label: "Bit rate".into(),
            value: reader::bitrate_text(bitrate_bps),
        });
    }

    let mut about_rows = Vec::new();
    if duration > 0.0 {
        about_rows.push(InspectorRow {
            label: "Duration".into(),
            value: reader::clock(duration),
            tone: String::new(),
        });
    }
    if !codec.is_empty() {
        let mut s = codec.to_string();
        if lossless {
            s.push_str(" (lossless)");
        }
        about_rows.push(InspectorRow {
            label: "Codec".into(),
            value: s,
            tone: String::new(),
        });
    }
    if sample_rate > 0 || bit_depth > 0 {
        let mut parts = Vec::new();
        if bit_depth > 0 {
            parts.push(format!("{bit_depth}-bit"));
        }
        if sample_rate > 0 {
            if sample_rate % 1000 == 0 {
                parts.push(format!("{} kHz", sample_rate / 1000));
            } else {
                parts.push(format!("{:.1} kHz", sample_rate as f64 / 1000.0));
            }
        }
        let ch = reader::channels_text(channels);
        if !ch.is_empty() {
            parts.push(ch.into());
        }
        about_rows.push(InspectorRow {
            label: "Quality".into(),
            value: parts.join(", "),
            tone: String::new(),
        });
    }
    if bitrate_bps > 0 {
        about_rows.push(InspectorRow {
            label: "Bit rate".into(),
            value: reader::bitrate_text(bitrate_bps),
            tone: String::new(),
        });
    }
    about_rows.push(InspectorRow {
        label: "Size".into(),
        value: reader::human_size(size),
        tone: String::new(),
    });
    if !tag_fmt.is_empty() {
        about_rows.push(InspectorRow {
            label: "Tags".into(),
            value: tag_fmt.into(),
            tone: String::new(),
        });
    }
    if covers > 0 {
        about_rows.push(InspectorRow {
            label: "Cover art".into(),
            value: if covers == 1 {
                "Embedded".into()
            } else {
                format!("{covers} embedded")
            },
            tone: String::new(),
        });
    }

    let mut track_rows = Vec::new();
    if let Some(t) = tag {
        let push_opt = |rows: &mut Vec<InspectorRow>, label: &str, v: Option<String>| {
            if let Some(s) = v {
                let s = s.trim();
                if !s.is_empty() {
                    rows.push(InspectorRow {
                        label: label.into(),
                        value: s.to_string(),
                        tone: String::new(),
                    });
                }
            }
        };
        push_opt(&mut track_rows, "Title", t.title().map(|s| s.into_owned()));
        push_opt(&mut track_rows, "Artist", t.artist().map(|s| s.into_owned()));
        push_opt(&mut track_rows, "Album", t.album().map(|s| s.into_owned()));
        push_opt(
            &mut track_rows,
            "Album artist",
            t.get_string(ItemKey::AlbumArtist).map(|s| s.to_string()),
        );
        if let Some(tr) = t.track() {
            let val = match t.track_total() {
                Some(tot) if tot > 0 => format!("{tr} of {tot}"),
                _ => tr.to_string(),
            };
            track_rows.push(InspectorRow {
                label: "Track".into(),
                value: val,
                tone: String::new(),
            });
        }
        if let Some(dc) = t.disk() {
            let val = match t.disk_total() {
                Some(tot) if tot > 0 => format!("{dc} of {tot}"),
                _ => dc.to_string(),
            };
            track_rows.push(InspectorRow {
                label: "Disc".into(),
                value: val,
                tone: String::new(),
            });
        }
        if let Some(y) = t.date().map(|d| d.year) {
            if y > 0 {
                track_rows.push(InspectorRow {
                    label: "Year".into(),
                    value: y.to_string(),
                    tone: String::new(),
                });
            }
        }
        push_opt(&mut track_rows, "Genre", t.genre().map(|s| s.into_owned()));
        push_opt(
            &mut track_rows,
            "Composer",
            t.get_string(ItemKey::Composer).map(|s| s.to_string()),
        );
        push_opt(&mut track_rows, "Comment", t.comment().map(|s| s.into_owned()));

        // ReplayGain and encoder belong in About when present.
        let rg_t = t.get_string(ItemKey::ReplayGainTrackGain);
        let rg_a = t.get_string(ItemKey::ReplayGainAlbumGain);
        if rg_t.is_some() || rg_a.is_some() {
            let mut g = Vec::new();
            if let Some(v) = rg_t {
                g.push(format!("track {v}"));
            }
            if let Some(v) = rg_a {
                g.push(format!("album {v}"));
            }
            about_rows.push(InspectorRow {
                label: "ReplayGain".into(),
                value: g.join(" · "),
                tone: String::new(),
            });
        }
        if let Some(enc) = t.get_string(ItemKey::EncoderSoftware) {
            let enc = enc.trim();
            if !enc.is_empty() && !enc.starts_with("Lavf") && !enc.starts_with("Lavc") {
                about_rows.push(InspectorRow {
                    label: "Made with".into(),
                    value: enc.to_string(),
                    tone: String::new(),
                });
            }
        }
    }

    let mut cards = vec![InspectorCard {
        title: "About".into(),
        icon: "info".into(),
        tone: String::new(),
        body: String::new(),
        rows: about_rows,
        actions: Vec::new(),
    }];

    if !track_rows.is_empty() {
        cards.push(InspectorCard {
            title: "Track".into(),
            icon: "music_note".into(),
            tone: String::new(),
            body: String::new(),
            rows: track_rows,
            actions: Vec::new(),
        });
    }

    let mut sub_parts = Vec::new();
    if duration > 0.0 {
        sub_parts.push(reader::clock(duration));
    }
    if !codec.is_empty() {
        sub_parts.push(codec.into());
    }
    if lossless {
        sub_parts.push("Lossless".into());
    }

    Ok(InspectorDoc {
        format: format_label.into(),
        subtitle: sub_parts.join(" · "),
        stats,
        cards,
        actions: Vec::new(),
    })
}
