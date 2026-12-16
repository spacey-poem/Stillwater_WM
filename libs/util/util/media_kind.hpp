// What kind of media a file is, by its MIME type or else its extension: what the thumbnailer
// can draw (ui/thumbnail.cpp) and what the desktop marks thumbable (services/desktop_files.cpp).
// Header only, no Skia: the account agent scans the desktop with the same code.
#pragma once

#include <string>

namespace stillwater::media {

inline bool endsWithAny(const std::string &path, std::initializer_list<const char *> exts) {
    for (const char *e : exts) {
        const size_t n = std::char_traits<char>::length(e);
        if (path.size() >= n && path.compare(path.size() - n, n, e) == 0) return true;
    }
    return false;
}
inline bool isVideo(const std::string &mime, const std::string &path) {
    return mime.rfind("video/", 0) == 0 || endsWithAny(path, {".mp4", ".mkv", ".avi", ".mov", ".webm", ".flv", ".m4v", ".ogv", ".ts"});
}
inline bool isImage(const std::string &mime, const std::string &path) {
    return mime.rfind("image/", 0) == 0 ||
           endsWithAny(path, {".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", ".tiff", ".tif", ".avif", ".heic", ".heif"});
}
inline bool isPdf(const std::string &mime, const std::string &path) { return mime == "application/pdf" || endsWithAny(path, {".pdf"}); }
inline bool isAudio(const std::string &mime, const std::string &path) {
    return mime.rfind("audio/", 0) == 0 ||
           endsWithAny(path, {".mp3", ".flac", ".ogg", ".oga", ".m4a", ".aac", ".wav", ".opus", ".wma", ".aiff", ".aif", ".ape"});
}

}  // namespace stillwater::media
