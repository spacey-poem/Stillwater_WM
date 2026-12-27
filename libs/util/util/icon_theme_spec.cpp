#include "util/icon_theme_spec.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>

namespace stillwater::icons {

namespace {

constexpr const char *kZipAliases[]     = {"application-x-zip", "application-x-compressed-tar", "application-x-archive", "application-x-tar", "application-gzip", "application-x-bzip", "application-x-xz", nullptr};
constexpr const char *kPyAliases[]      = {"application-x-python-bytecode", nullptr};
constexpr const char *kJsAliases[]      = {"application-javascript", "application-x-javascript", nullptr};
constexpr const char *kTsAliases[]      = {"application-typescript", nullptr};
constexpr const char *kShellAliases[]   = {"application-x-shellscript", nullptr};
constexpr const char *kSqlAliases[]     = {"application-sql", nullptr};
constexpr const char *kXmlAliases[]     = {"application-xml", nullptr};
constexpr const char *kMdAliases[]      = {"text-markdown", nullptr};
constexpr const char *kPdfAliases[]     = {"application-x-pdf", nullptr};
constexpr const char *kGeoAliases[]     = {"application-x-geo+json", nullptr};
constexpr const char *kDocAliases[]     = {"application-msword", "application-vnd.openxmlformats-officedocument.wordprocessingml.document", "application-vnd.oasis.opendocument.text", nullptr};
constexpr const char *kSheetAliases[]   = {"text-csv", "application-vnd.ms-excel", "application-vnd.openxmlformats-officedocument.spreadsheetml.sheet", "application-vnd.oasis.opendocument.spreadsheet", nullptr};
constexpr const char *kPresAliases[]    = {"application-vnd.ms-powerpoint", "application-vnd.openxmlformats-officedocument.presentationml.presentation", "application-vnd.oasis.opendocument.presentation", nullptr};
constexpr const char *kExecAliases[]    = {"application-x-sharedlib", "application-x-ms-dos-executable", nullptr};
constexpr const char *kLinkAliases[]    = {"application-x-ms-shortcut", nullptr};
constexpr const char *kGenericAliases[] = {"unknown", "application-octet-stream", nullptr};

constexpr const char *kDocsFolderAliases[]  = {"folder-document", nullptr};
constexpr const char *kDlFolderAliases[]    = {"folder-downloads", nullptr};
constexpr const char *kPicFolderAliases[]   = {"folder-picture", "folder-images", "folder-image", nullptr};
constexpr const char *kMusicFolderAliases[] = {"folder-sound", nullptr};
constexpr const char *kVidFolderAliases[]   = {"folder-video", nullptr};
constexpr const char *kDeskFolderAliases[]  = {"desktop", nullptr};
constexpr const char *kHomeFolderAliases[]  = {"user-home", nullptr};
constexpr const char *kPubFolderAliases[]   = {"folder-public", nullptr};
constexpr const char *kDevFolderAliases[]   = {"folder-development", "folder-git", nullptr};
constexpr const char *kLockFolderAliases[]  = {"folder-private", nullptr};
constexpr const char *kUnlkFolderAliases[]  = {"folder-decrypted", nullptr};
constexpr const char *kFavFolderAliases[]   = {"folder-bookmark", "folder-bookmarks", nullptr};
constexpr const char *kNone[]               = {nullptr};

}  // namespace

const std::vector<FileIconStyle> &fileIconStyles() {
    static const std::vector<FileIconStyle> kStyles = {
        // Media
        {"image-x-generic",                      "image",          0x4dd0e1, 0x00838f, kNone},
        {"video-x-generic",                      "movie",          0xba68c8, 0x7b1fa2, kNone},
        {"audio-x-generic",                      "music_note",     0xff8a65, 0xd84315, kNone},
        // Code & Markup
        {"text-x-python",                        "code",           0xffd54f, 0xe68a00, kPyAliases},
        {"text-x-javascript",                    "javascript",     0xffe066, 0xd49b00, kJsAliases},
        {"text-x-typescript",                    "code",           0x64b5f6, 0x1565c0, kTsAliases},
        {"text-x-c",                             "code",           0x7986cb, 0x303f9f, kNone},
        {"text-x-c++",                           "code",           0x7986cb, 0x283593, kNone},
        {"text-x-c++hdr",                        "code",           0x9575cd, 0x512da8, kNone},
        {"text-x-rust",                          "code",           0xff8a65, 0xbf360c, kNone},
        {"text-x-sql",                           "database",       0x9575cd, 0x4527a0, kSqlAliases},
        {"application-database",                 "database",       0x9575cd, 0x4527a0, kNone},
        {"text-xml",                             "code",           0xffb74d, 0xef6c00, kXmlAliases},
        {"text-html",                            "html",           0xff8a65, 0xe64a19, kNone},
        {"text-css",                             "css",            0x4fc3f7, 0x0277bd, kNone},
        {"text-x-script",                        "terminal",       0x81c784, 0x2e7d32, kShellAliases},
        {"text-x-cmake",                         "settings",       0x4db6ac, 0x00695c, kNone},
        {"application-json",                     "data_object",    0x4dd0e1, 0x00838f, kNone},
        // Geo / Maps (distinct teal-to-ocean palette)
        {"application-geo+json",                 "map",            0x45c5b5, 0x0069bc, kGeoAliases},
        {"application-geo+xml",                  "map",            0x45c5b5, 0x0069bc, kNone},
        {"application-vnd.google-earth.kml+xml", "public",         0x45c5b5, 0x0069bc, kNone},
        // Documents & Office
        {"application-pdf",                      "picture_as_pdf", 0xef5350, 0xb71c1c, kPdfAliases},
        {"text-x-markdown",                      "article",        0xcfd8dc, 0x78909c, kMdAliases},
        {"text-plain",                           "description",    0xb5bdc2, 0x758b9a, kNone},
        {"x-office-document",                    "description",    0x64b5f6, 0x1565c0, kDocAliases},
        {"x-office-spreadsheet",                 "table_chart",    0x81c784, 0x2e7d32, kSheetAliases},
        {"x-office-presentation",                "slideshow",      0xffb74d, 0xe65100, kPresAliases},
        // Archives
        {"application-zip",                      "folder_zip",     0x4cd98a, 0x0e8c4c, kZipAliases},
        {"package-x-generic",                    "folder_zip",     0x4cd98a, 0x0e8c4c, kNone},
        {"application-7zip",                     "folder_zip",     0x4cd98a, 0x0e8c4c, kNone},
        // Fonts & Executables
        {"font-x-generic",                       "font_download",  0xf06292, 0xad1457, kNone},
        {"application-x-executable",             "terminal",       0x6fd0e1, 0x1f7a8c, kExecAliases},
        // Links to elsewhere (.url, .lnk)
        {"application-x-mswinurl",               "link",           0x64b5f6, 0x1565c0, kLinkAliases},
        // Unknown / Generic
        {"text-x-generic",                       "draft",          0xb5bdc2, 0x758b9a, kGenericAliases},
    };
    return kStyles;
}

const std::vector<FolderIconStyle> &folderIconStyles() {
    static const std::vector<FolderIconStyle> kFolders = {
        {"folder-documents",   "description",     kDocsFolderAliases},
        {"folder-download",    "download",        kDlFolderAliases},
        {"folder-pictures",    "image",           kPicFolderAliases},
        {"folder-music",       "music_note",      kMusicFolderAliases},
        {"folder-videos",      "movie",           kVidFolderAliases},
        {"user-desktop",       "desktop_windows", kDeskFolderAliases},
        {"folder-home",        "home",            kHomeFolderAliases},
        {"folder-publicshare", "folder_shared",   kPubFolderAliases},
        {"folder-templates",   "file_copy",       kNone},
        {"folder-projects",    "code",            kDevFolderAliases},
        {"folder-games",       "sports_esports",  kNone},
        {"folder-books",       "menu_book",       kNone},
        {"folder-locked",      "lock",            kLockFolderAliases},
        {"folder-unlocked",    "lock_open",       kUnlkFolderAliases},
        {"folder-cloud",       "cloud",           kNone},
        {"folder-backup",      "backup",          kNone},
        {"folder-recent",      "schedule",        kNone},
        {"folder-favorites",   "star",            kFavFolderAliases},
    };
    return kFolders;
}

const FileIconStyle *findFileIconStyle(const std::string &name) {
    static const auto byName = []() {
        std::unordered_map<std::string, const FileIconStyle *> m;
        for (const auto &s : fileIconStyles()) {
            m[s.name] = &s;
            if (s.aliases) {
                for (const char *const *a = s.aliases; *a; ++a) m[*a] = &s;
            }
        }
        return m;
    }();
    if (auto it = byName.find(name); it != byName.end()) return it->second;

    // shared-mime-info's generic icon for .url and .lnk. Not an alias: those go into the session's icon
    // theme too, where this name is the small arrow other programs put on symbolic links.
    if (name == "emblem-symbolic-link")  return byName.at("application-x-mswinurl");
    if (name.rfind("image-", 0) == 0)    return byName.at("image-x-generic");
    if (name.rfind("video-", 0) == 0)    return byName.at("video-x-generic");
    if (name.rfind("audio-", 0) == 0)    return byName.at("audio-x-generic");
    if (name.rfind("font-", 0) == 0)     return byName.at("font-x-generic");
    if (name.rfind("x-office-", 0) == 0) return byName.at("x-office-document");
    if (name.rfind("package-", 0) == 0)  return byName.at("package-x-generic");
    if (name.rfind("text-", 0) == 0 || name.rfind("application-", 0) == 0) {
        return byName.at("text-x-generic");
    }
    return nullptr;
}

const char *findFolderOverlayGlyph(const std::string &name) {
    static const auto byName = []() {
        std::unordered_map<std::string, const char *> m;
        for (const auto &f : folderIconStyles()) {
            m[f.name] = f.glyph;
            if (f.aliases) {
                for (const char *const *a = f.aliases; *a; ++a) m[*a] = f.glyph;
            }
        }
        return m;
    }();
    auto it = byName.find(name);
    return it != byName.end() ? it->second : nullptr;
}

const char *folderIconFor(const std::string &dirName) {
    if (dirName == "Documents") return "folder-documents";
    if (dirName == "Downloads") return "folder-download";
    if (dirName == "Pictures") return "folder-pictures";
    if (dirName == "Music") return "folder-music";
    if (dirName == "Videos") return "folder-videos";
    if (dirName == "Desktop") return "user-desktop";
    return "folder";
}

const char *trashIconFor(size_t items) {
    if (items == 0) return "stillwater-trash-empty";
    if (items < 3) return "stillwater-trash-two";
    if (items <= 15) return "stillwater-trash-some";
    return "stillwater-trash-full";
}

namespace {

// One colour, lightness kept, moved to blue: the darker the colour the deeper the blue, the
// lighter the more it leans to cyan (the old Files icon's #1075f6 -> #12c5ff).
void tintBlue(float &r, float &g, float &b) {
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b});
    const float l = (mx + mn) / 2.f;
    const float h = std::clamp(214.f - 40.f * (l - 0.4f), 196.f, 218.f) / 360.f;
    const float s = 0.88f;
    const float q = l < 0.5f ? l * (1.f + s) : l + s - l * s, p = 2.f * l - q;
    auto hue = [&](float t) {
        t -= std::floor(t);
        if (t < 1.f / 6.f) return p + (q - p) * 6.f * t;
        if (t < 0.5f) return q;
        if (t < 2.f / 3.f) return p + (q - p) * (2.f / 3.f - t) * 6.f;
        return p;
    };
    r = hue(h + 1.f / 3.f);
    g = hue(h);
    b = hue(h - 1.f / 3.f);
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string hexOf(float r, float g, float b) {
    char buf[8];
    auto byte = [](float v) { return int(std::lround(std::clamp(v, 0.f, 1.f) * 255.f)); };
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", byte(r), byte(g), byte(b));
    return buf;
}

}  // namespace

