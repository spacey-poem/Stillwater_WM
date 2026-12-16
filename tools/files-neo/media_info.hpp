#pragma once
// What a picture's or a video's page shows about it (doc_page.cpp, through doc::read), read off the
// window's thread. Qt-free and Skia-free, so tests run it on made-up bytes.
//
//   Picture  its size from the file's own header (PNG, JPEG, GIF, WebP, BMP), the EXIF of a JPEG or
//            TIFF-based raw (folder_survey's reader: camera, lens, exposure, GPS, orientation)
//   Video    ffprobe (-of flat): length, size, frame rate, codecs, audio and subtitle tracks (numbered
//            as mpv numbers them: aid/sid), chapters; subtitle files beside it (movie.en.srt)
//
// And where a video was left: a small list in $XDG_STATE_HOME/stillwater/files-video-positions.
#include "folder_survey.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace files::media {

struct Picture {
    int w = 0, h = 0;                // as shown (EXIF orientation applied); 0: the header didn't say
    std::string format;              // "JPEG image"
    bool animated = false;           // a GIF/WebP/PNG with more than one frame
    bool hasExif = false;
    survey::Exif exif;
};
// Header and EXIF only (reads at most a few hundred KiB).
Picture readPicture(const std::string &path);
// The size and format from the first bytes; false when it isn't one we know.
bool imageHeader(const unsigned char *p, size_t n, int *w, int *h, std::string *format, bool *animated = nullptr);

struct Track {
    int id = 0;                      // mpv's aid / sid (1-based, per kind, the file's own first)
    std::string codec, lang, title;  // lang: as written ("eng", "en")
    int channels = 0;
    bool isDefault = false, forced = false;
    std::string file;                // a subtitle file beside it
};
struct Chapter {
    double start = 0;
    std::string title;
};
struct Video {
    bool probed = false;             // ffprobe ran and said something
    double duration = 0;             // seconds
    int w = 0, h = 0;                // as shown (a phone's rotation applied)
    double fps = 0;
    std::string vcodec, container;   // "H.264", "MP4"
    int64_t bitrate = 0;             // the whole file's, bits/s
    std::string created;             // "9 Oct 2026" (creation_time)
    std::vector<Track> audio, subs;
    std::vector<Chapter> chapters;
};
// ffprobe -show_format -show_streams -show_chapters -of flat, parsed
Video parseProbe(const std::string &flat);
// ffprobe on path (10 s at most), and its subtitle files beside it
Video readVideo(const std::string &path);
// movie.mkv: movie.srt, movie.en.srt, movie.English.ass … in its folder (as tracks after the file's own)
std::vector<Track> sideSubtitles(const std::string &videoPath, int firstId);

// ── Audio ──
// The tags the page shows and edits, as text (a track "3" of "11"; the year as the file has it,
// "2024" or "2024-05-01").
struct AudioTags {
    std::string title, artist, album, albumArtist, track, trackTotal, disc, discTotal, year, genre, composer, comment;
    bool operator==(const AudioTags &) const = default;
};
constexpr int kAudioFields = 12;
std::string &audioField(AudioTags &t, int k);  // 0 title … 11 comment, in the struct's order
const std::string &audioField(const AudioTags &t, int k);
const char *audioFieldName(int k);  // "Title", "Artist", … "Track", "of" (its total) …
// The fields the album shares, that "the whole album" may copy: album, album artist, year, genre
bool audioAlbumField(int k);

