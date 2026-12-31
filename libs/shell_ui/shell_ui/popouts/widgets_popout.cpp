#include "shell_ui/popouts/widgets_popout.hpp"
#include "ui/picture.hpp"
#include "util/account.hpp"
#include "util/fsguard.hpp"

#include "ui/draw_util.hpp"
#include "ui/kit/paint.hpp"
#include "ui/skia_gpu.hpp"
#include "util/json.hpp"
#include "util/time_format.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPictureRecorder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/core/SkStream.h"
#include "include/core/SkSurface.h"
#include "include/effects/SkImageFilters.h"
#include "include/encode/SkPngEncoder.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace stillwater::ui {

using namespace kit;

namespace {

constexpr float kW = 380.f, kH = 520.f, kHeaderH = 44.f, kPad = 12.f, kBtn = 32.f;
constexpr float kCloseTo = 0.92f;
constexpr uint64_t kCloseMs = 180;
constexpr uint32_t kEscape = 0xff1b, kReturn = 0xff0d, kKpEnter = 0xff8d, kShiftMask = 1;
constexpr uint32_t kTabBlinkMs = 500;
constexpr uint32_t kLiveRefreshMs = 400;
constexpr uint64_t kDoubleClickMs = 400;
constexpr double kDragPx = 6.0;
constexpr uint64_t kTabDragSwitchMs = 400;
const SkSamplingOptions kSampling(SkFilterMode::kLinear, SkMipmapMode::kLinear);

struct WidgetType {
    const char *id, *title, *icon, *description;
};

const WidgetType kCatalogue[] = {
    {"clipboard", "Clipboard", "content_paste",
     "Everything this app copies, plus anything dropped here — click an entry to copy it again"},
    {"shelf", "Desktop shelf", "push_pin",
     "Drop files here to list them on the desktop; removing one never touches the file"},
    {"files", "Files from this app", "folder_open",
     "Downloads, documents, pictures, screenshots and recordings this app made"},
};

const WidgetType *findCatalogue(const std::string &id) {
    for (const auto &w : kCatalogue)
        if (w.id == id) return &w;
    return nullptr;
}

std::string dataDir() {
    return stillwater::account::dataHome() + "/MyShell/TelemetryService";
}

std::string xdgUserDir(const char *envName, const char *fallbackSub) {
    const stillwater::account::Paths acct = stillwater::account::current();
    if (!acct.mirror)  // the environment is the primary's
        if (const char *v = std::getenv(envName); v && *v) return v;
    return acct.home + "/" + fallbackSub;
}

std::string widgetsFilePath() { return dataDir() + "/app_widgets.json"; }
std::string clipboardHistoryPath() { return svc::clip::historyPath(); }
std::string remoteClipboardPath() { return dataDir() + "/cloudsync-clipboard.json"; }
std::string downloadedFilesPath() { return dataDir() + "/downloaded_files.json"; }

std::string readFile(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

int64_t fileStamp(const std::string &path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return -1;
    return int64_t(st.st_mtim.tv_sec) * 1000000000LL + int64_t(st.st_mtim.tv_nsec);
}

void makeDirs(const std::string &dir) {
    if (dir.empty()) return;
    std::string cur;
    for (char c : dir) {
        if (c == '/' && !cur.empty()) ::mkdir(cur.c_str(), 0755);
        cur += c;
    }
    ::mkdir(cur.c_str(), 0755);
}

std::string dirOf(const std::string &p) {
    size_t at = p.rfind('/');
    return at == std::string::npos ? "" : p.substr(0, at);
}

std::string baseName(const std::string &p) {
    if (p.empty()) return {};
    size_t at = p.rfind('/');
    return at == std::string::npos ? p : p.substr(at + 1);
}

std::string lowerStr(std::string s) {
    for (char &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trimStr(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

std::string sanitizeFolder(const std::string &id) {
    std::string out;
    for (char c : id) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') out += c;
        else out += '_';
    }
    return out.empty() ? "Unknown" : out;
}

std::string urlToLocalPath(std::string url) {
    if (url.rfind("file://", 0) == 0) {
        url = url.substr(7);
        std::string out;
        for (size_t i = 0; i < url.size(); ++i) {
            if (url[i] == '%' && i + 2 < url.size() &&
                std::isxdigit(static_cast<unsigned char>(url[i + 1])) &&
                std::isxdigit(static_cast<unsigned char>(url[i + 2]))) {
                out += char(std::strtol(url.substr(i + 1, 2).c_str(), nullptr, 16));
                i += 2;
            } else {
                out += url[i];
            }
        }
        return out;
    }
    return url;
}

std::vector<std::string> parseUriList(std::string_view data) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : data) {
        if (c == '\r' || c == '\n') {
            if (!cur.empty() && cur[0] != '#') {
                std::string p = urlToLocalPath(cur);
                if (!p.empty() && p[0] == '/') out.push_back(p);
            }
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (!cur.empty() && cur[0] != '#') {
        std::string p = urlToLocalPath(cur);
        if (!p.empty() && p[0] == '/') out.push_back(p);
    }
    return out;
}

std::string localPathToFileUrl(std::string_view path) {
    static const char *hex = "0123456789ABCDEF";
    std::string out = "file://";
    for (unsigned char c : path) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
        else out += '%', out += hex[c >> 4], out += hex[c & 15];
    }
    return out;
}

void parseUriListAll(std::string_view data, std::vector<std::string> &fileUrls, std::vector<std::string> &otherUrls) {
    auto push = [&](std::string cur) {
        cur = trimStr(cur);
        if (cur.empty() || cur[0] == '#') return;
        if (cur.rfind("file://", 0) == 0) {
            fileUrls.push_back(cur);
        } else if (cur[0] == '/') {
            fileUrls.push_back(localPathToFileUrl(cur));
        } else if (cur.find("://") != std::string::npos) {
            otherUrls.push_back(cur);
        }
    };
    std::string cur;
    for (char c : data) {
        if (c == '\r' || c == '\n') {
            push(std::move(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    push(std::move(cur));
}

std::string readXattrComment(const std::string &path) {
    char buf[4096];
    ssize_t n = ::getxattr(path.c_str(), "user.xdg.comment", buf, sizeof(buf) - 1);
    if (n <= 0) return {};
    return std::string(buf, size_t(n));
}

bool writeXattrComment(const std::string &path, const std::string &comment) {
    if (comment.empty()) {
        int r = ::removexattr(path.c_str(), "user.xdg.comment");
        return r == 0 || errno == ENODATA;
    }
    return ::setxattr(path.c_str(), "user.xdg.comment", comment.data(), comment.size(), 0) == 0;
}

bool isThumbablePath(const std::string &mime, const std::string &p) {
    return ThumbnailCache::isImageMime(mime, p) ||
           ThumbnailCache::isVideoMime(mime, p) ||
           ThumbnailCache::isPdfMime(mime, p) ||
           ThumbnailCache::isAudioMime(mime, p);
}

std::string guessIconForPath(const std::string &p, bool isDir) {
    if (isDir) return "folder";
    std::string ext;
    size_t dot = p.rfind('.');
    if (dot != std::string::npos) ext = lowerStr(p.substr(dot + 1));
    if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" || ext == "gif" || ext == "bmp" || ext == "svg")
        return "image-x-generic";
    if (ext == "mp4" || ext == "mkv" || ext == "webm" || ext == "mov" || ext == "avi")
        return "video-x-generic";
    if (ext == "mp3" || ext == "ogg" || ext == "flac" || ext == "wav" || ext == "m4a" || ext == "aac" || ext == "opus" || ext == "wma")
        return "audio-x-generic";
    if (ext == "pdf") return "application-pdf";
    if (ext == "zip" || ext == "tar" || ext == "gz" || ext == "xz" || ext == "7z" || ext == "zst")
        return "package-x-generic";
    if (ext == "md" || ext == "txt" || ext == "log" || ext == "json" || ext == "cpp" || ext == "hpp" || ext == "qml" || ext == "rs")
        return "text-x-generic";
    return "text-x-generic";
}

std::string guessMimeForPath(const std::string &p) {
    std::string ext;
    size_t dot = p.rfind('.');
    if (dot != std::string::npos) ext = lowerStr(p.substr(dot + 1));
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "webp") return "image/webp";
    if (ext == "gif") return "image/gif";
    if (ext == "svg") return "image/svg+xml";
    if (ext == "bmp") return "image/bmp";
    if (ext == "mp4" || ext == "m4v") return "video/mp4";
    if (ext == "mkv") return "video/x-matroska";
    if (ext == "webm") return "video/webm";
    if (ext == "mov") return "video/quicktime";
    if (ext == "avi") return "video/x-msvideo";
    if (ext == "pdf") return "application/pdf";
    if (ext == "mp3") return "audio/mpeg";
    if (ext == "flac") return "audio/flac";
    if (ext == "wav") return "audio/wav";
    if (ext == "ogg" || ext == "oga") return "audio/ogg";
    if (ext == "m4a") return "audio/mp4";
    if (ext == "aac") return "audio/aac";
    if (ext == "opus") return "audio/opus";
    if (ext == "wma") return "audio/x-ms-wma";
    return {};
}

// ClipboardTab.qml's copiedAt(ms): "14:32" today, "yesterday 14:32", "3 Sep 14:32", else "3 Sep 2025 14:32".
std::string copiedAt(int64_t ms) {
    if (ms <= 0) return {};
    time_t t = time_t(ms > 100000000000LL ? ms / 1000 : ms);
    time_t now = std::time(nullptr);
    struct tm d{}, cur{};
    stillwater::timefmt::localTimeOf(t, d);
    stillwater::timefmt::localTimeOf(now, cur);

    const std::string clockStr = stillwater::timefmt::formatTm(d, stillwater::timefmt::is12Hour());

    if (d.tm_year == cur.tm_year && d.tm_yday == cur.tm_yday) return clockStr;

    time_t yest = now - 86400;
    struct tm yd{};
    stillwater::timefmt::localTimeOf(yest, yd);
    if (d.tm_year == yd.tm_year && d.tm_yday == yd.tm_yday) return std::string("yesterday ") + clockStr;

    static const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const char *mon = (d.tm_mon >= 0 && d.tm_mon < 12) ? kMonths[d.tm_mon] : "";
    char out[64];
    if (d.tm_year == cur.tm_year) std::snprintf(out, sizeof(out), "%d %s %s", d.tm_mday, mon, clockStr.c_str());
    else std::snprintf(out, sizeof(out), "%d %s %d %s", d.tm_mday, mon, d.tm_year + 1900, clockStr.c_str());
    return out;
}

// AppWidgetsPopout.qml's ago(ms)
std::string timeAgo(int64_t ms) {
    if (ms <= 0) return {};
    const int64_t tMs = (ms < 100000000000LL) ? ms * 1000 : ms;
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const int64_t s = (nowMs - tMs) / 1000;
    if (s < 60) return "just now";
    if (s < 3600) return std::to_string(s / 60) + " min ago";
    if (s < 86400) return std::to_string(s / 3600) + " h ago";
    time_t tt = time_t(tMs / 1000);
    struct tm d{};
    ::localtime_r(&tt, &d);
    static const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    char out[32];
    std::snprintf(out, sizeof(out), "%d %s", d.tm_mday, (d.tm_mon >= 0 && d.tm_mon < 12) ? kMonths[d.tm_mon] : "");
    return out;
}

std::string formatBytes(int64_t b) {
    if (b < 1024) return std::to_string(b) + " B";
    char buf[32];
    if (b < 1024 * 1024) std::snprintf(buf, sizeof(buf), "%.1f KB", double(b) / 1024.0);
    else std::snprintf(buf, sizeof(buf), "%.1f MB", double(b) / (1024.0 * 1024.0));
    return buf;
}

std::string elidedMiddle(Ui &ui, const std::string &s, Font f, float maxW) {
    if (textWidth(ui, s, f) <= maxW) return s;
    std::vector<size_t> cps;
    for (size_t i = 0; i < s.size();) {
        cps.push_back(i);
        unsigned char c = static_cast<unsigned char>(s[i]);
        i += (c < 0x80) ? 1 : (c < 0xe0) ? 2 : (c < 0xf0) ? 3 : 4;
    }
    const size_t n = cps.size();
    for (size_t keep = n > 1 ? n - 1 : 0; keep > 0; --keep) {
        const size_t left = (keep + 1) / 2, right = keep / 2;
        const std::string t = s.substr(0, cps[left]) + "…" + (right > 0 ? s.substr(cps[n - right]) : std::string());
        if (textWidth(ui, t, f) <= maxW) return t;
    }
    return "…";
}

SkRect aspectFillCrop(const SkRect &src, const SkRect &dst) {
    if (src.isEmpty() || dst.isEmpty()) return src;
    float sa = src.width() / src.height(), da = dst.width() / dst.height();
    if (sa > da) {
        float w = src.height() * da, dx = (src.width() - w) * 0.5f;
        return SkRect::MakeXYWH(src.x() + dx, src.y(), w, src.height());
    }
    float h = src.width() / da, dy = (src.height() - h) * 0.5f;
    return SkRect::MakeXYWH(src.x(), src.y() + dy, src.width(), h);
}

SkRect aspectFitDest(const SkRect &src, const SkRect &dst) {
    if (src.isEmpty() || dst.isEmpty()) return dst;
    float s = std::min(dst.width() / src.width(), dst.height() / src.height());
    float w = src.width() * s, h = src.height() * s;
    return SkRect::MakeXYWH(dst.x() + (dst.width() - w) * 0.5f, dst.y() + (dst.height() - h) * 0.5f, w, h);
}

int64_t parseIsoTimeMs(const std::string &iso) {
    if (iso.size() < 19) return 0;
    struct tm tm{};
    if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d",
                    &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
                    &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6) return 0;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_isdst = -1;
    time_t t = ::mktime(&tm);
    return t > 0 ? int64_t(t) * 1000 : 0;
}

// Subtle elevation shadow for floating menus and comment dialog.
void drawOverlayShadow(Ui &ui, Box b, float radius, float alpha = 0.25f) {
    SkPaint p;
    p.setAntiAlias(true);
    p.setColor4f({0, 0, 0, 0});
    p.setImageFilter(SkImageFilters::DropShadowOnly(0.f, 4.f, 10.f, 10.f,
        SkColorSetARGB(uint8_t(alpha * 255.f), 0, 0, 0), nullptr));
    ui.canvas()->drawRRect(SkRRect::MakeRectXY(b.sk(), radius, radius), p);
}

}  // namespace

WidgetsPopout::WidgetsPopout(const Host &host, Gpu &gpu, IconPath iconPath)
    : host_(host), gpu_(gpu), icons_(host, gpu, std::move(iconPath)), heroSheet_(host) {}

WidgetsPopout::~WidgetsPopout() {
    if (dnd_) dnd_->forget(this);
    if (blinkTimer_) host_.timerCancel(blinkTimer_);
    if (refreshTimer_) host_.timerCancel(refreshTimer_);
    if (closeTimer_) host_.timerCancel(closeTimer_);
    destroyNode();
}

void WidgetsPopout::destroyNode() {
    if (!canvas_) return;
    if (dnd_) dnd_->target(canvas_, nullptr);
    gpu_.forget(canvas_);
    host_.nodeDestroy(canvas_);
    canvas_ = 0;
    placed_ = false;
    closing_ = false;
    heroSheet_.reset();
}

void WidgetsPopout::damageAll() {
    if (canvas_ && placed_) host_.canvasDamage(canvas_);
}

ms_rect WidgetsPopout::box() const {
    if (!open_ && !canvas_) return {};
    return {int32_t(x_), int32_t(y_), int32_t(kW), int32_t(kH)};
}

void WidgetsPopout::moveTo(float x, float y) {
    const int32_t maxW = cfg_.screenWidth > 0 ? cfg_.screenWidth : 1920;
    const int32_t maxH = cfg_.screenHeight > 0 ? cfg_.screenHeight : 1080;
    x = std::clamp(x, 0.f, std::max(0.f, float(maxW) - kW));
    y = std::clamp(y, 0.f, std::max(0.f, float(maxH) - kH));
    x_ = std::round(x);
    y_ = std::round(y);
    if (canvas_) {
        if (heroSheet_.live()) hero::release(host_, canvas_), heroSheet_.reset();
        host_.nodeSet(canvas_, Node().rect(int32_t(x_), int32_t(y_), int32_t(kW), int32_t(kH)).instant());
    }
}

void WidgetsPopout::spawn(const hero::Launch &l) {
    const int32_t sw = cfg_.screenWidth > 0 ? cfg_.screenWidth : 1920;
    const int32_t sh = cfg_.screenHeight > 0 ? cfg_.screenHeight : 1080;

    // Under the bar centred on the button (above it when the button is low on the screen);
    // beside the islands, its bottom on the button's; no button: the screen's middle.
    const bool has = frame::hasOrigin(l);
    float ux = (sw - kW) * 0.5f, uy = (sh - kH) * 0.5f, by = uy;
    if (has) {
        ux = float(l.origin.x) + float(l.origin.w) * 0.5f - kW * 0.5f;
        uy = l.origin.y < sh * 0.5f ? float(l.origin.y + l.origin.h + 8) : float(l.origin.y) - kH - 8.f;
        by = float(l.origin.y) - kH + float(l.origin.h);
    }
    const ms_rect r = frame::cardPlace(cfg_, kW, kH, l, ux, uy, by);
    x_ = float(r.x), y_ = float(r.y);

    canvas_ = host_.nodeCreate(MS_NODE_CANVAS);
    if (!canvas_) return;
    host_.nodeSet(canvas_, frame::cardNode(cfg_, r, material_));
    host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))),
                     int32_t(std::round(kH * float(cfg_.scale))), false);
    placed_ = true;
    if (dnd_) dnd_->target(canvas_, this);
    damageAll();