std::string tintSvgBlue(const std::string &svg) {
    std::string out;
    out.reserve(svg.size());
    for (size_t i = 0; i < svg.size();) {
        // rgb(r,g,b)
        if (svg.compare(i, 4, "rgb(") == 0) {
            const size_t close = svg.find(')', i);
            int v[3];
            if (close != std::string::npos && std::sscanf(svg.c_str() + i + 4, "%d , %d , %d", &v[0], &v[1], &v[2]) == 3) {
                float r = v[0] / 255.f, g = v[1] / 255.f, b = v[2] / 255.f;
                tintBlue(r, g, b);
                out += hexOf(r, g, b);
                i = close + 1;
                continue;
            }
        }
        // #rrggbb or #rgb (not an url(#id): those are letters past f or follow "(")
        if (svg[i] == '#' && (i == 0 || svg[i - 1] != '(')) {
            size_t n = 0;
            while (i + 1 + n < svg.size() && hexDigit(svg[i + 1 + n]) >= 0) ++n;
            const bool ends = i + 1 + n >= svg.size() || !std::isalnum((unsigned char)svg[i + 1 + n]);
            if (ends && (n == 6 || n == 3)) {
                int c[6];
                for (size_t k = 0; k < n; ++k) c[k] = hexDigit(svg[i + 1 + k]);
                float r, g, b;
                if (n == 6) r = (c[0] * 16 + c[1]) / 255.f, g = (c[2] * 16 + c[3]) / 255.f, b = (c[4] * 16 + c[5]) / 255.f;
                else r = c[0] * 17 / 255.f, g = c[1] * 17 / 255.f, b = c[2] * 17 / 255.f;
                tintBlue(r, g, b);
                out += hexOf(r, g, b);
                i += 1 + n;
                continue;
            }
        }
        out += svg[i++];
    }
    return out;
}

}  // namespace stillwater::icons