struct Lyric {
    double at = -1;                  // seconds (a timed line), -1: untimed
    std::string text;
};
struct Audio {
    bool probed = false;
    double duration = 0;
    std::string codec, format;       // "MP3", "FLAC"; format: "MP3 audio", "Ogg Vorbis audio"…
    std::string tagFormat;           // "ID3v2", "Vorbis comments", "MP4 tags", "" (none we know)
    int64_t bitrate = 0;             // bits/s
    int sampleRate = 0, bits = 0, channels = 0;
    bool lossless = false;
    AudioTags tags;
    std::string gainTrack, gainAlbum;  // ReplayGain, as written ("-7.20 dB")
    std::string encoder, created;    // created: "30 Nov 2026" (creation_time, a recorder's)
    bool coverInFile = false;
    std::string coverFile;           // a picture beside it used as the cover (when none is in the file)
    std::vector<Lyric> lyrics;
    bool lyricsTimed = false;
    std::string lyricsFrom;          // "In the file", "notes.lrc, beside it"
    bool canWrite = false;           // a format whose tags we write (MP3, FLAC, Ogg, Opus, M4A)
    std::string writeWhy;            // why not
};
// ffprobe -show_format -show_streams -of flat of an audio file; ext ("mp3") names the format
Audio parseAudioProbe(const std::string &flat, const std::string &ext);
// ffprobe, the cover beside it, lyrics in it or a .lrc beside it
Audio readAudio(const std::string &path);
// The ffmpeg muxer that writes path's format with its tags ("mp3", "flac", "ogg", "opus", "mp4"), "" for none
std::string audioMuxer(const std::string &path);
// An audio file by its name (for the album's other tracks)
bool isAudioName(const std::string &name);
// cover.jpg, folder.jpg, front.jpg, AlbumArt*.jpg, "<album>.jpg" (also .png/.webp) in its folder: the path or ""
std::string coverBeside(const std::string &audioPath, const std::string &album);
// LRC: "[01:02.50]words" lines (several stamps a line, offsets); untimed text as it is
std::vector<Lyric> parseLyrics(const std::string &text, bool *timed);
// The picture in the file (its bytes, as stored), "" when it has none
std::string coverBytes(const std::string &path);
// n loudness bars, 0..1, from decoding it with ffmpeg (a few seconds at most); empty on failure
std::vector<float> waveform(const std::string &path, int n, double duration);
// Fills t from ffprobe's tag keys, whatever their spelling (TRACKNUMBER, album_artist, "3/11"…)
void tagsFromKeys(const std::vector<std::pair<std::string, std::string>> &keys, AudioTags *t, Audio *a = nullptr);

// The album's other tracks in its folder: same album, and the same album artist when both say one
struct AlbumTrack {
    std::string path;
    AudioTags tags;
    double duration = 0;
};
// All of the album's tracks in path's folder (path among them), in disc and track order; at most
// 200 audio files are looked at, none when the file has no album
std::vector<AlbumTrack> albumTracks(const std::string &path, const AudioTags &tags);

// What to give ffmpeg to change `from` into `to` (only the fields that differ; an empty one is
// removed), for the muxer audioMuxer() names
std::vector<std::string> tagArgs(const AudioTags &from, const AudioTags &to, const std::string &muxer);
// A FLAC picture block (METADATA_BLOCK_PICTURE, base64), the front cover, for Ogg and Opus
std::string pictureBlock(const std::string &bytes);

// ── Words ──
std::string languageName(const std::string &code);  // "eng"/"en" -> "English"; "" for und
std::string codecName(const std::string &ffName);   // "h264" -> "H.264", "hevc" -> "HEVC"
std::string clock(double seconds);                 // "4:12", "1:02:03"
std::string lengthText(double seconds);            // "12 min", "1 h 4 min", "45 s"
std::string exposureText(double seconds);          // "1/250 s", "2 s"
std::string fnumberText(double f);                 // "f/1.8"
std::string resolutionName(int w, int h);          // "4K", "1080p", "720p", "" for odd sizes
std::string channelsText(int channels);            // "Mono", "Stereo", "5.1"
std::string coordText(double lat, double lon);     // "38.7118° N, 9.1366° W"
std::string mapUrl(double lat, double lon);         // OpenStreetMap at that point

// ── Where a video was left ──
// 0 when it wasn't, or was watched to (near) the end.
double savedPosition(const std::string &path);
// Keeps pos for path (the newest 300); the first 15 s or the last 5 % (5 s to 2 min) removes it.
void savePosition(const std::string &path, double pos, double duration);

}  // namespace files::media