    launch_ = l;
    poured_ = false;
    if (pours) {
        host_.nodeSet(canvas_, Node().opacity(0.f).instant());
        ownFill_ = false;
        if (pours(true)) {
            poured_ = true;
            return;
        }
        host_.nodeSet(canvas_, Node().opacity(1.f).instant());
    }
    hero::Spec spec = frame::cardSpec(cfg_, r, true);
    ownFill_ = spec.water.on;
    if (ownFill_) spec.fill[3] = 0.f;
    damageAll();
    heroSheet_.open(canvas_, spec, l);
}

void WidgetsPopout::landed() {
    if (!poured_ || !canvas_) return;
    poured_ = false;
    host_.nodeSet(canvas_, Node().opacity(1.f).instant());  // as the flight's last frame
}

sk_sp<SkPicture> WidgetsPopout::picture() {
    SkPictureRecorder rec;
    SkCanvas *c = rec.beginRecording(kW, kH);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kW, kH);
    draw();
    ui_.end();
    last_ = rec.finishRecordingAsPicture();
    return last_;
}

void WidgetsPopout::syncLiveFiles() {
    bool changed = false;
    if (const int64_t ws = fileStamp(widgetsFilePath()); ws != widgetsStamp_) loadWidgetsConfig(), changed = true;
    if (const int64_t cs = fileStamp(clipboardHistoryPath()); cs != clipStamp_) loadClipboard(), changed = true;
    if (const int64_t rs = fileStamp(remoteClipboardPath()); rs != remoteClipStamp_) loadRemoteClipboard(), changed = true;
    if (const int64_t ss = fileStamp(svc::DesktopFiles::shelfFile()); ss != shelfStamp_) loadShelfFromDisk(), changed = true;
    if (changed && open_) damageAll();
}

void WidgetsPopout::onClipboardOwner() {
    if (open_) syncLiveFiles();
}

void WidgetsPopout::open(const hero::Launch &l) {
    if (open_) return;
    if (canvas_) destroyNode();
    if (closeTimer_) host_.timerCancel(closeTimer_), closeTimer_ = 0;
    if (blinkTimer_) host_.timerCancel(blinkTimer_), blinkTimer_ = 0;
    if (refreshTimer_) host_.timerCancel(refreshTimer_), refreshTimer_ = 0;
    open_ = true;
    focused_ = true;
    moving_ = grabbed_ = false;
    addMenuOpen_ = false;
    menuOpen_ = false;
    commentEditorOpen_ = false;
    clipRemote_ = false;
    rowPress_ = {};
    ui_.reset();

    loadWidgetsConfig();
    const auto wlist = widgetsForApp(appId_);
    if (!wlist.empty()) {
        auto it = lastTab_.find(appId_);
        if (it != lastTab_.end() && std::find(wlist.begin(), wlist.end(), it->second) != wlist.end()) {
            currentWidget_ = it->second;
        } else {
            currentWidget_ = wlist.front();
        }
    } else {
        currentWidget_.clear();
    }

    loadClipboard();
    loadRemoteClipboard();
    loadShelfFromDisk();
    loadFiles();
    refreshTimer_ = host_.timerStart(kLiveRefreshMs, true);
    spawn(l);
    ui_.pointerMove(px_ - x_, py_ - y_);
}

void WidgetsPopout::close() {
    if (!open_) return;
    open_ = false;
    focused_ = false;
    moving_ = false;
    addMenuOpen_ = false;
    menuOpen_ = false;
    commentEditorOpen_ = false;
    if (blinkTimer_) host_.timerCancel(blinkTimer_), blinkTimer_ = 0;
    if (refreshTimer_) host_.timerCancel(refreshTimer_), refreshTimer_ = 0;
    if (grabbed_) host_.pointerGrabEnd(), grabbed_ = false;
    ui_.pointerLeave();
    if (!canvas_) return;
    if (dnd_) dnd_->target(canvas_, nullptr);
    closing_ = true;
    // Poured back by the bar in force: its last picture goes with the bar's flight, the card at once.
    if (pours) {
        picture();
        if (pours(false)) {
            destroyNode();
            return;
        }
    }
    poured_ = false;
    // Back into the bar it broke out of (settled() then lets the node go), where it can.
    hero::Spec back = frame::cardSpec(cfg_, {int32_t(x_), int32_t(y_), int32_t(kW), int32_t(kH)}, true);
    if (ownFill_) back.fill[3] = 0.f;
    if (heroSheet_.breakClose(canvas_, back)) {
        host_.nodeSet(canvas_, Node().catchPointer(false).instant());
        closeTimer_ = host_.timerStart(3000, false);  // (gone by then if the rest never comes)
        return;
    }
    if (heroSheet_.live()) hero::release(host_, canvas_), heroSheet_.reset();
    const float w = kW * kCloseTo, h = kH * kCloseTo;
    const int32_t cx = int32_t(std::round(x_ + (kW - w) / 2.f));
    const int32_t cy = int32_t(std::round(y_ + (kH - h) / 2.f));
    host_.nodeSet(canvas_, Node().screen().rect(cx, cy, int32_t(std::round(w)), int32_t(std::round(h)))
                               .opacity(0.f).catchPointer(false).curve(MS_CURVE_WINDOW_OPEN));
    closeAt_ = host_.timeMs() + kCloseMs;
    closeTimer_ = host_.timerStart(uint32_t(kCloseMs + 120), false);
}

void WidgetsPopout::request(const hero::Launch &l, const std::string &tab) {
    if (!open_) {
        open(l);
    }
    if (!tab.empty()) {
        const auto wlist = widgetsForApp(appId_);
        if (std::find(wlist.begin(), wlist.end(), tab) == wlist.end() && findCatalogue(tab)) {
            addWidget(tab);
        }
        selectTab(tab);
    }
}

void WidgetsPopout::update(const WidgetsConfig &cfg) {
    const bool changed = !(cfg == cfg_);
    const bool rescaled = cfg.scale != cfg_.scale;
    const bool themed = !(cfg.theme == cfg_.theme);
    cfg_ = cfg;
    if (open_) syncLiveFiles();
    if (!open_ || !changed) return;
    if (themed && heroSheet_.live() && !ownFill_) {
        float fill[4];
        hero::barFill(cfg_.theme, fill);
        heroSheet_.setFill(fill);
    }
    if (rescaled && canvas_) {
        host_.canvasSize(canvas_, int32_t(std::round(kW * float(cfg_.scale))),
                         int32_t(std::round(kH * float(cfg_.scale))), false);
    }
    damageAll();
}

void WidgetsPopout::setGlass(uint32_t material) {
    if (!open_ && material_ == MS_MATERIAL_LIVE && material == MS_MATERIAL_DESKTOP) return;
    if (material == material_) return;
    material_ = material;
    if (canvas_) host_.nodeSet(canvas_, Node().material(material_));
}

void WidgetsPopout::setApp(const std::string &appId, const std::string &appName, const std::string &iconName) {
    if (appId == appId_ && appName == appName_ && iconName == appIcon_) return;
    appId_ = appId;
    appName_ = appName.empty() ? (appId.empty() ? "Desktop" : appId) : appName;
    appIcon_ = iconName.empty() ? (appId.empty() ? "user-desktop" : appId) : iconName;

    addMenuOpen_ = false;
    menuOpen_ = false;

    const auto wlist = widgetsForApp(appId_);
    if (!wlist.empty()) {
        auto it = lastTab_.find(appId_);
        if (it != lastTab_.end() && std::find(wlist.begin(), wlist.end(), it->second) != wlist.end()) {
            currentWidget_ = it->second;
        } else if (std::find(wlist.begin(), wlist.end(), currentWidget_) == wlist.end()) {
            currentWidget_ = wlist.front();
        }
    } else {
        currentWidget_.clear();
    }

    if (open_) {
        loadFiles();
        damageAll();
    }
}

void WidgetsPopout::setShelfEntries(const std::vector<svc::ShelfEntry> &shelf) {
    if (shelf == shelf_) return;
    shelf_ = shelf;
    shelfStamp_ = fileStamp(svc::DesktopFiles::shelfFile());
    if (open_) damageAll();
}

std::string WidgetsPopout::appNameFor(const std::string &appId) const {
    if (appId.empty()) return "Desktop";
    if (appResolver_) {
        std::string n, ic;
        appResolver_(appId, n, ic);
        if (!n.empty()) return n;
    }
    return appId;
}

std::string WidgetsPopout::appIconFor(const std::string &appId) const {
    if (appId.empty()) return "user-desktop";
    if (appResolver_) {
        std::string n, ic;
        appResolver_(appId, n, ic);
        if (!ic.empty()) return ic;
    }
    return appId;
}

sk_sp<SkImage> WidgetsPopout::mimeIconImage(const std::string &nameOrPath) {
    if (nameOrPath.empty()) return nullptr;
    auto it = mimeIcons_.find(nameOrPath);
    if (it != mimeIcons_.end()) return it->second;
    if (mimeBudget_ <= 0) {
        ui_.wake();
        return nullptr;
    }
    --mimeBudget_;
    sk_sp<SkImage> img;
    if (nameOrPath[0] == '/') {
        img = thumbs_.loadIconOrImage(nameOrPath, 64);
    }
    if (!img) {
        SkBitmap bm;
        bm.allocPixels(SkImageInfo::Make(64, 64, kRGBA_8888_SkColorType, kPremul_SkAlphaType));
        if (host_.iconRgba(nameOrPath, 64, static_cast<uint8_t *>(bm.getPixels()))) {
            img = bm.asImage();
        }
    }
    mimeIcons_[nameOrPath] = img;
    return img;
}

sk_sp<SkImage> WidgetsPopout::clipImage(const std::string &path) {
    if (path.empty()) return nullptr;
    auto it = clipImages_.find(path);
    if (it != clipImages_.end()) return it->second;
    sk_sp<SkImage> img = picture::ofFile(path, {.most = 1024});
    if (clipImages_.size() > 64) clipImages_.clear();
    clipImages_[path] = img;
    return img;
}

// ── Persistence ──────────────────────────────────────────────────────────────

void WidgetsPopout::loadWidgetsConfig() {
    appWidgets_.clear();
    const std::string path = widgetsFilePath();
    widgetsStamp_ = fileStamp(path);
    const std::string text = readFile(path);
    if (text.empty()) return;
    const json::Value v = json::parse(text);
    const json::Value *apps = v.get("apps");
    if (!apps || !apps->isObject()) return;
    for (const auto &[appId, arr] : apps->o) {
        if (!arr.isArray()) continue;
        std::vector<std::string> list;
        for (const auto &item : arr.a) {
            if (item.kind == json::Value::String && findCatalogue(item.s)) {
                if (std::find(list.begin(), list.end(), item.s) == list.end()) list.push_back(item.s);
            }
        }
        appWidgets_[appId] = std::move(list);
    }
}

void WidgetsPopout::saveWidgetsConfig() {
    std::string o = "{\n    \"apps\": {\n";
    size_t ai = 0;
    for (const auto &[appId, list] : appWidgets_) {
        o += "        " + json::quote(appId) + ": [\n";
        for (size_t wi = 0; wi < list.size(); ++wi) {
            o += "            " + json::quote(list[wi]) + (wi + 1 < list.size() ? ",\n" : "\n");
        }
        o += "        ]";
        o += (ai + 1 < appWidgets_.size() ? ",\n" : "\n");
        ++ai;
    }
    o += "    }\n}\n";
    const std::string path = widgetsFilePath();
    makeDirs(dirOf(path));
    const std::string tmp = path + ".tmp-" + std::to_string(::getpid());
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << o;
    }
    ::rename(tmp.c_str(), path.c_str());
    widgetsStamp_ = fileStamp(path);
}

std::vector<std::string> WidgetsPopout::widgetsForApp(const std::string &appId) const {
    auto it = appWidgets_.find(appId);
    if (it != appWidgets_.end()) return it->second;
    // Matches AppWidgetRegistry::defaultWidgets() in apps/appwidgets.cpp
    return {"clipboard"};
}

void WidgetsPopout::addWidget(const std::string &widgetId) {
    if (!findCatalogue(widgetId)) return;
    auto list = widgetsForApp(appId_);
    if (std::find(list.begin(), list.end(), widgetId) != list.end()) return;
    list.push_back(widgetId);
    appWidgets_[appId_] = std::move(list);
    saveWidgetsConfig();
    selectTab(widgetId);
}

void WidgetsPopout::removeWidget(const std::string &widgetId) {
    auto list = widgetsForApp(appId_);
    auto it = std::find(list.begin(), list.end(), widgetId);
    if (it == list.end()) return;
    list.erase(it);
    appWidgets_[appId_] = list;
    saveWidgetsConfig();
    if (currentWidget_ == widgetId) {
        currentWidget_ = list.empty() ? std::string() : list.front();
        lastTab_[appId_] = currentWidget_;
    }
    damageAll();
}

void WidgetsPopout::selectTab(const std::string &tabId) {
    currentWidget_ = tabId;
    lastTab_[appId_] = tabId;
    addMenuOpen_ = false;
    menuOpen_ = false;
    damageAll();
}

void WidgetsPopout::loadClipboard() {
    clipStamp_ = fileStamp(clipboardHistoryPath());
    svc::clip::History h = svc::clip::load();
    clips_ = std::move(h.entries);
    activeClipHash_ = std::move(h.active);
}

void WidgetsPopout::saveClipboard() {
    svc::clip::History h{activeClipHash_, clips_};
    svc::clip::save(h);  // the newest svc::clip::kMaxEntries; the rest dropped
    if (clips_.size() > svc::clip::kMaxEntries) clips_.resize(svc::clip::kMaxEntries);
    clipStamp_ = fileStamp(clipboardHistoryPath());
}

int WidgetsPopout::insertClip(ClipEntry entry) {
    // The plugin records into the same file: take what it wrote before adding to it.
    if (fileStamp(clipboardHistoryPath()) != clipStamp_) loadClipboard();
    svc::clip::History h{std::move(activeClipHash_), std::move(clips_)};
    const bool ok = svc::clip::insert(h, std::move(entry));
    clips_ = std::move(h.entries);
    activeClipHash_ = std::move(h.active);
    if (!ok) return -1;
    saveClipboard();
    return 0;
}

// An entry back on the clipboard, whole (long text and HTML come from their side files).
void WidgetsPopout::copyClip(const ClipEntry &c) {
    if (!handler_) return;
    if (c.kind == "text") {
        handler_("copy", svc::clip::fullText(c), svc::clip::fullHtml(c));
    } else if (c.kind == "image" && !c.imageFile.empty()) {
        handler_("copy-image", c.imageFile, c.mime);
    } else if (c.kind == "files" && !c.urls.empty()) {
        std::string joined;
        for (size_t i = 0; i < c.urls.size(); ++i) joined += (i ? "\n" : "") + c.urls[i];
        handler_("copy-files", joined, {});
    }
}

// An entry as a drag offers it: what a copy of it would put on the clipboard.
std::vector<Host::DndItem> WidgetsPopout::clipItems(const ClipEntry &c) const {
    std::vector<Host::DndItem> items;
    auto text = [&](const std::string &t) {
        if (t.empty()) return;
        for (const std::string &m : Dnd::textTypes())
            if (m != "text/uri-list") items.push_back({m, t});
    };
    if (c.kind == "text") {
        text(svc::clip::fullText(c));
        if (const std::string html = svc::clip::fullHtml(c); !html.empty()) items.push_back({"text/html", html});
    } else if (c.kind == "files") {
        std::string uris, paths;
        for (const std::string &u : c.urls) {
            uris += u + "\r\n";
            paths += (paths.empty() ? "" : "\n") + urlToLocalPath(u);
        }
        if (!uris.empty()) items.push_back({"text/uri-list", uris});
        text(paths);
    } else if (c.kind == "image" && !c.imageFile.empty()) {
        std::ifstream in(c.imageFile, std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (!bytes.empty()) items.push_back({c.mime.empty() ? std::string("image/png") : c.mime, std::move(bytes)});
    }
    return items;
}

void WidgetsPopout::loadRemoteClipboard() {
    remoteClips_.clear();
    const std::string path = remoteClipboardPath();
    remoteClipStamp_ = fileStamp(path);
    const std::string text = readFile(path);
    if (text.empty()) return;
    const json::Value v = json::parse(text);
    const json::Value *arr = v.isArray() ? &v : v.get("entries");
    if (!arr || !arr->isArray()) return;
    for (const auto &item : arr->a) {
        if (!item.isObject()) continue;
        ClipEntry c;
        c.kind = "text";
        c.text = item.str("text");
        c.html = item.str("html");
        c.appId = item.str("device");
        c.time = int64_t(item.num("time"));
        if (!c.text.empty()) remoteClips_.push_back(std::move(c));
    }
}

void WidgetsPopout::loadShelfFromDisk() {
    const std::string path = svc::DesktopFiles::shelfFile();
    shelfStamp_ = fileStamp(path);
    const std::string text = readFile(path);
    if (text.empty()) return;
    const json::Value v = json::parse(text);
    const json::Value *arr = v.isArray() ? &v : v.get("entries");
    if (!arr || !arr->isArray()) return;

    std::vector<svc::ShelfEntry> loaded;
    for (const auto &item : arr->a) {
        if (!item.isObject()) continue;
        std::string p = item.str("path");
        if (p.empty()) continue;
        svc::ShelfEntry e;
        e.path = p;
        e.appId = item.str("app_id");
        e.added = int64_t(item.num("added"));
        e.name = baseName(p);
        struct stat st{};
        if (stillwater::fsguard::statPath(p, &st, true, 300)) {
            e.exists = true;
            e.isDir = S_ISDIR(st.st_mode);
            e.mtime = int64_t(st.st_mtime);
            e.size = int64_t(st.st_size);
            e.comment = stillwater::fsguard::slowReads(p)
                            ? stillwater::fsguard::readXattr(p, "user.xdg.comment", 300)
                            : readXattrComment(p);
            e.icon = guessIconForPath(p, e.isDir);
            e.mime = guessMimeForPath(p);
            e.thumbable = !e.isDir && isThumbablePath(e.mime, p);
        } else {
            e.exists = false;
            e.icon = guessIconForPath(p, false);
        }
        loaded.push_back(std::move(e));
    }
    if (!loaded.empty() || shelf_.empty()) shelf_ = std::move(loaded);
}

void WidgetsPopout::loadFiles() {
    files_.clear();
    const std::string folder = appId_.empty() ? "Desktop" : sanitizeFolder(appId_);
    const std::string picDir = xdgUserDir("XDG_PICTURES_DIR", "Pictures") + "/Screenshots/" + folder;
    const std::string movDir = xdgUserDir("XDG_VIDEOS_DIR", "Videos") + "/Screencasts/" + folder;

    auto scanDir = [&](const std::string &dir, const std::string &source) {
        DIR *d = ::opendir(dir.c_str());
        if (!d) return;
        struct dirent *ent;
        while ((ent = ::readdir(d)) != nullptr) {
            if (ent->d_name[0] == '.') continue;
            std::string fp = dir + "/" + ent->d_name;
            struct stat st{};
            if (::stat(fp.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
            FileItem item;
            item.path = fp;
            item.name = ent->d_name;
            item.source = source;
            item.modified = int64_t(st.st_mtim.tv_sec) * 1000LL + int64_t(st.st_mtim.tv_nsec) / 1000000LL;
            item.mtimeSec = int64_t(st.st_mtime);
            item.size = int64_t(st.st_size);
            item.comment = readXattrComment(fp);
            item.icon = guessIconForPath(fp, false);
            item.mime = guessMimeForPath(fp);
            item.isImage = isThumbablePath(item.mime, fp);
            files_.push_back(std::move(item));
        }
        ::closedir(d);
    };

    scanDir(picDir, "Screenshot");
    scanDir(movDir, "Recording");

    if (!appId_.empty()) {
        const std::string text = readFile(downloadedFilesPath());
        if (!text.empty()) {
            const json::Value v = json::parse(text);
            if (v.isObject()) {
                const std::string dlRoot = xdgUserDir("XDG_DOWNLOAD_DIR", "Downloads");
                const std::string docRoot = xdgUserDir("XDG_DOCUMENTS_DIR", "Documents");
                const std::string picRoot = xdgUserDir("XDG_PICTURES_DIR", "Pictures");
                const std::string appLower = lowerStr(appId_);
                size_t dot = appLower.rfind('.');
                const std::string appShort = dot != std::string::npos ? appLower.substr(dot + 1) : appLower;

                for (const auto &[fp, obj] : v.o) {
                    if (!obj.isObject()) continue;
                    std::string source;
                    if (fp.rfind(dlRoot + "/", 0) == 0) source = "Downloads";
                    else if (fp.rfind(docRoot + "/", 0) == 0) source = "Documents";
                    else if (fp.rfind(picRoot + "/", 0) == 0) source = "Pictures";
                    if (source.empty()) continue;

                    const std::string appNameAttr = lowerStr(obj.str("app_name"));
                    const std::string exeAttr = lowerStr(baseName(obj.str("exe")));
                    const std::string flatpakAttr = lowerStr(obj.str("flatpak_id"));
                    bool match = (!flatpakAttr.empty() && flatpakAttr == appLower);
                    if (!match && !appShort.empty()) {
                        if ((!appNameAttr.empty() && (appNameAttr == appLower || appNameAttr == appShort || appNameAttr.find(appShort) != std::string::npos)) ||
                            (!exeAttr.empty() && (exeAttr == appLower || exeAttr == appShort || exeAttr.find(appShort) != std::string::npos))) {
                            match = true;
                        }
                    }
                    if (!match) continue;
                    struct stat st{};
                    if (::stat(fp.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;

                    FileItem item;
                    item.path = fp;
                    item.name = baseName(fp);
                    item.source = source;
                    int64_t tsMs = parseIsoTimeMs(obj.str("timestamp"));
                    item.modified = tsMs > 0 ? tsMs : (int64_t(st.st_mtime) * 1000LL);
                    item.mtimeSec = int64_t(st.st_mtime);
                    item.size = int64_t(st.st_size);
                    item.comment = readXattrComment(fp);
                    item.icon = guessIconForPath(fp, false);
                    item.mime = guessMimeForPath(fp);
                    item.isImage = isThumbablePath(item.mime, fp);
                    files_.push_back(std::move(item));
                }
            }
        }
    }

    std::sort(files_.begin(), files_.end(), [](const FileItem &a, const FileItem &b) {
        return a.modified > b.modified;
    });
    if (files_.size() > 150) files_.resize(150);
}

// ── DND ──────────────────────────────────────────────────────────────────────

uint32_t WidgetsPopout::dndOver(double x, double y, const std::vector<std::string_view> &mimes, uint32_t actions, bool own, uint32_t &mime) {
    if (!open_) return 0;
    const float lx = float(x), ly = float(y);  // logical px, as everything here

    // Tab drag hover switching
    std::string overTab;
    for (const auto &tr : tabRects_) {
        if (tr.box.contains(lx, ly)) {
            overTab = tr.id;
            break;
        }
    }
    if (overTab != dragHoverTab_) {
        dragHoverTab_ = overTab;
        dragHoverSince_ = host_.timeMs();
    } else if (!overTab.empty() && overTab != currentWidget_ && host_.timeMs() - dragHoverSince_ >= kTabDragSwitchMs) {
        selectTab(overTab);
    }

    // One of its own rows, back on the list: it's already there.
    if (own && clipDrag_ && currentWidget_ == "clipboard") {
        if (dropHover_) dropHover_ = false, damageAll();
        return 0;
    }

    int bestIdx = -1;
    if (currentWidget_ == "shelf") {
        for (size_t i = 0; i < mimes.size(); ++i) {
            if (mimes[i] == "text/uri-list") { bestIdx = int(i); break; }
        }
    } else if (currentWidget_ == "clipboard") {
        auto findMime = [&](std::string_view target) -> int {
            for (size_t i = 0; i < mimes.size(); ++i)
                if (mimes[i] == target) return int(i);
            return -1;
        };
        bestIdx = findMime("text/uri-list");
        if (bestIdx < 0) bestIdx = findMime("image/png");
        if (bestIdx < 0) {
            for (size_t i = 0; i < mimes.size(); ++i)
                if (mimes[i].rfind("image/", 0) == 0) { bestIdx = int(i); break; }
        }
        if (bestIdx < 0) bestIdx = findMime("text/plain;charset=utf-8");
        if (bestIdx < 0) bestIdx = findMime("UTF8_STRING");
        if (bestIdx < 0) bestIdx = findMime("text/plain");
        if (bestIdx < 0) bestIdx = findMime("text/html");
    }
    if (bestIdx >= 0) {
        mime = uint32_t(bestIdx);
        if (!dropHover_) dropHover_ = true, damageAll();
        return (actions & MS_DND_COPY) ? uint32_t(MS_DND_COPY)
             : (actions & MS_DND_MOVE) ? uint32_t(MS_DND_MOVE)
                                       : actions;
    }
    return 0;
}

void WidgetsPopout::dndLeave() {
    dragHoverTab_.clear();
    if (dropHover_) dropHover_ = false, damageAll();
}

void WidgetsPopout::dndDrop(double, double, std::string_view mime, std::string_view data, uint32_t, bool) {
    dragHoverTab_.clear();
    dropHover_ = false;
    const std::string s(data);
    if (currentWidget_ == "shelf" && mime == "text/uri-list") {
        for (const std::string &p : parseUriList(s)) {
            if (handler_) handler_("shelf-add", appId_, p);
        }
        loadShelfFromDisk();
        damageAll();
    } else if (currentWidget_ == "clipboard") {
        // Classified as a copy would be (HTML becomes Markdown), then put on the clipboard.
        ClipEntry e = svc::clip::build({{std::string(mime), s, {}, false}}, appId_);
        if (!e.kind.empty() && insertClip(std::move(e)) == 0 && !clips_.empty()) copyClip(clips_.front());
        damageAll();
    }
}

void WidgetsPopout::dndEnd(bool, uint32_t) { clipDrag_ = false; }

// ── Input & Window Events ────────────────────────────────────────────────────

bool WidgetsPopout::contains(double x, double y) const {
    return open_ && canvas_ && x >= x_ && x < x_ + kW && y >= y_ && y < y_ + kH;
}

void WidgetsPopout::pointer(double x, double y) {
    px_ = x, py_ = y;
    if (!open_) return;
    const float lx = float(x - x_), ly = float(y - y_);
    if (moving_) {
        moveTo(float(x) - grabX_, float(y) - grabY_);
        return;
    }
    if (rowPress_.active && !rowPress_.dragging) {
        const double dist = std::hypot(lx - rowPress_.startX, ly - rowPress_.startY);
        if (dist >= kDragPx && dnd_ && canvas_) {
            std::vector<Host::DndItem> items;
            const std::string path = rowPress_.clip ? std::string() : rowPress_.isShelf
                ? (rowPress_.index < shelf_.size() ? shelf_[rowPress_.index].path : "")
                : (rowPress_.index < files_.size() ? files_[rowPress_.index].path : "");
            const bool exists = rowPress_.isShelf
                ? (rowPress_.index < shelf_.size() ? shelf_[rowPress_.index].exists : false)
                : true;
            if (rowPress_.clip) items = clipItems(*rowPress_.clip);
            else if (!path.empty() && exists) items = {{"text/uri-list", "file://" + path + "\r\n"}};
            if (!items.empty()) {
                rowPress_.dragging = true;
                Dnd::Icon ic;
                ic.canvas = canvas_;
                const float s = float(cfg_.scale);
                ic.crop = {int32_t(std::round(rowPress_.box.x * s)), int32_t(std::round(rowPress_.box.y * s)),
                           int32_t(std::round(rowPress_.box.w * s)), int32_t(std::round(rowPress_.box.h * s))};
                ic.w = rowPress_.box.w;
                ic.h = rowPress_.box.h;
                ic.hotX = float(rowPress_.startX - rowPress_.box.x);
                ic.hotY = float(rowPress_.startY - rowPress_.box.y);
                ic.radius = 10.f;
                const bool started = dnd_->start(this, items, MS_DND_COPY, ic, x, y);
                clipDrag_ = started && rowPress_.clip.has_value();
                if (started) ui_.cancelPress();  // its release is the drop, not a click on the row
                rowPress_ = {};
                return;
            }
        }
    }
    if (commentDrag_) {
        commentEdit_.drag(ui_, lx - commentEditBox_.x, ly - commentEditBox_.y);
        damageAll();
        return;
    }
    ui_.pointerMove(lx, ly);
    if (ui_.takeDirty()) damageAll();
}

bool WidgetsPopout::button(uint32_t button, bool pressed) {
    if (!open_) return false;
    const float lx = float(px_ - x_), ly = float(py_ - y_);

    if (!pressed) {
        rowPress_ = {};
        commentDrag_ = false;
        if (moving_) {
            moving_ = false;
            if (grabbed_) host_.pointerGrabEnd(), grabbed_ = false;
            return true;
        }
    }

    const bool inside = contains(px_, py_);
    if (!inside) {
        if (pressed) {
            // Stays open on outside click (matching Scratchpad / autoClose: false), only drops focus & overlays.
            bool changed = false;
            if (focused_) focused_ = false, changed = true;
            if (addMenuOpen_) addMenuOpen_ = false, changed = true;
            if (menuOpen_) menuOpen_ = false, changed = true;
            if (changed) damageAll();
        }
        return false;
    }

    if (pressed && !focused_) {
        focused_ = true;
        damageAll();
    }

    if (pressed && commentEditorOpen_) {
        if (commentEditBox_.contains(lx, ly)) {
            commentEdit_.press(ui_, lx - commentEditBox_.x, ly - commentEditBox_.y, false, 1);
            commentDrag_ = true;
            damageAll();
            return true;
        }
    }

    if (button == 0x111 && pressed && !commentEditorOpen_ && !addMenuOpen_ && !menuOpen_) {
        for (const auto &[rkey, rbox] : rowBoxes_) {
            if (!rbox.contains(lx, ly)) continue;
            if (rkey.rfind("shelf:", 0) == 0) {
                size_t idx = std::stoul(rkey.substr(6));
                if (idx < shelf_.size()) {
                    const auto &s = shelf_[idx];
                    FileItem fi{s.path, s.name, s.icon, appNameFor(s.appId), s.comment, s.mime, s.mtime * 1000, s.mtime, s.size, s.thumbable, s.exists, true};
                    openContextMenu(fi, lx, ly);
                    return true;
                }
            } else if (rkey.rfind("files:", 0) == 0) {
                size_t idx = std::stoul(rkey.substr(6));
                if (idx < files_.size()) {
                    openContextMenu(files_[idx], lx, ly);
                    return true;
                }
            }
        }
    }

    const Event e = pressed ? ui_.press(button) : ui_.release(button);
    if (pressed && e.kind == Event::Drag && e.is("handle")) {
        moving_ = true;
        grabbed_ = true;
        host_.pointerGrabBegin();
        grabX_ = lx;
        grabY_ = ly;
        return true;
    }

    if (pressed && button == 0x110 && !commentEditorOpen_ && !addMenuOpen_ && !menuOpen_) {
        for (const auto &[rkey, rbox] : rowBoxes_) {
            if (!rbox.contains(lx, ly)) continue;
            rowPress_.active = true;
            rowPress_.dragging = false;
            rowPress_.startX = lx;
            rowPress_.startY = ly;
            rowPress_.box = rbox;
            if (rkey.rfind("shelf:", 0) == 0) {
                rowPress_.isShelf = true;
                rowPress_.index = std::stoul(rkey.substr(6));
            } else if (rkey.rfind("files:", 0) == 0) {
                rowPress_.isShelf = false;
                rowPress_.index = std::stoul(rkey.substr(6));
            } else if (rkey.rfind("clip:", 0) == 0) {
                const size_t i = std::stoul(rkey.substr(5));
                const std::vector<ClipEntry> &from = clipRemote_ ? remoteClips_ : clips_;
                if (i < from.size()) rowPress_.clip = from[i];
            }
            break;
        }
    }

    onEvent(e);
    if (ui_.takeDirty()) damageAll();
    return true;
}

bool WidgetsPopout::axis(double dy, int32_t v120y, uint32_t source) {
    if (!open_ || !contains(px_, py_)) return false;
    const float d = float(kit::scrollDelta(dy, v120y, source));
    if (commentEditorOpen_ && commentEditBox_.contains(float(px_ - x_), float(py_ - y_))) {
        commentEdit_.scrollBy(d);
        damageAll();
        return true;
    }
    if (currentWidget_ == "clipboard") clipScroll_ += d;
    else if (currentWidget_ == "shelf") shelfScroll_ += d;
    else if (currentWidget_ == "files") filesScroll_ += d;
    damageAll();
    return true;
}

bool WidgetsPopout::key(uint32_t sym, uint32_t mods) {
    if (!open_ || !focused_) return false;
    if (sym == kEscape) {
        if (commentEditorOpen_) closeCommentEditor();
        else if (menuOpen_) closeContextMenu();
        else if (addMenuOpen_) addMenuOpen_ = false, damageAll();
        else close();
        return true;
    }
    if (commentEditorOpen_) {
        if ((sym == kReturn || sym == kKpEnter) && !(mods & kShiftMask)) {
            saveComment(commentEdit_.text());
            return true;
        }
        const uint64_t now = host_.timeMs();
        if (commentEdit_.key(ui_, sym, mods, now) != TextArea::Key::No) {
            if (!blinkTimer_) blinkTimer_ = host_.timerStart(kTabBlinkMs, true);
            damageAll();
            return true;
        }
    }
    return false;
}

void WidgetsPopout::keyUp(uint32_t) {}

bool WidgetsPopout::grabEnd() {
    if (!moving_) return false;
    moving_ = false;
    grabbed_ = false;
    return true;
}

bool WidgetsPopout::timer(ms_handle t) {
    if (t && t == closeTimer_) {
        closeTimer_ = 0;
        if (closing_) destroyNode();
        return true;
    }
    if (t && t == blinkTimer_) {
        if (!open_ || !commentEditorOpen_ || !focused_) {
            host_.timerCancel(blinkTimer_);
            blinkTimer_ = 0;
            return true;
        }
        damageAll();
        return true;
    }
    if (t && t == refreshTimer_) {
        if (!open_) {
            host_.timerCancel(refreshTimer_);
            refreshTimer_ = 0;
            return true;
        }
        syncLiveFiles();
        return true;
    }
    return false;
}

bool WidgetsPopout::settled(ms_handle node) {
    if (!canvas_ || node != canvas_) return false;
    if (heroSheet_.live()) {
        hero::release(host_, canvas_);
        heroSheet_.reset();
        if (!closing_) damageAll();  // its own card colour now (draw()), the box's is gone
    }
    if (closing_) destroyNode();
    return true;
}

void WidgetsPopout::openContextMenu(const FileItem &item, float x, float y) {
    menuItem_ = item;
    menuX_ = std::clamp(x, 8.f, kW - 198.f);
    menuY_ = std::clamp(y, 8.f, kH - 180.f);
    menuOpen_ = true;
    addMenuOpen_ = false;
    commentEditorOpen_ = false;
    damageAll();
}

void WidgetsPopout::closeContextMenu() {
    menuOpen_ = false;
    damageAll();
}

void WidgetsPopout::openCommentEditor(const FileItem &item) {
    commentItem_ = item;
    commentEdit_.setText(item.comment, item.comment.size());
    commentError_.clear();
    commentEditorOpen_ = true;
    menuOpen_ = false;
    addMenuOpen_ = false;
    if (!blinkTimer_) blinkTimer_ = host_.timerStart(kTabBlinkMs, true);
    damageAll();
}

void WidgetsPopout::closeCommentEditor() {
    commentEditorOpen_ = false;
    if (blinkTimer_) host_.timerCancel(blinkTimer_), blinkTimer_ = 0;
    damageAll();
}

void WidgetsPopout::saveComment(const std::string &text) {
    if (writeXattrComment(commentItem_.path, text)) {
        for (auto &s : shelf_) {
            if (s.path == commentItem_.path) s.comment = text;
        }
        for (auto &f : files_) {
            if (f.path == commentItem_.path) f.comment = text;
        }
        closeCommentEditor();
    } else {
        commentError_ = "Couldn't save — this file's drive doesn't support comments.";
        damageAll();
    }
}

void WidgetsPopout::onEvent(const kit::Event &e) {
    if (e.kind != Event::Click) return;
    if (e.is("close")) {
        close();
        return;
    }
    if (e.is("add_btn")) {
        addMenuOpen_ = !addMenuOpen_;
        menuOpen_ = false;
        damageAll();
        return;
    }
    if (e.is("add_scrim")) {
        addMenuOpen_ = false;
        damageAll();
        return;
    }
    if (e.is("menu_scrim")) {
        closeContextMenu();
        return;
    }
    if (e.is("comment_scrim") || e.is("comment_cancel")) {
        closeCommentEditor();
        return;
    }
    if (e.is("comment_save")) {
        saveComment(commentEdit_.text());
        return;
    }
    if (e.is("comment_remove")) {
        saveComment("");
        return;
    }

    std::string rest;
    if (e.under("add_item:", &rest)) {
        addWidget(rest);
        addMenuOpen_ = false;
        damageAll();
        return;
    }
    if (e.under("tab:", &rest)) {
        selectTab(rest);
        return;
    }
    if (e.under("rm_tab:", &rest)) {
        removeWidget(rest);
        return;
    }

    if (e.is("clip_all")) {
        clipRemote_ = false;
        clipAll_ = true;
        clipScroll_ = 0;
        damageAll();
        return;
    }
    if (e.is("clip_app")) {
        clipRemote_ = false;
        clipAll_ = false;
        clipScroll_ = 0;
        damageAll();
        return;
    }
    if (e.is("clip_remote")) {
        clipRemote_ = true;
        clipScroll_ = 0;
        damageAll();
        return;
    }
    if (e.is("clip_clear")) {
        svc::clip::History h{activeClipHash_, std::move(clips_)};
        svc::clip::eraseIf(h, [&](const ClipEntry &c) { return clipAll_ || c.appId == appId_; });
        clips_ = std::move(h.entries);
        activeClipHash_ = std::move(h.active);
        saveClipboard();
        damageAll();
        return;
    }
    if (e.under("clip_del:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < clips_.size()) {
            svc::clip::History h{activeClipHash_, std::move(clips_)};
            svc::clip::erase(h, idx);
            clips_ = std::move(h.entries);
            activeClipHash_ = std::move(h.active);
            saveClipboard();
            damageAll();
        }
        return;
    }
    if (e.under("clip_item:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < clips_.size()) {
            copyClip(clips_[idx]);
            activeClipHash_ = clips_[idx].hash;
            saveClipboard();
            damageAll();
        }
        return;
    }
    if (e.under("remote_clip:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < remoteClips_.size()) {
            const auto &rc = remoteClips_[idx];
            std::vector<svc::clip::Payload> p{{"text/plain", rc.text, {}, false}};
            if (!rc.html.empty()) p.push_back({"text/html", rc.html, {}, false});
            ClipEntry e = svc::clip::build(p, rc.appId);
            if (!e.kind.empty() && insertClip(std::move(e)) == 0 && !clips_.empty()) copyClip(clips_.front());
            damageAll();
        }
        return;
    }

    if (e.under("shelf_reveal:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < shelf_.size() && handler_) handler_("reveal", shelf_[idx].path, {});
        return;
    }
    if (e.under("shelf_rm:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < shelf_.size()) {
            const std::string p = shelf_[idx].path;
            shelf_.erase(shelf_.begin() + long(idx));
            if (handler_) handler_("shelf-remove", p, {});
            damageAll();
        }
        return;
    }
    if (e.under("shelf_comment:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < shelf_.size() && shelf_[idx].exists) {
            const auto &s = shelf_[idx];
            openCommentEditor({s.path, s.name, s.icon, appNameFor(s.appId), s.comment, s.mime, s.mtime * 1000, s.mtime, s.size, s.thumbable, s.exists, true});
        }
        return;
    }
    if (e.under("shelf_item:", &rest)) {
        const uint64_t now = host_.timeMs();
        if (lastClickKey_ == e.id && now - lastClickMs_ <= kDoubleClickMs) {
            lastClickKey_.clear();
            size_t idx = std::stoul(rest);
            if (idx < shelf_.size() && shelf_[idx].exists && handler_) handler_("open", shelf_[idx].path, {});
        } else {
            lastClickKey_ = e.id;
            lastClickMs_ = now;
        }
        return;
    }

    if (e.under("files_reveal:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < files_.size() && handler_) handler_("reveal", files_[idx].path, {});
        return;
    }
    if (e.under("files_comment:", &rest)) {
        size_t idx = std::stoul(rest);
        if (idx < files_.size()) openCommentEditor(files_[idx]);
        return;
    }
    if (e.under("files_item:", &rest)) {
        const uint64_t now = host_.timeMs();
        if (lastClickKey_ == e.id && now - lastClickMs_ <= kDoubleClickMs) {
            lastClickKey_.clear();
            size_t idx = std::stoul(rest);
            if (idx < files_.size() && handler_) handler_("open", files_[idx].path, {});
        } else {
            lastClickKey_ = e.id;
            lastClickMs_ = now;
        }
        return;
    }

    if (e.is("menu_open")) {
        auto item = menuItem_;
        closeContextMenu();
        if (handler_) handler_("open", item.path, {});
        return;
    }
    if (e.is("menu_reveal")) {
        auto item = menuItem_;
        closeContextMenu();
        if (handler_) handler_("reveal", item.path, {});
        return;
    }
    if (e.is("menu_comment")) {
        auto item = menuItem_;
        closeContextMenu();
        openCommentEditor(item);
        return;
    }
    if (e.is("menu_uncomment")) {
        auto item = menuItem_;
        closeContextMenu();
        if (writeXattrComment(item.path, "")) {
            for (auto &s : shelf_) if (s.path == item.path) s.comment.clear();
            for (auto &f : files_) if (f.path == item.path) f.comment.clear();
            damageAll();
        }
        return;
    }
    if (e.is("menu_unshelf")) {
        auto item = menuItem_;
        closeContextMenu();
        for (size_t i = 0; i < shelf_.size(); ++i) {
            if (shelf_[i].path == item.path) {
                shelf_.erase(shelf_.begin() + long(i));
                break;
            }
        }
        if (handler_) handler_("shelf-remove", item.path, {});
        damageAll();
        return;
    }
}

// ── Paint & Draw ─────────────────────────────────────────────────────────────

void WidgetsPopout::paint(const ms_canvas_target &t) {
    Gpu::Painting painting(gpu_, canvas_, t);
    if (!painting.canvas()) return;
    icons_.frame(8);
    thumbs_.frame(6);
    mimeBudget_ = 8;

    SkCanvas *c = painting.canvas();
    const float s = float(t.width) / kW;
    SkRect clip = SkRect::MakeEmpty();
    for (uint32_t i = 0; i < t.ndamage; ++i)
        clip.join(SkRect::MakeXYWH(float(t.damage[i].x), float(t.damage[i].y), float(t.damage[i].w), float(t.damage[i].h)));
    c->save();
    c->clipRect(clip);
    c->drawColor(SkColors::kTransparent, SkBlendMode::kSrc);
    c->scale(s, s);
    ui_.begin(c, gpu_, cfg_.theme, host_.timeMs(), cfg_.radius, kW, kH);
    draw();
    ui_.end();
    c->restore();
    painting.done();
    if (ui_.moving()) host_.canvasDamage(canvas_);
}

void WidgetsPopout::draw() {
    const Palette &P = ui_.pal();
    rowBoxes_.clear();
    tabRects_.clear();

    // ── Card Surface & Header Bar (PopoutChrome sheet look) ──
    if (!heroSheet_.live() || ownFill_) {
        const Rgba bgCol = hero::barFill(cfg_.theme);
        fill(ui_, {0, 0, kW, kH}, cfg_.radius, bgCol);
    }

    // Header handle & separator
    ui_.hit("handle", {0, 0, kW, kHeaderH}, 0, kDrag | kNoHover | kGrab);
    fill(ui_, {14.f, kHeaderH - 1.f, kW - 28.f, 1.f}, 0, fade(P.outlineVariant, P.dark ? 0.35f : 0.7f));

    // Leading app icon (22x22)
    const Box iconBox{14.f, (kHeaderH - 22.f) * 0.5f, 22.f, 22.f};
    icons_.draw(ui_, appIcon_, iconBox.sk(), AppIcons::Fx{});

    // Title
    const float titleX = iconBox.right() + 8.f;
    const float rightBtnsX = kW - 8.f - kBtn - 4.f - kBtn;
    label(ui_, appName_, {titleX, 0, std::max(0.f, rightBtnsX - titleX - 6.f), kHeaderH}, type::titleMedium, P.colorOnSurface);

    // Available widgets for "+ Add" button
    const auto wlist = widgetsForApp(appId_);
    std::vector<const WidgetType *> available;
    for (const auto &w : kCatalogue)
        if (std::find(wlist.begin(), wlist.end(), w.id) == wlist.end()) available.push_back(&w);

    IconButtonSpec addBtn;
    addBtn.icon = "add";
    addBtn.size = kBtn;
    addBtn.radius = ui_.shapeRadius(kBtn);
    addBtn.tip = "Add a widget";
    addBtn.checkable = true;
    addBtn.checked = addMenuOpen_;
    addBtn.enabled = !available.empty();
    iconButton(ui_, "add_btn", kW - 8.f - kBtn - 4.f - kBtn, (kHeaderH - kBtn) * 0.5f, addBtn);

    IconButtonSpec closeBtn;
    closeBtn.icon = "close";
    closeBtn.size = kBtn;
    closeBtn.radius = ui_.shapeRadius(kBtn);
    closeBtn.tip = "Close (Esc)";
    iconButton(ui_, "close", kW - 8.f - kBtn, (kHeaderH - kBtn) * 0.5f, closeBtn);

    // ── Main Content Column (12 px margins) ──
    float y = kHeaderH + kPad;
    const float innerW = kW - 2.f * kPad;

    // ── Flow Tabs Row ──
    if (!wlist.empty()) {
        float tx = kPad;
        const float maxRight = kW - kPad;
        const float tabH = 30.f, tabR = 15.f, tabGap = 6.f;
        const Font tabFont = type::labelMedium;

        for (const std::string &wid : wlist) {
            const WidgetType *wt = findCatalogue(wid);
            if (!wt) continue;
            const bool active = (wid == currentWidget_);
            const float labelW = textWidth(ui_, wt->title, tabFont);
            // 10 left + 15 icon + 6 gap + labelW + 6 gap + 20 rmBtn + 10 right = 67 + labelW
            const float tw = std::min(innerW, 10.f + 15.f + 6.f + labelW + 6.f + 20.f + 10.f);
            if (tx > kPad && tx + tw > maxRight) {
                tx = kPad;
                y += tabH + tabGap;
            }
            const Box tb{tx, y, tw, tabH};
            tabRects_.push_back({wid, tb});

            const bool rowHovered = ui_.hovered("tab:" + wid) || ui_.hovered("rm_tab:" + wid);
            const Rgba pillBg = active ? P.secondaryContainer : P.surfaceContainer;
            const Rgba iconCol = active ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant;
            const Rgba textCol = active ? P.colorOnSecondaryContainer : P.colorOnSurface;

            fill(ui_, tb, tabR, pillBg);
            stateLayer(ui_, "tab:" + wid, tb, tabR, textCol);

            glyph(ui_, wt->icon, tb.x + 10.f + 7.5f, tb.cy(), 15.f, iconCol);
            text(ui_, wt->title, tb.x + 10.f + 15.f + 6.f, midBaseline(ui_, tabFont, tb.y, tb.h), tabFont, textCol);

            // Fade-in remove button on hover so width never shifts
            const float rmAlpha = ui_.ease("tabrm:" + wid, rowHovered ? 1.f : 0.f, "quick");
            const bool rmHover = ui_.hovered("rm_tab:" + wid);
            const Box rmBox{tb.right() - 10.f - 20.f, tb.cy() - 10.f, 20.f, 20.f};
            if (rmAlpha > 0.01f) {
                IconButtonSpec rm;
                rm.icon = "close";
                rm.size = 20.f;
                rm.iconSize = 13.f;
                rm.radius = 10.f;
                rm.iconColor = fade(rmHover ? P.errorColor : P.colorOnSurfaceVariant, rmAlpha);
                rm.tip = "Remove from " + appName_;
                iconButton(ui_, "rm_tab:" + wid, rmBox.x, rmBox.y, rm);
            } else {
                ui_.hit("rm_tab:" + wid, rmBox, 10.f, kClick);
            }

            tx += tw + tabGap;
        }
        y += tabH + 10.f;
    }

    // ── Active Tab Content View ──
    const Box view{kPad, y, innerW, std::max(0.f, kH - y - kPad)};

    if (wlist.empty() || currentWidget_.empty()) {
        const float cy = view.cy() - 28.f;
        glyph(ui_, "folder", view.cx(), cy, 36.f, fade(P.colorOnSurfaceVariant, 0.6f));
        text(ui_, "No widgets for " + appName_, view.cx(), cy + 32.f, type::titleSmall.px(13), P.colorOnSurface, Align::Center);
        text(ui_, "Add one with the + above.", view.cx(), cy + 50.f, type::bodySmall.px(11), P.colorOnSurfaceVariant, Align::Center);
    } else if (currentWidget_ == "clipboard") {
        clipContentH_ = drawClipboard(view, clipScroll_);
    } else if (currentWidget_ == "shelf") {
        shelfContentH_ = drawShelf(view, shelfScroll_);
    } else if (currentWidget_ == "files") {
        filesContentH_ = drawFiles(view, filesScroll_);
    }

    // ── Overlay: Add a widget dropdown ──
    if (addMenuOpen_) {
        ui_.hit("add_scrim", {0, 0, kW, kH}, 0, kClick | kNoHover);
        float itemTotalH = 0;
        const float menuW = 300.f, inner = menuW - 16.f;
        struct AddLayout {
            const WidgetType *wt;
            std::vector<std::string> desc;
            float h;
        };
        std::vector<AddLayout> items;
        const float lhTitle = lineHeight(ui_, type::labelLarge.px(12));
        const float lhDesc = lineHeight(ui_, type::bodySmall.px(10));
        for (const auto *w : available) {
            auto lines = wrap(ui_, w->description, type::bodySmall.px(10), inner - 36.f, 3);
            float h = 16.f + lhTitle + 2.f + float(lines.size()) * lhDesc;
            items.push_back({w, std::move(lines), h});
            itemTotalH += h + 2.f;
        }
        const float menuH = std::max(48.f, itemTotalH + 14.f);
        const Box mb{kW - kPad - menuW, kHeaderH + 4.f, menuW, menuH};
        drawOverlayShadow(ui_, mb, 12.f, 0.28f);
        rect(ui_, mb, 12.f, P.surfaceContainerHighest, 1.f, P.outlineVariant);

        float iy = mb.y + 8.f;
        for (const auto &it : items) {
            const Box row{mb.x + 8.f, iy, inner, it.h};
            stateLayer(ui_, "add_item:" + std::string(it.wt->id), row, 8.f, P.colorOnSurface);
            glyph(ui_, it.wt->icon, row.x + 17.f, row.y + 18.f, 18.f, P.primary);
            const float tx = row.x + 36.f;
            text(ui_, it.wt->title, tx, row.y + 8.f + midBaseline(ui_, type::labelLarge.px(12), 0, lhTitle),
                 type::labelLarge.px(12), P.colorOnSurface);
            lines(ui_, it.desc, tx, row.y + 8.f + lhTitle + 2.f + midBaseline(ui_, type::bodySmall.px(10), 0, lhDesc),
                  lhDesc, type::bodySmall.px(10), P.colorOnSurfaceVariant);
            iy += it.h + 2.f;
        }
    }

    // ── Overlay: Right-click File Context Menu ──
    if (menuOpen_) {
        ui_.hit("menu_scrim", {0, 0, kW, kH}, 0, kClick | kNoHover);
        struct MenuItem {
            const char *id, *icon, *label;
        };
        std::vector<MenuItem> mitems;
        if (menuItem_.exists) mitems.push_back({"menu_open", "open_in_new", "Open"});
        mitems.push_back({"menu_reveal", "folder_open", "Show in folder"});
        if (menuItem_.exists) mitems.push_back({"menu_comment", "add_comment", menuItem_.comment.empty() ? "Add comment…" : "Edit comment…"});
        if (menuItem_.exists && !menuItem_.comment.empty()) mitems.push_back({"menu_uncomment", "delete", "Remove comment"});
        if (menuItem_.onShelf) mitems.push_back({"menu_unshelf", "close", "Remove from shelf"});

        const float menuW = 190.f, rowH = 30.f;
        const float menuH = float(mitems.size()) * rowH + 12.f;
        const float mx = std::min(menuX_, kW - menuW - 8.f);
        const float my = std::min(menuY_, kH - menuH - 8.f);
        const Box mb{mx, my, menuW, menuH};
        drawOverlayShadow(ui_, mb, 10.f, 0.30f);
        rect(ui_, mb, 10.f, P.surfaceContainerHighest, 1.f, P.outlineVariant);

        float iy = mb.y + 6.f;
        for (const auto &mi : mitems) {
            const Box rb{mb.x + 6.f, iy, menuW - 12.f, rowH};
            stateLayer(ui_, mi.id, rb, 6.f, P.colorOnSurface);
            glyph(ui_, mi.icon, rb.x + 16.f, rb.cy(), 16.f, P.colorOnSurfaceVariant);
            label(ui_, mi.label, {rb.x + 32.f, rb.y, rb.w - 38.f, rb.h}, type::bodySmall.px(12), P.colorOnSurface);
            iy += rowH;
        }
    }

    // ── Overlay: Comment Editor Modal ──
    if (commentEditorOpen_) {
        fill(ui_, {0, 0, kW, kH}, cfg_.radius, fade(P.scrim, 0.35f));
        ui_.hit("comment_scrim", {0, 0, kW, kH}, 0, kClick | kNoHover);

        const float errH = commentError_.empty() ? 0.f : 22.f;
        const float boxH = 12.f + 22.f + 8.f + 104.f + 8.f + (errH > 0 ? errH + 8.f : 0.f) + 32.f + 12.f;
        const Box eb{12.f, kH - boxH - 12.f, kW - 24.f, boxH};
        drawOverlayShadow(ui_, eb, 14.f, 0.32f);
        rect(ui_, eb, 14.f, P.surfaceContainerHighest, 1.f, P.outlineVariant);
        ui_.hit("comment_card", eb, 14.f, kNoHover);

        float cy = eb.y + 12.f;
        const float cw = eb.w - 24.f;
        glyph(ui_, "comment", eb.x + 12.f + 9.f, cy + 11.f, 18.f, P.primary);
        label(ui_, elidedMiddle(ui_, commentItem_.name, type::titleSmall.px(13), cw - 26.f),
              {eb.x + 12.f + 26.f, cy, cw - 26.f, 22.f}, type::titleSmall.px(13), P.colorOnSurface);
        cy += 22.f + 8.f;

        commentEditBox_ = {eb.x + 12.f, cy, cw, 104.f};
        rect(ui_, commentEditBox_, 8.f, P.surfaceContainer, 1.f, focused_ ? P.primary : P.outlineVariant);
        TextAreaSpec ts;
        ts.font = type::bodySmall.px(12);
        ts.placeholder = "Add a comment…";
        ts.focused = focused_;
        commentEdit_.draw(ui_, commentEditBox_.inset(6.f, 6.f), ts);
        cy += 104.f + 8.f;

        if (!commentError_.empty()) {
            label(ui_, commentError_, {eb.x + 12.f, cy, cw, errH}, type::bodySmall.px(11), P.errorColor);
            cy += errH + 8.f;
        }

        if (!commentItem_.comment.empty()) {
            PillSpec p;
            p.text = "Remove", p.variant = PillVariant::Text, p.destructive = true;
            pillButton(ui_, "comment_remove", eb.x + 12.f, cy, p);
        }

        PillSpec saveP{"Save", {}, PillVariant::Filled};
        const float saveW = pillWidth(ui_, saveP);
        PillSpec cancelP{"Cancel", {}, PillVariant::Tonal};
        const float cancelW = pillWidth(ui_, cancelP);
        pillButton(ui_, "comment_save", eb.right() - 12.f - saveW, cy, saveP);
        pillButton(ui_, "comment_cancel", eb.right() - 12.f - saveW - 6.f - cancelW, cy, cancelP);
    }
}

float WidgetsPopout::drawClipboard(kit::Box view, float &scrollY) {
    const Palette &P = ui_.pal();
    float y = view.y;

    // ── Filter bar (24px high pills) ──
    auto filterPill = [&](const std::string &id, const std::string &lbl, float x, bool active) -> float {
        const float w = textWidth(ui_, lbl, type::labelSmall) + 16.f;
        const Box pb{x, y, w, 24.f};
        fill(ui_, pb, 12.f, active ? P.secondaryContainer : transparent());
        const Rgba tc = active ? P.colorOnSecondaryContainer : P.colorOnSurfaceVariant;
        stateLayer(ui_, id, pb, 12.f, tc);
        label(ui_, lbl, pb, type::labelSmall, tc, Align::Center);
        return w;
    };

    float fx = view.x;
    fx += filterPill("clip_all", "Everything", fx, !clipRemote_ && clipAll_) + 4.f;
    fx += filterPill("clip_app", "This app", fx, !clipRemote_ && !clipAll_) + 4.f;
    if (!remoteClips_.empty()) {
        filterPill("clip_remote", "Other devices", fx, clipRemote_);
    }

    int shownCount = 0;
    if (!clipRemote_) {
        for (const auto &c : clips_)
            if (clipAll_ || c.appId == appId_) ++shownCount;
        if (shownCount > 0) {
            const float cw = textWidth(ui_, "Clear", type::labelSmall) + 16.f;
            filterPill("clip_clear", "Clear", view.right() - cw, false);
        }
    } else {
        shownCount = int(remoteClips_.size());
    }

    y += 24.f + 6.f;
    const Box listView{view.x, y, view.w, std::max(0.f, view.bottom() - y)};

    if (shownCount == 0) {
        const float cy = listView.cy() - 28.f;
        glyph(ui_, "content_paste", listView.cx(), cy, 36.f, fade(P.colorOnSurfaceVariant, 0.6f));
        const std::string title = clipRemote_ ? "Nothing from other devices"
                                  : clipAll_ ? "Clipboard history is empty"
                                  : "Nothing copied from " + appName_ + " yet";
        const std::string body = clipRemote_ ? "Text copied on your other machines shows up here."
                                             : "Things you copy show up here, or drop text, an image or files onto this tab.";
        text(ui_, title, listView.cx(), cy + 32.f, type::titleSmall.px(13), P.colorOnSurface, Align::Center);
        auto bLines = wrap(ui_, body, type::bodySmall.px(11), listView.w - 48.f, 3);
        lines(ui_, bLines, listView.cx(), cy + 50.f, lineHeight(ui_, type::bodySmall.px(11)),
              type::bodySmall.px(11), P.colorOnSurfaceVariant, Align::Center);
        return 0;
    }

    // Build ordered list (active clip leads, matching ClipboardHistoryModel::rebuildRows)
    std::vector<size_t> order;
    if (clipRemote_) {
        for (size_t i = 0; i < remoteClips_.size(); ++i) order.push_back(i);
    } else {
        for (size_t i = 0; i < clips_.size(); ++i) {
            if (!clipAll_ && clips_[i].appId != appId_) continue;
            if (!activeClipHash_.empty() && clips_[i].hash == activeClipHash_) order.insert(order.begin(), i);
            else order.push_back(i);
        }
    }

    scrollY = std::clamp(scrollY, 0.f, std::max(0.f, clipContentH_ - listView.h));
    const float cardW = listView.w - (clipContentH_ > listView.h + 1 ? 8.f : 0.f);
    float totalH = 0;

    {
        Ui::Scope clip(ui_, listView);
        Ui::Scope sc(ui_, listView, 0, -scrollY);
        float cy = listView.y;

        for (size_t idx : order) {
            const ClipEntry &c = clipRemote_ ? remoteClips_[idx] : clips_[idx];
            const bool isActive = !clipRemote_ && !activeClipHash_.empty() && c.hash == activeClipHash_;
            const float pad = 10.f, cw = cardW - 2.f * pad;

            // Measure payload
            float payloadH = 0;
            std::vector<std::string> textLines;
            if (c.kind == "text") {
                // Cut on a UTF-8 character boundary: a split multi-byte sequence is invalid
                // UTF-8, which crashed Skia's glyph lookup (large .md copies).
                size_t cut = std::min<size_t>(c.text.size(), 600);
                while (cut > 0 && cut < c.text.size() && (static_cast<unsigned char>(c.text[cut]) & 0xC0) == 0x80) --cut;
                const std::string t = trimStr(cut < c.text.size() ? c.text.substr(0, cut) + "…" : c.text);
                textLines = wrap(ui_, t, type::bodySmall.px(12), cw, 4);
                payloadH = float(textLines.size()) * lineHeight(ui_, type::bodySmall.px(12));
            } else if (c.kind == "image") {
                payloadH = 130.f + 6.f + lineHeight(ui_, type::bodySmall.px(11));
            } else if (c.kind == "files") {
                const size_t shownF = std::min<size_t>(4, c.urls.size());
                payloadH = float(shownF) * 19.f + (c.urls.size() > 4 ? 17.f : 0.f);
            }

            const float headerRowH = 22.f;
            const float footerRowH = 14.f;
            const float cardH = pad + headerRowH + 6.f + payloadH + 6.f + footerRowH + pad;
            const Box cb{listView.x, cy, cardW, cardH};

            const std::string itemId = (clipRemote_ ? "remote_clip:" : "clip_item:") + std::to_string(idx);
            const std::string delId = "clip_del:" + std::to_string(idx);
            const bool cardHov = ui_.hovered(itemId) || ui_.hovered(delId);

            // Card container (ClipboardTab.qml lines 183-190)
            const Rgba cardFill = isActive ? fade(P.primary, 0.10f) : P.surfaceContainer;
            rect(ui_, cb, 10.f, cardFill, isActive ? 1.5f : 0.f, isActive ? P.primary : transparent());
            stateLayer(ui_, itemId, cb, 10.f, P.colorOnSurface);
            // What of it shows in the list: where a press may drag it, and the picture that follows.
            const float top = std::max(cb.y - scrollY, listView.y), bottom = std::min(cb.bottom() - scrollY, listView.bottom());
            if (bottom > top) rowBoxes_.push_back({"clip:" + std::to_string(idx), {cb.x, top, cb.w, bottom - top}});

            // Row 1: Type Icon + Type Label + "On clipboard" badge + Delete button
            float iy = cb.y + pad;
            const bool isLink = c.kind == "text" && !c.rich() && c.textFile.empty() && svc::clip::isLink(c.text);
            const bool isEmail = c.kind == "text" && !c.rich() && c.textFile.empty() && svc::clip::isEmail(c.text);
            const std::string typeIconName = c.kind == "image" ? "image-x-generic"
                : c.kind == "files" ? (c.urls.empty() ? "text-x-generic" : guessIconForPath(urlToLocalPath(c.urls.front()), false))
                : isEmail ? "message-rfc822"
                : (c.rich() || isLink ? "text-html" : "text-x-generic");
            const Box tIconBox{cb.x + pad, iy + 2.f, 18.f, 18.f};
            if (sk_sp<SkImage> mimg = mimeIconImage(typeIconName)) {
                ui_.canvas()->drawImageRect(mimg, tIconBox.sk(), kSampling);
            } else {
                glyph(ui_, c.kind == "image" ? "image" : c.kind == "files" ? "folder" : isEmail ? "mail" : isLink ? "link" : "notes",
                      tIconBox.cx(), tIconBox.cy(), 16.f, P.colorOnSurfaceVariant);
            }

            const std::string kindStr = c.kind == "image" ? "Image"
                : c.kind == "files" ? (c.urls.size() == 1 ? "File" : std::to_string(c.urls.size()) + " files")
                : c.rich() ? "Markdown (from HTML)" : isEmail ? "Email" : isLink ? "Link"
                : !c.textFile.empty() ? "Long text" : "Text";
            text(ui_, kindStr, tIconBox.right() + 6.f, midBaseline(ui_, type::labelSmall.px(11), iy, headerRowH),
                 type::labelSmall.px(11), P.colorOnSurfaceVariant);

            float rightX = cb.right() - pad;
            if (!clipRemote_) {
                const float delA = ui_.ease("cdel:" + c.hash, cardHov ? 1.f : 0.f, "quick");
                const Box delBox{rightX - 24.f, iy - 1.f, 24.f, 24.f};
                if (delA > 0.01f) {
                    IconButtonSpec dSpec;
                    dSpec.icon = "close";
                    dSpec.size = 24.f;
                    dSpec.iconSize = 14.f;
                    dSpec.radius = 12.f;
                    dSpec.tip = "Remove from history";
                    dSpec.iconColor = fade(P.colorOnSurfaceVariant, delA);
                    iconButton(ui_, delId, delBox.x, delBox.y, dSpec);
                } else {
                    ui_.hit(delId, delBox, 12.f, kClick);
                }
                rightX -= 26.f;
            }

            if (isActive) {
                const float lblW = textWidth(ui_, "On clipboard", type::labelSmall.px(10));
                const float badgeW = lblW + 22.f;
                const Box badge{rightX - badgeW, iy + 2.f, badgeW, 18.f};
                fill(ui_, badge, 9.f, P.primary);
                glyph(ui_, "check", badge.x + 11.f, badge.cy(), 12.f, P.colorOnPrimary);
                text(ui_, "On clipboard", badge.x + 18.f, midBaseline(ui_, type::labelSmall.px(10), badge.y, badge.h),
                     type::labelSmall.px(10), P.colorOnPrimary);
            }

            iy += headerRowH + 6.f;

            // Row 2: Payload
            if (c.kind == "text") {
                const float lh = lineHeight(ui_, type::bodySmall.px(12));
                lines(ui_, textLines, cb.x + pad, iy + midBaseline(ui_, type::bodySmall.px(12), 0, lh),
                      lh, type::bodySmall.px(12), P.colorOnSurface);
                iy += payloadH;
            } else if (c.kind == "image") {
                const Box imgBg{cb.x + pad, iy, cw, 130.f};
                fill(ui_, imgBg, 8.f, P.surfaceContainerLowest);
                if (sk_sp<SkImage> img = clipImage(c.imageFile)) {
                    const Box dst = imgBg.inset(4.f);
                    const SkRect srcRect = SkRect::MakeIWH(img->width(), img->height());
                    const SkRect fitRect = aspectFitDest(srcRect, dst.sk());
                    ui_.canvas()->save();
                    ui_.canvas()->clipRRect(SkRRect::MakeRectXY(imgBg.sk(), 8.f, 8.f), true);
                    ui_.canvas()->drawImageRect(img, srcRect, fitRect, kSampling, nullptr, SkCanvas::kStrict_SrcRectConstraint);
                    ui_.canvas()->restore();
                }
                iy += 130.f + 6.f;
                const size_t sl = c.mime.find('/');
                std::string fmt = sl != std::string::npos ? c.mime.substr(sl + 1) : "PNG";
                for (char &ch : fmt) ch = char(std::toupper(static_cast<unsigned char>(ch)));
                const std::string details = c.text + " · " + fmt + " · " + formatBytes(c.bytes);
                label(ui_, details, {cb.x + pad, iy, cw, lineHeight(ui_, type::bodySmall.px(11))},
                      type::bodySmall.px(11), P.colorOnSurface);
                iy += lineHeight(ui_, type::bodySmall.px(11));
            } else if (c.kind == "files") {
                const size_t shownF = std::min<size_t>(4, c.urls.size());
                for (size_t fi = 0; fi < shownF; ++fi) {
                    const std::string lp = urlToLocalPath(c.urls[fi]);
                    const Box fb{cb.x + pad, iy, 16.f, 16.f};
                    if (sk_sp<SkImage> fimg = mimeIconImage(guessIconForPath(lp, false))) {
                        ui_.canvas()->drawImageRect(fimg, fb.sk(), kSampling);
                    } else {
                        glyph(ui_, "description", fb.cx(), fb.cy(), 14.f, P.colorOnSurfaceVariant);
                    }
                    label(ui_, elidedMiddle(ui_, baseName(lp), type::bodySmall.px(12), cw - 22.f),
                          {cb.x + pad + 22.f, iy, cw - 22.f, 16.f}, type::bodySmall.px(12), P.colorOnSurface);
                    iy += 19.f;
                }
                if (c.urls.size() > 4) {
                    text(ui_, "+ " + std::to_string(c.urls.size() - 4) + " more",
                         cb.x + pad + 22.f, iy + 11.f, type::bodySmall.px(11), P.colorOnSurfaceVariant);
                    iy += 17.f;
                }
            }

            iy += 6.f;

            // Row 3: App icon + App Name + "Copied HH:MM"
            float fxPos = cb.x + pad;
            if (clipAll_ && !clipRemote_) {
                const Box aIcon{fxPos, iy + 1.f, 12.f, 12.f};
                icons_.draw(ui_, appIconFor(c.appId), aIcon.sk(), AppIcons::Fx{});
                fxPos += 17.f;
            }
            const std::string meta = (clipRemote_ ? c.appId + (!c.html.empty() ? " · HTML text · " : " · ")
                : (clipAll_ ? appNameFor(c.appId) + " · " : "")) + "Copied " + copiedAt(c.time);
            label(ui_, meta, {fxPos, iy, cb.right() - pad - fxPos, footerRowH},
                  type::bodySmall.px(10), P.colorOnSurfaceVariant);

            cy += cardH + 4.f;
            totalH += cardH + 4.f;
        }
    }

    if (totalH > listView.h + 1) {
        const float bh = std::max(24.f, listView.h * listView.h / totalH);
        const float by = listView.y + (listView.h - bh) * (scrollY / std::max(1.f, totalH - listView.h));
        fill(ui_, {kW - 7.f, by, 3.f, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.45f));
    }

    return totalH;
}

float WidgetsPopout::drawShelf(kit::Box view, float &scrollY) {
    const Palette &P = ui_.pal();
    float y = view.y;

    if (!shelf_.empty()) {
        const std::string header = std::to_string(shelf_.size()) + (shelf_.size() == 1 ? " file" : " files") + " on the desktop";
        text(ui_, header, view.x + 4.f, midBaseline(ui_, type::bodySmall.px(11), y, 16.f),
             type::bodySmall.px(11), P.colorOnSurfaceVariant);
        y += 22.f;
    }

    const Box listView{view.x, y, view.w, std::max(0.f, view.bottom() - y)};

    if (shelf_.empty()) {
        const float cy = listView.cy() - 28.f;
        glyph(ui_, "push_pin", listView.cx(), cy, 36.f, fade(P.colorOnSurfaceVariant, 0.6f));
        text(ui_, "The desktop shelf is empty", listView.cx(), cy + 32.f, type::titleSmall.px(13), P.colorOnSurface, Align::Center);
        auto bLines = wrap(ui_, "Drop files here to list them on the desktop. Removing them from the list never deletes the file.",
                           type::bodySmall.px(11), listView.w - 48.f, 3);
        lines(ui_, bLines, listView.cx(), cy + 50.f, lineHeight(ui_, type::bodySmall.px(11)),
              type::bodySmall.px(11), P.colorOnSurfaceVariant, Align::Center);
    }

    std::vector<FileItem> items;
    items.reserve(shelf_.size());
    for (const auto &s : shelf_) {
        items.push_back({
            s.path, s.name, s.icon,
            (s.exists ? "" : "Missing · ") + appNameFor(s.appId),
            s.comment, s.mime, s.mtime * 1000, s.mtime, s.size, s.thumbable, s.exists, true
        });
    }

    scrollY = std::clamp(scrollY, 0.f, std::max(0.f, shelfContentH_ - listView.h));
    float totalH = 0;
    if (!items.empty()) {
        Ui::Scope clip(ui_, listView);
        Ui::Scope sc(ui_, listView, 0, -scrollY);
        totalH = drawFileRows(items, "shelf", listView, listView.y, true);
    }

    if (totalH > listView.h + 1) {
        const float bh = std::max(24.f, listView.h * listView.h / totalH);
        const float by = listView.y + (listView.h - bh) * (scrollY / std::max(1.f, totalH - listView.h));
        fill(ui_, {kW - 7.f, by, 3.f, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.45f));
    }

    if (dropHover_) {
        const Box db = view.inset(2.f);
        rect(ui_, db, 12.f, fade(P.primary, 0.08f), 1.5f, P.primary);
        const Box pill{db.cx() - 92.f, db.cy() - 16.f, 184.f, 32.f};
        fill(ui_, pill, 16.f, P.primaryContainer);
        label(ui_, "Drop to pin on the desktop", pill, type::labelMedium, P.colorOnPrimaryContainer, Align::Center);
    }

    return totalH;
}

float WidgetsPopout::drawFiles(kit::Box view, float &scrollY) {
    const Palette &P = ui_.pal();

    if (files_.empty()) {
        const float cy = view.cy() - 28.f;
        glyph(ui_, "folder_open", view.cx(), cy, 36.f, fade(P.colorOnSurfaceVariant, 0.6f));
        text(ui_, "No files from " + appName_ + " yet", view.cx(), cy + 32.f, type::titleSmall.px(13), P.colorOnSurface, Align::Center);
        auto bLines = wrap(ui_, "Downloads, documents and pictures it saves, and screenshots or recordings of it, show up here.",
                           type::bodySmall.px(11), view.w - 48.f, 3);
        lines(ui_, bLines, view.cx(), cy + 50.f, lineHeight(ui_, type::bodySmall.px(11)),
              type::bodySmall.px(11), P.colorOnSurfaceVariant, Align::Center);
        return 0;
    }

    scrollY = std::clamp(scrollY, 0.f, std::max(0.f, filesContentH_ - view.h));
    float totalH = 0;
    {
        Ui::Scope clip(ui_, view);
        Ui::Scope sc(ui_, view, 0, -scrollY);
        totalH = drawFileRows(files_, "files", view, view.y, false);
    }

    if (totalH > view.h + 1) {
        const float bh = std::max(24.f, view.h * view.h / totalH);
        const float by = view.y + (view.h - bh) * (scrollY / std::max(1.f, totalH - view.h));
        fill(ui_, {kW - 7.f, by, 3.f, bh}, 1.5f, fade(P.colorOnSurfaceVariant, 0.45f));
    }

    return totalH;
}

float WidgetsPopout::drawFileRows(const std::vector<FileItem> &items, const std::string &prefix,
                                  kit::Box view, float startY, bool onShelf) {
    const Palette &P = ui_.pal();
    const float rowW = view.w - ((onShelf ? shelfContentH_ : filesContentH_) > view.h + 1 ? 8.f : 0.f);
    float cy = startY;
    const float lhTitle = lineHeight(ui_, type::bodySmall.px(12));
    const float lhSub = lineHeight(ui_, type::bodySmall.px(10));
    const float lhCom = lineHeight(ui_, type::bodySmall.px(11));

    for (size_t i = 0; i < items.size(); ++i) {
        const FileItem &it = items[i];
        const std::string itemId = prefix + "_item:" + std::to_string(i);
        const std::string revId = prefix + "_reveal:" + std::to_string(i);
        const std::string rmId = prefix + "_rm:" + std::to_string(i);
        const std::string comId = prefix + "_comment:" + std::to_string(i);

        const bool hov = ui_.hovered(itemId) || ui_.hovered(revId) || ui_.hovered(rmId) || ui_.hovered(comId);
        const float actW = onShelf ? 68.f : 40.f;
        const float textW = std::max(0.f, rowW - 50.f - (hov ? actW : 10.f));

        std::vector<std::string> comLines;
        if (!it.comment.empty()) {
            comLines = wrap(ui_, it.comment, type::bodySmall.px(11), textW - 17.f, 3);
        }
        const float comH = comLines.empty() ? 0.f : (3.f + float(comLines.size()) * lhCom);
        const float textColH = lhTitle + 1.f + lhSub + comH;
        const float rowH = std::max(48.f, textColH + 14.f);

        const Box rb{view.x, cy, rowW, rowH};
        if (rb.bottom() >= view.y && rb.y <= view.bottom()) {
            const float scrollOff = onShelf ? shelfScroll_ : filesScroll_;
            rowBoxes_.push_back({prefix + ":" + std::to_string(i), rb.moved(0, -scrollOff)});

            stateLayer(ui_, itemId, rb, 10.f, P.colorOnSurface);

            // Left 32x32 Thumbnail or Icon + Filetype Badge
            const Box iconBox{rb.x + 8.f, rb.y + 8.f, 32.f, 32.f};
            const float icOpacity = it.exists ? 1.f : 0.4f;
            bool drewThumb = false;
            if (it.isImage && it.exists) {
                bool needWake = false;
                ThumbInfo ti = thumbs_.get(it.path, it.mime, it.mtimeSec, it.size, needWake);
                if (needWake) ui_.wake();
                if (ti.image) {
                    SkPaint tp;
                    tp.setAlphaf(icOpacity);
                    const SkRect srcR = SkRect::MakeIWH(ti.image->width(), ti.image->height());
                    const SkRect cropR = aspectFillCrop(srcR, iconBox.sk());
                    ui_.canvas()->save();
                    ui_.canvas()->clipRRect(SkRRect::MakeRectXY(iconBox.sk(), 6.f, 6.f), true);
                    ui_.canvas()->drawImageRect(ti.image, cropR, iconBox.sk(), kSampling, &tp, SkCanvas::kStrict_SrcRectConstraint);
                    ui_.canvas()->restore();
                    drewThumb = true;

                    // 18x18 filetype badge at bottom-right (-4, -4)
                    const Box badge{iconBox.right() - 14.f, iconBox.bottom() - 14.f, 18.f, 18.f};
                    fill(ui_, badge, 5.f, P.surfaceContainerHigh);
                    const Box bInner = badge.inset(2.f);
                    if (sk_sp<SkImage> mimg = mimeIconImage(it.icon)) {
                        ui_.canvas()->drawImageRect(mimg, bInner.sk(), kSampling);
                    } else {
                        glyph(ui_, "image", bInner.cx(), bInner.cy(), 12.f, P.colorOnSurfaceVariant);
                    }
                }
            }
            if (!drewThumb) {
                if (sk_sp<SkImage> mimg = mimeIconImage(it.icon)) {
                    SkPaint tp;
                    tp.setAlphaf(icOpacity);
                    ui_.canvas()->drawImageRect(mimg, iconBox.sk(), kSampling, &tp);
                } else {
                    glyph(ui_, it.isImage ? "image" : "description", iconBox.cx(), iconBox.cy(), 24.f,
                          fade(P.colorOnSurfaceVariant, icOpacity));
                }
            }

            // Middle Text Column (vertically centered in rowH)
            const float ty0 = rb.y + (rowH - textColH) * 0.5f;
            const float tx = rb.x + 50.f;
            text(ui_, elidedMiddle(ui_, it.name, type::bodySmall.px(12), textW),
                 tx, ty0 + midBaseline(ui_, type::bodySmall.px(12), 0, lhTitle),
                 type::bodySmall.px(12), fade(P.colorOnSurface, it.exists ? 1.f : 0.5f));

            const std::string sub = onShelf ? it.source : (it.source + " · " + timeAgo(it.modified));
            label(ui_, sub, {tx, ty0 + lhTitle + 1.f, textW, lhSub},
                  type::bodySmall.px(10), P.colorOnSurfaceVariant);

            if (!comLines.empty()) {
                const float cyCom = ty0 + lhTitle + 1.f + lhSub + 3.f;
                const Box comBox{tx, cyCom, textW, float(comLines.size()) * lhCom};
                ui_.hit(comId, comBox, 4.f, kClick);
                glyph(ui_, "comment", tx + 6.f, cyCom + lhCom * 0.5f, 12.f, P.primary);

                SkFont cf(gpu_.ui(SkFontStyle::kNormal_Weight), 11.f);
                cf.setSkewX(-0.18f);
                cf.setSubpixel(true);
                cf.setHinting(SkFontHinting::kSlight);
                SkPaint cp;
                cp.setColor4f(sk(P.colorOnSurface));
                float lineY = cyCom + midBaseline(ui_, type::bodySmall.px(11), 0, lhCom);
                for (const auto &cl : comLines) {
                    auto shaped = gpu_.shapeText(cl, cf);
                    if (shaped.blob) ui_.canvas()->drawTextBlob(shaped.blob, tx + 17.f, lineY, cp);
                    lineY += lhCom;
                }
            }

            // Right Hover Action Buttons
            const float actA = ui_.ease(prefix + "act:" + std::to_string(i), hov ? 1.f : 0.f, "quick");
            float ax = rb.right() - 10.f - 26.f;
            if (onShelf) {
                const Box rmBox{ax, rb.y + 11.f, 26.f, 26.f};
                if (actA > 0.01f) {
                    IconButtonSpec b;
                    b.icon = "close", b.size = 26.f, b.iconSize = 15.f, b.radius = 13.f;
                    b.tip = "Remove from shelf (keeps the file)";
                    b.iconColor = fade(P.colorOnSurfaceVariant, actA);
                    iconButton(ui_, rmId, rmBox.x, rmBox.y, b);
                } else {
                    ui_.hit(rmId, rmBox, 13.f, kClick);
                }
                ax -= 30.f;
            }
            const Box revBox{ax, rb.y + 11.f, 26.f, 26.f};
            if (actA > 0.01f) {
                IconButtonSpec b;
                b.icon = "folder_open", b.size = 26.f, b.iconSize = 15.f, b.radius = 13.f;
                b.tip = "Show in folder";
                b.iconColor = fade(P.colorOnSurfaceVariant, actA);
                iconButton(ui_, revId, revBox.x, revBox.y, b);
            } else {
                ui_.hit(revId, revBox, 13.f, kClick);
            }
        }
        cy += rowH + 2.f;
    }
    return cy - startY;
}

}  // namespace stillwater::ui
