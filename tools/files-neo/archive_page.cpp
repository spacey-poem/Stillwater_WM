// An archive's item page: the document page (doc_page.cpp) with what's inside where the document
// goes, and the answers first; the panel (actions, About, tags and a note, where it came from,
// related) is the document page's, with What's in it, Largest inside and Check it:
//
//   ┌──────────────────────────────────────┐  ┌──────────────────────┐
//   │ ✓ Extracted already  [Open “Lisbon”] │  │ ▣ ZIP ARCHIVE         │
//   │ ⓘ 412 loose files: a new folder      │  │ [Extract to “X”] …    │
//   │ ┌ Lisbon 2019.zip › 2019 ──────────┐ │  ├──────────────────────┤
//   │ │ Name          Size  Packed  Date │ │  │ About  412 1.9 GB 98% │
//   │ │ ▢ IMG_2041.jpg 4 MB ▃ 98%   2019 │ │  │ What's in it ▇▇▇▅▁    │
//   │ │ … (a click: a peek below)        │ │  │ Largest inside        │
//   │ └──────────────────────────────────┘ │  │ Check it  [Test]      │
//   └──────────────────────────────────────┘  └──────────────────────┘
//
// Read by archive_info.hpp on a thread (7-Zip's listing; nothing is unpacked), with the passwords
// Files keeps tried; a password typed here is kept the same way. A comic book shows its pages. Browse
// and Extract go through myshell-archive (archives.hpp), as the folder view's do.
#include "app.hpp"
#include "folder_survey.hpp"
#include "picker.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkData.h"
#include "include/core/SkImage.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <thread>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;
namespace fs = std::filesystem;

std::vector<std::string> pageWrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines);  // page.cpp

namespace {

constexpr float kRowH = 34.f;
constexpr size_t kPeekPicture = 40u << 20, kPeekText = 64u << 10;

std::string lowerOf(std::string s) {
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string baseName(const std::string &p) {
    const size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}
std::string count(int64_t n) {
    std::string s = std::to_string(n);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}
std::string plural(int64_t n, const char *one, const char *many) { return count(n) + " " + (n == 1 ? one : many); }
std::string bytes(int64_t b) { return FsModel::formatSize(std::max<int64_t>(0, b), false); }
std::string dateOf(int64_t sec) {
    if (sec <= 0) return {};
    const time_t t = time_t(sec);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%-d %b %Y", &tm);
    return buf;
}

bool isPictureName(const std::string &n) {
    const std::string l = lowerOf(n);
    for (const char *e : {".jpg", ".jpeg", ".png", ".webp", ".gif", ".bmp"})
        if (l.size() > std::strlen(e) && l.compare(l.size() - std::strlen(e), std::strlen(e), e) == 0) return true;
    return false;
}
bool isTextName(const std::string &n) {
    const std::string l = lowerOf(n);
    const size_t dot = l.rfind('.');
    const std::string e = dot == std::string::npos ? std::string() : l.substr(dot + 1);
    static const char *const kText[] = {"txt", "md", "c", "cc", "cpp", "h", "hpp", "py", "rs", "go", "js", "ts", "json", "toml",
                                        "yaml", "yml", "xml", "html", "css", "sh", "cmake", "ini", "conf", "cfg", "log", "csv",
                                        "lua", "java", "kt", "rb", "php", "sql", "nfo", "diz", "srt", "lrc", "cue"};
    for (const char *t : kText) if (e == t) return true;
    const std::string b = baseName(l);
    return b == "readme" || b == "license" || b == "copying" || b == "makefile" || b == "changelog" || b == "authors";
}

// A glyph for an item, by its kind (folder_survey's)
const char *glyphFor(const arch::Item &it) {
    if (it.isDir) return "folder";
    switch (survey::kindOf(baseName(it.path))) {
    case survey::Archives: return "folder_zip";
    case survey::Installers: return "install_desktop";
    case survey::Videos: return "movie";
    case survey::Images: return "image";
    case survey::Audio: return "music_note";
    case survey::Documents: return "description";
    case survey::Code: return "code";
    default: return "draft";
    }
}
Rgba kindColor(int k) {
    static const Rgba c[] = {{0.55f, 0.45f, 0.75f, 1.f}, {0.80f, 0.45f, 0.25f, 1.f}, {0.48f, 0.29f, 0.72f, 1.f}, {0.18f, 0.49f, 0.42f, 1.f},
                             {0.85f, 0.55f, 0.20f, 1.f}, {0.75f, 0.24f, 0.17f, 1.f}, {0.24f, 0.43f, 0.66f, 1.f}, {0.40f, 0.42f, 0.45f, 1.f}};
    return c[std::clamp(k, 0, 7)];
}

sk_sp<SkImage> decodePicture(const std::string &data, int maxSide) {
    if (data.empty()) return nullptr;
    auto img = SkImages::DeferredFromEncodedData(SkData::MakeWithCopy(data.data(), data.size()));
    if (!img) return nullptr;
    const int w = img->width(), h = img->height();
    if (std::max(w, h) > maxSide) {
        const float s = float(maxSide) / float(std::max(w, h));
        SkBitmap bm;
        if (bm.tryAllocN32Pixels(std::max(1, int(w * s)), std::max(1, int(h * s))) &&
            img->scalePixels(bm.pixmap(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear))) {
            bm.setImmutable();
            return bm.asImage();
        }
    }
    auto r = img->makeRasterImage(nullptr);
    return r ? r : img;
}

// What a peek's thread needs of the archive (the list stays behind)
arch::Info peekInfo(const arch::Info &in) {
    arch::Info p;
    p.compressedTar = in.compressedTar;
    p.password = in.password;
    return p;
}

// Files' own picker for a folder (another process, as the portal starts it): its path, or ""
std::string pickFolder(const std::string &start) {
    char self[4096];
    const ssize_t n = ::readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) return {};
    self[n] = '\0';
    picker::Request req;
    req.mode = "folder";
    req.directory = true;
    req.title = "Extract to";
    req.acceptLabel = "Extract here";
    req.folder = start;
    int in[2], out[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, in) < 0) return {};
    if (::pipe2(out, O_CLOEXEC) < 0) { ::close(in[0]); ::close(in[1]); return {}; }
    const pid_t pid = ::fork();
    if (pid < 0) {
        for (int fd : {in[0], in[1], out[0], out[1]}) ::close(fd);
        return {};
    }
    if (pid == 0) {
        const int a = ::fcntl(in[1], F_DUPFD, 10), b = ::fcntl(out[1], F_DUPFD, 10);
        ::dup2(a, 0);
        ::dup2(b, 3);
        const char *argv[] = {self, "--pick", "3", nullptr};
        ::execv(self, const_cast<char *const *>(argv));
        ::_exit(127);
    }
    ::close(in[1]);
    ::close(out[1]);
    const std::string text = req.serialize();
    for (size_t at = 0; at < text.size();) {
        const ssize_t w = ::send(in[0], text.data() + at, text.size() - at, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        at += size_t(w);
    }
    ::close(in[0]);
    std::string answer;
    char buf[4096];
    for (;;) {
        const ssize_t r = ::read(out[0], buf, sizeof buf);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        answer.append(buf, size_t(r));
    }
    ::close(out[0]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    picker::Result res;
    if (!picker::Result::parse(answer, &res) || !res.accepted || res.paths.empty()) return {};
    return res.paths[0];
}

void wipe(std::string &s) { std::fill(s.begin(), s.end(), '\0'); s.clear(); }

}  // namespace

// ── Reading ──

void App::archiveRequest(const FileItem &f) {
    const std::string key = f.path + "\n" + std::to_string(f.mtimeSec) + "." + std::to_string(f.sizeBytes) + "#" + std::to_string(page_.archAttempt);
    if (page_.arch && page_.arch->key == key) return;
    if (page_.arch) page_.arch->cancel = true;
    auto box = std::make_shared<ItemPage::ArchBox>();
    box->key = key;
    box->path = f.path;
    box->reading = true;
    box->typed = !page_.archTyped.empty();
    page_.arch = box;
    std::string typed = page_.archTyped;
    wipe(page_.archTyped);
    std::thread([box, path = f.path, typed, known = archives_.passwordsFor(f.path), wake = wakeFn()]() mutable {
        std::vector<std::string> pw;
        if (!typed.empty()) pw.push_back(typed);
        else pw = known();
        arch::Info info = arch::read(path, pw, !typed.empty());
        for (auto &p : pw) wipe(p);
        wipe(typed);
        if (box->cancel) return;
        const bool check = info.checksum.state == arch::Checksum::Checking;
        const arch::Checksum found = info.checksum;
        {
            std::lock_guard lk(box->mu);
            box->info = std::move(info);
            box->have = true;
            box->reading = false;
        }
        wake();
        if (!check) return;
        const arch::Checksum done = arch::checksum(path, found);
        if (box->cancel) return;
        {
            std::lock_guard lk(box->mu);
            box->info.checksum = done;
        }
        wake();
    }).detach();
}

void App::archivePoll() {
    {
        auto j = page_.archPick;
        std::lock_guard lk(j->mu);
        if (j->done) {
            j->done = false;
            if (!j->picked.empty() && page_.arch) {
                bool loose = true;
                {
                    std::lock_guard al(page_.arch->mu);
                    loose = page_.arch->info.oneFolder.empty();
                }
                extractArchives({j->path}, loose, j->picked);
            }
            dirty_ = true;
        }
    }
    // A password typed here that opened it: kept, as Browse keeps one
    if (auto box = page_.arch) {
        std::lock_guard lk(box->mu);
        if (box->have && box->typed && box->info.passwordUsed == 0 && !box->info.password.empty()) {
            if (page_.docUi.archRemember) archives_.remember(box->path, box->info.password);
            box->info.passwordUsed = -2;  // once
        }
    }
}

std::vector<App::MenuEntry> App::archiveLead(const FileItem &f) {
    std::vector<MenuEntry> lead;
    std::string label = "Extract";
    bool locked = false;
    if (auto box = page_.arch; box && box->path == f.path) {
        std::lock_guard lk(box->mu);
        if (box->have && box->info.error.empty()) {
            const auto &in = box->info;
            label = !in.oneFolder.empty() ? "Extract here" : "Extract to “" + in.extractInto + "”";
            locked = in.needsPassword;
        }
    }
    if (!locked) lead.push_back({"page/arch/extract", label, "unarchive", ""});
    lead.push_back({"page/arch/browse", "Browse as a folder", "folder_open", "Enter"});
    if (!locked) lead.push_back({"page/arch/extractto", "Extract to…", "drive_file_move", ""});
    return lead;
}

// ── The stage: notices, then the list (or a comic's pages) ──

void App::archivePreview(const FileItem *f, kit::Box pv, bool live, bool front) {
    const auto &P = ui_.pal();
    auto &du = page_.docUi;
    const std::string pre = live ? "" : "peek/";
    const Rgba muted = P.colorOnSurfaceVariant;
    fill(ui_, pv, 20.f, P.dark ? P.surfaceContainerLow : P.surfaceContainer);
    if (live) du.pvBox = pv;
    if (!front) {
        kit::icon(ui_, f->icon, pv.cx(), pv.cy(), 120.f);
        return;
    }
    archiveRequest(*f);
    if (live) archivePoll();
    auto box = page_.arch;
    bool have = false;
    arch::Info *inp = nullptr;
    std::unique_lock lk(box->mu);
    have = box->have;
    inp = &box->info;
    const arch::Info &in = *inp;
    Ui::Scope clip(ui_, pv);

    if (!have) {
        glyph(ui_, "folder_zip", pv.cx(), pv.cy() - 18.f, 56, fade(muted, 0.6f));
        text(ui_, "Reading the archive…", pv.cx(), pv.cy() + 30.f, type::bodyLarge, muted, Align::Center);
        return;
    }
    if (!in.error.empty()) {
        glyph(ui_, "error", pv.cx(), pv.cy() - 30.f, 56, P.errorColor);
        const auto ls = pageWrapText(ui_, in.error, type::bodyLarge, std::min(pv.w - 80.f, 520.f), 4);
        float ty = pv.cy() + 20.f;
        for (const auto &l : ls) { text(ui_, l, pv.cx(), ty, type::bodyLarge, P.colorOnSurface, Align::Center); ty += 22.f; }
        return;
    }

    const float px = pv.x + 16.f, pw = pv.w - 32.f;
    float y = pv.y + 16.f;

    // ── Notices: what people ask first ──
    enum Tone { Info, Ok, Warn, Bad };
    struct Notice {
        Tone tone;
        std::string icon, title, detail;
        std::vector<std::pair<std::string, std::string>> acts;  // id, label (the first filled)
        bool password = false;
    };
    std::vector<Notice> notes;
    if (in.needsPassword)
        notes.push_back({Warn, "lock", in.wrongPassword ? "That isn’t its password" : "It needs its password to show what’s inside",
                         in.wrongPassword ? "Try again; the names inside are encrypted too." :
                                            "The names are encrypted too. The passwords Files keeps for archives didn’t open it.", {}, true});
    else if (in.contentEncrypted && in.password.empty())
        notes.push_back({Warn, "lock", in.wrongPassword ? "That isn’t its password" : "Its files are encrypted",
                         "The names show; opening, peeking and testing need the password.", {}, true});
    switch (in.checksum.state) {
    case arch::Checksum::Checking:
        notes.push_back({Info, "shield", "Checking it against " + baseName(in.checksum.file) + "…", in.checksum.algo + ", the checksum file beside it.", {}});
        break;
    case arch::Checksum::Match:
        notes.push_back({Ok, "verified_user", "Checksum matches",
                         baseName(in.checksum.file) + " beside it: " + in.checksum.algo + " " + in.checksum.want.substr(0, 8) + "…" +
                             in.checksum.want.substr(in.checksum.want.size() - 4) + ", the same.", {}});
        break;
    case arch::Checksum::Mismatch:
        notes.push_back({Bad, "gpp_bad", "Checksum doesn’t match",
                         baseName(in.checksum.file) + " says " + in.checksum.want.substr(0, 12) + "…, the file is " + in.checksum.got.substr(0, 12) +
                             "…: a damaged or different download.", {}});
        break;
    case arch::Checksum::NotListed:
        notes.push_back({Info, "shield", "Its checksum file doesn’t name it", baseName(in.checksum.file) + " beside it has no line for this file.", {}});
        break;
    case arch::Checksum::Failed:
        notes.push_back({Info, "shield", "Couldn’t check it", "Reading the archive for its checksum failed.", {}});
        break;
    case arch::Checksum::None: break;
    }
    if (!in.extracted.empty() && in.extractedOf > 0) {
        const std::string name = baseName(in.extracted);
        if (in.extractedHave >= in.extractedOf)
            notes.push_back({Ok, "check_circle", "Extracted already",
                             "“" + name + "” beside it has all " + plural(in.extractedOf, "file", "files") + ", the same names and sizes.",
                             {{"page/arch/openextracted", "Open “" + name + "”"}, {"page/arch/trash", "Move the archive to the trash"}}});
        else
            notes.push_back({Info, "folder", "Partly extracted",
                             count(in.extractedHave) + " of its " + plural(in.extractedOf, "file", "files") + " are in “" + name + "” beside it.",
                             {{"page/arch/openextracted", "Open “" + name + "”"}}});
    }
    if (in.unsafeCount > 0) {
        std::string names;
        for (const auto &u : in.unsafe) names += (names.empty() ? "" : ", ") + u;
        notes.push_back({Bad, "warning", plural(in.unsafeCount, "name would", "names would") + " land outside the folder",
                         names + ". Extract and Browse leave them out.", {}});
    }
    if (!in.missing.empty()) {
        std::string names;
        for (const auto &m : in.missing) names += (names.empty() ? "" : ", ") + m;
        notes.push_back({Bad, "broken_image", plural(int64_t(in.missing.size()), "part is", "parts are") + " missing", names + " should be beside it.", {}});
    } else if (!in.volumeError.empty()) {
        notes.push_back({Bad, "broken_image", "A part is missing", in.volumeError, {}});
    } else if (in.parts.size() > 1) {
        notes.push_back({Info, "layers", "In " + std::to_string(in.parts.size()) + " parts, all here",
                         baseName(in.parts.front()) + " to " + baseName(in.parts.back()) + ", " + bytes(in.fileSize) + " in all.", {}});
    }
    if (!in.needsPassword && !in.comic && in.oneFolder.empty() && in.topCount >= 2 && in.extracted.empty())
        notes.push_back({Info, "info", plural(in.topCount, "item", "items") + " loose at the top",
                         "Extract puts them in a new folder, “" + in.extractInto + "”, so they don’t scatter beside it.", {}});
    if (in.truncated) notes.push_back({Info, "info", "Only the first " + count(int64_t(arch::kMaxItems)) + " are listed", "Browse it as a folder for the rest.", {}});

    for (const auto &n : notes) {
        const Rgba tint = n.tone == Ok ? Rgba{0.25f, 0.65f, 0.40f, 1.f} : n.tone == Warn ? P.warningOrange : n.tone == Bad ? P.errorColor : P.primary;
        const float tx = px + 46.f, tw = pw - 46.f - 14.f;
        const auto ls = pageWrapText(ui_, n.detail, type::bodyMedium, tw, 3);
        float h = 12.f + 20.f + float(ls.size()) * 19.f + 12.f;
        if (!n.acts.empty()) h += 42.f;
        if (n.password) h += 48.f + 30.f;
        const Box nb{px, y, pw, h};
        fill(ui_, nb, 14.f, fade(tint, P.dark ? 0.16f : 0.12f));
        glyph(ui_, n.icon, px + 24.f, y + 24.f, 22, tint);
        text(ui_, elided(ui_, n.title, type::titleSmall, tw), tx, y + 12.f + 15.f, type::titleSmall, P.colorOnSurface);
        float ly = y + 12.f + 20.f + 14.f;
        for (const auto &l : ls) { text(ui_, l, tx, ly, type::bodyMedium, P.colorOnSurface); ly += 19.f; }
        float ay = y + 12.f + 20.f + float(ls.size()) * 19.f + 8.f;
        if (!n.acts.empty() && live) {
            float ax = tx;
            for (size_t k = 0; k < n.acts.size(); ++k) {
                PillSpec ps{.text = n.acts[k].second, .variant = k == 0 ? PillVariant::Filled : PillVariant::Tonal, .compact = true};
                const float aw = pillWidth(ui_, ps);
                if (ax > tx && ax + aw > tx + tw) break;
                pillButton(ui_, pre + n.acts[k].first, ax, ay, ps);
                ax += aw + 8.f;
            }
            ay += 42.f;
        }
        if (n.password && live) {
            const float bw = 88.f;
            textField(ui_, "page/arch/pw", {tx, ay, tw - bw - 8.f, 40.f}, du.props[0],
                      {.placeholder = "Password", .password = true, .revealable = true, .focused = focus_ == 8});
            pillButton(ui_, "page/arch/unlock", tx + tw - bw, ay + 4.f, {.text = "Open", .variant = PillVariant::Filled, .compact = true, .width = bw});
            ay += 48.f;
            const Box row{tx - 6.f, ay, std::min(tw, 300.f), 28.f};
            stateLayer(ui_, "page/arch/remember", row, 14.f, P.colorOnSurface, {.zoomHover = false});
            const Box ind{row.x + 8.f, row.cy() - 8.f, 16.f, 16.f};
            if (du.archRemember) { fill(ui_, ind, 4.f, P.primary); glyph(ui_, "check", ind.cx(), ind.cy(), 12, P.colorOnPrimary); }
            else stroke(ui_, ind, 4.f, 2.f, fade(muted, 0.7f));
            text(ui_, "Remember it in the keyring", ind.right() + 10.f, midBaseline(ui_, type::bodyMedium, row.y, row.h), type::bodyMedium, muted);
        }
        y += h + 10.f;
    }

    const Box rest{px, y, pw, std::max(160.f, pv.bottom() - 16.f - y)};
    if (in.needsPassword) {
        fill(ui_, rest, 16.f, P.dark ? P.surfaceContainer : P.surfaceContainerLowest);
        glyph(ui_, "lock", rest.cx(), rest.cy() - 14.f, 44, fade(muted, 0.6f));
        text(ui_, "The names inside are hidden until it’s opened", rest.cx(), rest.cy() + 26.f, type::bodyMedium, muted, Align::Center);
        return;
    }

    // ── A comic book: its pages ──
    if (in.comic && du.archBook && !in.comicInfo.pages.empty()) {
        const int pages = int(in.comicInfo.pages.size());
        du.archPage = std::clamp(du.archPage - du.archPage % 2, 0, std::max(0, (pages - 1) / 2 * 2));
        auto comic = page_.comic;
        if (!comic || comic->key != box->key) {
            comic = std::make_shared<ItemPage::ComicBox>();
            comic->key = box->key;
            page_.comic = comic;
        }
        // Pages come out one by one, on one thread (in a solid archive each costs the block)
        auto want = [&](int p) {
            if (p < 0 || p >= pages) return;
            std::lock_guard cl(comic->mu);
            if (comic->asked.count(p)) return;
            comic->asked.insert(p);
            comic->queue.push_back(p);
            if (comic->working) return;
            comic->working = true;
            std::vector<arch::Item> items;
            for (int k : in.comicInfo.pages) items.push_back(in.items[size_t(k)]);
            std::thread([comic, items = std::move(items), path = box->path, pi = peekInfo(in), wake = wakeFn()] {
                for (;;) {
                    int p;
                    {
                        std::lock_guard cl2(comic->mu);
                        if (comic->queue.empty()) { comic->working = false; return; }
                        p = comic->queue.front();
                        comic->queue.pop_front();
                    }
                    std::string data, err;
                    sk_sp<SkImage> img;
                    if (arch::peek(path, pi, items[size_t(p)], kPeekPicture, &data, &err)) img = decodePicture(data, 1600);
                    {
                        std::lock_guard cl2(comic->mu);
                        comic->pages[p] = img;
                    }
                    wake();
                }
            }).detach();
        };
        const float stripH = 96.f, barH = 40.f;
        const Box spread{rest.x, rest.y, rest.w, rest.h - stripH - barH - 10.f};
        const int two = du.archPage + 1 < pages && spread.w > spread.h * 0.9f ? 2 : 1;
        for (int k = 0; k < two; ++k) want(du.archPage + k);
        want(du.archPage + two);
        want(du.archPage + two + 1);
        std::map<int, sk_sp<SkImage>> got;
        {
            std::lock_guard cl(comic->mu);
            got = comic->pages;
        }
        // The spread: each page as tall as fits, side by side
        const float gap = 4.f;
        float pageW = (spread.w - gap * float(two - 1)) / float(two), pageH = spread.h;
        if (pageW / pageH > 2.f / 3.f) pageW = pageH * 2.f / 3.f; else pageH = pageW * 1.5f;
        float sx = spread.cx() - (pageW * float(two) + gap * float(two - 1)) / 2.f;
        for (int k = 0; k < two; ++k) {
            const Box pb{sx + float(k) * (pageW + gap), spread.cy() - pageH / 2.f, pageW, pageH};
            auto it = got.find(du.archPage + k);
            if (it != got.end() && it->second) {
                const auto &img = it->second;
                const float s = std::min(pb.w / float(img->width()), pb.h / float(img->height()));
                const Box d{pb.cx() - float(img->width()) * s / 2.f, pb.cy() - float(img->height()) * s / 2.f, float(img->width()) * s, float(img->height()) * s};
                ui_.canvas()->drawImageRect(img, d.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
            } else {
                fill(ui_, pb, 4.f, fade(P.colorOnSurface, 0.06f));
                if (it != got.end()) text(ui_, "Can’t show this page", pb.cx(), pb.cy(), type::bodyMedium, muted, Align::Center);
            }
        }
        const float by = spread.bottom() + 6.f;
        const std::string where = two == 2 ? "Pages " + std::to_string(du.archPage + 1) + "–" + std::to_string(du.archPage + 2) + " of " + std::to_string(pages)
                                           : "Page " + std::to_string(du.archPage + 1) + " of " + std::to_string(pages);
        // The pager sits in the middle, moved left as far as it must to keep clear of "List the files"
        PillSpec ls{.text = "List the files", .icon = "list", .variant = PillVariant::Text, .compact = true};
        const float lx = rest.right() - pillWidth(ui_, ls);
        const float mid = std::max(rest.x + 150.f, std::min(rest.cx(), lx - 24.f - 150.f));
        iconButton(ui_, "page/arch/prevpage", mid - 150.f, by, {.icon = "chevron_left", .size = 36, .enabled = du.archPage > 0, .tip = "Previous pages (←)"});
        text(ui_, where, mid, midBaseline(ui_, type::bodyMedium, by, 36.f), type::bodyMedium, muted, Align::Center);
        iconButton(ui_, "page/arch/nextpage", mid + 114.f, by, {.icon = "chevron_right", .size = 36, .enabled = du.archPage + two < pages, .tip = "Next pages (→)"});
        pillButton(ui_, "page/arch/list", lx, by + 2.f, ls);
        // The strip: the pages around these
        const float tw = 46.f, th = 69.f;
        const int fit = std::max(1, int((rest.w - 8.f) / (tw + 6.f)));
        const int first = std::clamp(du.archPage - fit / 2, 0, std::max(0, pages - fit));
        float tx = rest.cx() - float(std::min(fit, pages)) * (tw + 6.f) / 2.f;
        for (int p = first; p < std::min(pages, first + fit); ++p) {
            const Box tb{tx, spread.bottom() + barH + 14.f, tw, th};
            want(p);
            auto it = got.find(p);
            if (it != got.end() && it->second) {
                const auto &img = it->second;
                const float s = std::max(tb.w / float(img->width()), tb.h / float(img->height()));
                ui_.canvas()->save();
                ui_.canvas()->clipRRect(SkRRect::MakeRectXY(tb.sk(), 4.f, 4.f), true);
                ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(tb.cx() - float(img->width()) * s / 2.f, tb.cy() - float(img->height()) * s / 2.f,
                                                                  float(img->width()) * s, float(img->height()) * s),
                                            SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
                ui_.canvas()->restore();
            } else {
                fill(ui_, tb, 4.f, fade(P.colorOnSurface, 0.06f));
            }
            if (p >= du.archPage && p < du.archPage + two) stroke(ui_, tb.inset(-2.f), 6.f, 2.f, P.primary);
            if (live) stateLayer(ui_, "page/arch/pg/" + std::to_string(p), tb, 4.f, P.colorOnSurface, {.zoomHover = false});
            tx += tw + 6.f;
        }
        du.archListBox = {};
        return;
    }

    // ── The list ──
    const auto kidsIt = in.children.find(du.archDir);
    if (kidsIt == in.children.end()) du.archDir.clear();
    const std::vector<int> &kids = in.children.count(du.archDir) ? in.children.at(du.archDir) : std::vector<int>{};
    const bool peekOn = du.archSel >= 0 && du.archSel < int(in.items.size()) && !in.items[size_t(du.archSel)].isDir;
    const float headH = 46.f, colsH = 28.f, peekH = peekOn ? 104.f : 0.f;
    fill(ui_, rest, 16.f, P.dark ? P.surfaceContainer : P.surfaceContainerLowest);
    // Where in it: the archive, then each folder
    {
        float cx = rest.x + 12.f;
        const float cy = rest.y + 6.f;
        glyph(ui_, "folder_zip", cx + 10.f, cy + 17.f, 18, muted);
        cx += 26.f;
        std::vector<std::string> parts;
        for (size_t at = 0; at < du.archDir.size();) {
            size_t s = du.archDir.find('/', at);
            if (s == std::string::npos) s = du.archDir.size();
            parts.push_back(du.archDir.substr(at, s - at));
            at = s + 1;
        }
        std::vector<std::string> labels{f->label()};
        for (const auto &p : parts) labels.push_back(p);
        for (size_t k = 0; k < labels.size(); ++k) {
            const bool last = k + 1 == labels.size();
            const Font fnt = last ? type::bodyMedium.bold(600) : type::bodyMedium;
            const std::string l = elided(ui_, labels[k], fnt, 220.f);
            const float lw = textWidth(ui_, l, fnt) + 12.f;
            if (cx + lw > rest.right() - 140.f && !last) { cx += 0.f; }
            const Box cb{cx, cy + 2.f, lw, 30.f};
            if (!last && live) stateLayer(ui_, "page/arch/crumb/" + std::to_string(k), cb, 8.f, P.colorOnSurface, {.zoomHover = false});
            text(ui_, l, cb.x + 6.f, midBaseline(ui_, fnt, cb.y, cb.h), fnt, last ? P.colorOnSurface : P.primary);
            cx += lw;
            if (!last) { text(ui_, "›", cx + 2.f, midBaseline(ui_, type::bodyMedium, cb.y, cb.h), type::bodyMedium, muted); cx += 14.f; }
        }
        if (in.comic && !in.comicInfo.pages.empty()) {
            PillSpec ps{.text = "Pages", .icon = "auto_stories", .variant = PillVariant::Tonal, .compact = true};
            pillButton(ui_, "page/arch/book", rest.right() - 12.f - pillWidth(ui_, ps), cy + 4.f, ps);
        }
    }
    const float nameX = rest.x + 14.f, dateW = 104.f, packW = 86.f, sizeW = 78.f;
    const float dateX = rest.right() - 14.f - dateW, packX = dateX - 10.f - packW, sizeR = packX - 10.f;
    const bool narrow = rest.w < 560.f;
    {
        const float cy = rest.y + headH;
        fill(ui_, {rest.x, cy - 1.f, rest.w, 1.f}, 0, fade(P.outlineVariant, 0.35f));
        const float bl = midBaseline(ui_, type::labelMedium, cy, colsH);
        text(ui_, "Name", nameX, bl, type::labelMedium, muted);
        text(ui_, "Size", narrow ? rest.right() - 14.f : sizeR, bl, type::labelMedium, muted, Align::Right);
        if (!narrow) {
            text(ui_, "Packed", packX, bl, type::labelMedium, muted);
            text(ui_, "Modified", dateX, bl, type::labelMedium, muted);
        }
        fill(ui_, {rest.x, cy + colsH - 1.f, rest.w, 1.f}, 0, fade(P.outlineVariant, 0.35f));
    }
    const Box lb{rest.x, rest.y + headH + colsH, rest.w, rest.h - headH - colsH - peekH};
    if (live) du.archListBox = lb;
    du.archMax = std::max(0.f, float(kids.size()) * kRowH + 8.f - lb.h);
    du.archScroll = std::clamp(du.archScroll, 0.f, du.archMax);
    {
        Ui::Scope sc(ui_, lb);
        const int first = std::max(0, int(du.archScroll / kRowH));
        const int last = std::min(int(kids.size()), first + int(lb.h / kRowH) + 2);
        for (int r = first; r < last; ++r) {
            const int k = kids[size_t(r)];
            const arch::Item &it = in.items[size_t(k)];
            const Box row{lb.x + 4.f, lb.y + 4.f + float(r) * kRowH - du.archScroll, lb.w - 8.f, kRowH};
            if (du.archSel == k) fill(ui_, row, 8.f, fade(P.primary, P.dark ? 0.22f : 0.14f));
            else if (live) stateLayer(ui_, "page/arch/row/" + std::to_string(k), row, 8.f, P.colorOnSurface, {.zoomHover = false});
            if (live && du.archSel == k) ui_.hit("page/arch/row/" + std::to_string(k), row);
            const float bl = midBaseline(ui_, type::bodyMedium, row.y, row.h);
            glyph(ui_, glyphFor(it), nameX + 8.f, row.cy(), 18, it.isDir ? P.primary : muted);
            std::string name = baseName(it.path);
            const float nameW = (narrow ? rest.right() - 14.f - sizeW : sizeR - sizeW) - (nameX + 26.f) - 8.f - (it.encrypted ? 20.f : 0.f);
            const std::string shown = elided(ui_, name, type::bodyMedium, nameW);
            text(ui_, shown, nameX + 26.f, bl, type::bodyMedium, P.colorOnSurface);
            if (it.encrypted) glyph(ui_, "lock", nameX + 26.f + textWidth(ui_, shown, type::bodyMedium) + 12.f, row.cy(), 14, muted);
            if (it.isDir) {
                const auto ck = in.children.find(it.path);
                const size_t n = ck == in.children.end() ? 0 : ck->second.size();
                text(ui_, plural(int64_t(n), "item", "items"), narrow ? rest.right() - 14.f : sizeR, bl, type::bodySmall, muted, Align::Right);
            } else {
                text(ui_, it.size >= 0 ? bytes(it.size) : "", narrow ? rest.right() - 14.f : sizeR, bl, type::bodyMedium.tnum(), muted, Align::Right);
                if (!narrow && it.size > 0 && it.packed >= 0) {
                    const float r01 = std::clamp(float(it.packed) / float(it.size), 0.f, 1.f);
                    fill(ui_, {packX, row.cy() - 3.f, 40.f, 6.f}, 3.f, fade(P.colorOnSurface, 0.08f));
                    fill(ui_, {packX, row.cy() - 3.f, std::max(3.f, 40.f * r01), 6.f}, 3.f, fade(P.primary, 0.75f));
                    text(ui_, std::to_string(int(std::lround(r01 * 100.f))) + "%", packX + 46.f, bl, type::bodySmall, muted);
                }
            }
            if (!narrow) text(ui_, dateOf(it.mtime), dateX, bl, type::bodySmall, muted);
        }
        if (kids.empty()) text(ui_, "Nothing in this folder", lb.cx(), lb.y + 40.f, type::bodyMedium, muted, Align::Center);
    }

    // ── The peek: the picked file, a picture or its first lines ──
    if (peekOn) {
        const arch::Item &it = in.items[size_t(du.archSel)];
        const Box pb{rest.x, rest.bottom() - peekH, rest.w, peekH};
        fill(ui_, {pb.x, pb.y, pb.w, 1.f}, 0, fade(P.outlineVariant, 0.35f));
        const bool pic = isPictureName(it.path), txt = isTextName(it.path);
        const std::string key = box->key + "\n" + it.path;
        if ((pic || txt) && (!page_.archPeek || page_.archPeek->key != key)) {
            auto pk = std::make_shared<ItemPage::ArchPeek>();
            pk->key = key;
            page_.archPeek = pk;
            std::thread([pk, path = box->path, pi = peekInfo(in), item = it, pic, wake = wakeFn()] {
                std::string data, err;
                const bool ok = arch::peek(path, pi, item, pic ? kPeekPicture : kPeekText, &data, &err);
                sk_sp<SkImage> img;
                std::string text;
                int w = 0, h = 0;
                if (ok && pic) {
                    if (auto full = SkImages::DeferredFromEncodedData(SkData::MakeWithCopy(data.data(), data.size()))) { w = full->width(); h = full->height(); }
                    img = decodePicture(data, 360);
                } else if (ok) {
                    text = data.substr(0, 4096);
                }
                {
                    std::lock_guard pl(pk->mu);
                    pk->done = true;
                    pk->img = img;
                    pk->text = text;
                    pk->w = w;
                    pk->h = h;
                    pk->err = ok ? std::string() : item.size > int64_t(pic ? kPeekPicture : kPeekText) ? "Too big to peek at; Open shows it." : err;
                }
                wake();
            }).detach();
        }
        float tx = pb.x + 14.f;
        const float bw = 220.f;
        std::string err, ptext;
        sk_sp<SkImage> img;
        int iw = 0, ih = 0;
        bool done = false;
        if ((pic || txt) && page_.archPeek) {
            std::lock_guard pl(page_.archPeek->mu);
            done = page_.archPeek->done;
            img = page_.archPeek->img;
            ptext = page_.archPeek->text;
            err = page_.archPeek->err;
            iw = page_.archPeek->w;
            ih = page_.archPeek->h;
        }
        if (pic) {
            const Box tb{tx, pb.y + 12.f, 120.f, pb.h - 24.f};
            fill(ui_, tb, 8.f, Rgba{0.f, 0.f, 0.f, 0.85f});
            if (img) {
                const float s = std::min(tb.w / float(img->width()), tb.h / float(img->height()));
                ui_.canvas()->drawImageRect(img, SkRect::MakeXYWH(tb.cx() - float(img->width()) * s / 2.f, tb.cy() - float(img->height()) * s / 2.f,
                                                                  float(img->width()) * s, float(img->height()) * s),
                                            SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
            }
            tx = tb.right() + 14.f;
            text(ui_, elided(ui_, baseName(it.path), type::bodyMedium.bold(600), pb.right() - bw - tx), tx, pb.y + 36.f, type::bodyMedium.bold(600), P.colorOnSurface);
            const std::string sub = !err.empty() ? err : iw > 0 ? std::to_string(iw) + " × " + std::to_string(ih) + " · " + bytes(it.size) : done ? bytes(it.size) : "Taking it out…";
            text(ui_, elided(ui_, sub, type::bodySmall, pb.right() - bw - tx), tx, pb.y + 58.f, type::bodySmall, muted);
        } else if (txt) {
            Ui::Scope tc(ui_, {tx, pb.y + 8.f, pb.w - bw - 28.f, pb.h - 16.f});
            if (!err.empty()) text(ui_, err, tx, pb.y + 30.f, type::bodySmall, muted);
            else if (!done) text(ui_, "Taking it out…", tx, pb.y + 30.f, type::bodySmall, muted);
            else {
                float ly = pb.y + 24.f;
                size_t at = 0;
                for (int n = 0; n < 5 && at < ptext.size(); ++n) {
                    size_t e = ptext.find('\n', at);
                    if (e == std::string::npos) e = ptext.size();
                    std::string line = ptext.substr(at, e - at);
                    for (auto &c : line) if (c == '\t') c = ' ';
                    text(ui_, elided(ui_, line, type::bodySmall, pb.w - bw - 40.f), tx, ly, type::bodySmall, muted);
                    ly += 17.f;
                    at = e + 1;
                }
            }
        } else {
            text(ui_, elided(ui_, baseName(it.path), type::bodyMedium.bold(600), pb.w - bw - 40.f), tx, pb.y + 36.f, type::bodyMedium.bold(600), P.colorOnSurface);
            text(ui_, bytes(it.size) + " · no peek for this kind", tx, pb.y + 58.f, type::bodySmall, muted);
        }
        if (live) {
            PillSpec os{.text = "Show it", .icon = "folder_open", .variant = PillVariant::Tonal, .compact = true};
            const float ow = pillWidth(ui_, os);
            pillButton(ui_, "page/arch/showit", pb.right() - 14.f - ow, pb.cy() - 16.f, os);
            ui_.tip("page/arch/showit", "Opens the archive as a folder, at this file");
        }
    }
}

// ── The panel ──

void App::archiveAboutRows(const FileItem &f, std::vector<std::pair<std::string, std::string>> &bigs,
                           std::vector<std::pair<std::string, std::string>> &facts) {
    const std::string where = FsModel::collapseHome(fs::path(f.path).parent_path().string());
    auto box = page_.arch;
    if (!box || box->path != f.path) {
        facts = {{"Size", f.size}, {"Changed", f.modified}, {"Location", where}};
        return;
    }
    std::lock_guard lk(box->mu);
    const auto &in = box->info;
    if (!box->have || !in.error.empty()) {
        facts = {{"Size", f.size}, {"Changed", f.modified}, {"Location", where}};
        return;
    }
    if (in.needsPassword) {
        bigs.push_back({"?", "files"});
        bigs.push_back({bytes(in.fileSize), "packed"});
    } else {
        if (in.comic && !in.comicInfo.pages.empty()) bigs.push_back({count(int64_t(in.comicInfo.pages.size())), "pages"});
        else bigs.push_back({count(in.files), in.files == 1 ? "file" : "files"});
        bigs.push_back({bytes(in.unpacked), "unpacked"});
        // A ratio only when the archive is smaller than what it holds; a tiny one is mostly its own headers
        const int pct = in.unpacked > 0 ? int(std::lround(100.0 * double(in.fileSize) / double(in.unpacked))) : 0;
        if (in.unpacked > 0 && pct <= 100) bigs.push_back({std::to_string(std::max(pct, 1)) + "%", "packed size"});
        else bigs.push_back({bytes(in.fileSize), "packed"});
    }
    if (in.comic) {
        const auto &c = in.comicInfo;
        if (!c.series.empty()) facts.push_back({"Series", c.series + (c.number.empty() ? "" : " #" + c.number)});
        if (!c.title.empty()) facts.push_back({"Title", c.title});
        if (!c.writer.empty()) facts.push_back({"Writer", c.writer});
        if (!c.artist.empty()) facts.push_back({"Artist", c.artist});
        if (!c.published.empty()) facts.push_back({"Published", c.published});
    }
    std::string format = in.format;
    if (!in.method.empty() && in.method != in.type) format += ", " + in.method;
    if (in.solid) format += ", solid";
    facts.push_back({"Format", format});
    if (in.namesEncrypted) facts.push_back({"Encrypted", "The contents and the names"});
    else if (in.contentEncrypted) facts.push_back({"Encrypted", "The contents (the names show)"});
    if (!in.oneFolder.empty()) facts.push_back({"Inside", in.oneFolder + "/, one folder"});
    if (in.folders > 0 && in.oneFolder.empty()) facts.push_back({"Folders", count(in.folders)});
    if (in.newest > 0) facts.push_back({"Newest inside", dateOf(in.newest)});
    if (!in.comment.empty()) facts.push_back({"Comment", in.comment});
    facts.push_back({"Size", bytes(in.fileSize)});
    facts.push_back({"Changed", f.modified});
    if (!in.needsPassword) facts.push_back({"Browse", in.writable ? "Takes changes (saved into it)" : "Read-only"});
    facts.push_back({"Location", where});
}

float App::archiveCards(const FileItem &f, float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    auto box = page_.arch;
    if (!box || box->path != f.path) return y;
    std::unique_lock lk(box->mu);
    if (!box->have || !box->info.error.empty()) return y;
    const auto &in = box->info;
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const float cp = 18.f, inner = w - cp * 2.f, gap = 12.f;
    auto cardTitle = [&](float cy, const std::string &t, const std::string &right) {
        text(ui_, t, x + cp, cy + 16.f, type::titleSmall, P.colorOnSurface);
        if (!right.empty()) text(ui_, elided(ui_, right, type::bodySmall, inner * 0.6f), x + w - cp, cy + 16.f, type::bodySmall, muted, Align::Right);
    };

    if (!in.needsPassword && in.unpacked > 0) {
        // ── What's in it: bytes by kind ──
        std::vector<std::pair<int, int64_t>> kinds;
        for (int k = 0; k < 8; ++k) if (in.kindBytes[k] > 0) kinds.push_back({k, in.kindBytes[k]});
        std::sort(kinds.begin(), kinds.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
        std::vector<std::string> legend;
        for (const auto &[k, b] : kinds) {
            const int pct = int(std::lround(100.0 * double(b) / double(in.unpacked)));
            legend.push_back(std::string(survey::kindName(k)) + " " + (pct < 1 ? "<1" : std::to_string(pct)) + "%");
        }
        // The legend wraps
        float lx = 0.f;
        int lines = 1;
        for (const auto &l : legend) {
            const float lw = 14.f + textWidth(ui_, l, type::bodySmall) + 16.f;
            if (lx > 0.f && lx + lw > inner) { lx = 0.f; ++lines; }
            lx += lw;
        }
        const Box card{x, y, w, cp + 24.f + 20.f + float(lines) * 20.f + cp - 2.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "What’s in it", bytes(in.unpacked));
        float bx = x + cp;
        const float by = card.y + cp + 26.f;
        for (const auto &[k, b] : kinds) {
            const float bw = std::max(3.f, inner * float(double(b) / double(in.unpacked)) - 2.f);
            fill(ui_, {bx, by, bw, 10.f}, 4.f, kindColor(k));
            bx += bw + 2.f;
        }
        lx = x + cp;
        float ly = by + 30.f;
        for (size_t i = 0; i < kinds.size(); ++i) {
            const float lw = 14.f + textWidth(ui_, legend[i], type::bodySmall) + 16.f;
            if (lx > x + cp && lx + lw > x + cp + inner) { lx = x + cp; ly += 20.f; }
            fill(ui_, {lx, ly - 8.f, 8.f, 8.f}, 4.f, kindColor(kinds[i].first));
            text(ui_, legend[i], lx + 14.f, ly, type::bodySmall, muted);
            lx += lw;
        }
        y = card.bottom() + gap;
    }

    // ── Largest inside ──
    if (!in.needsPassword && in.largest.size() >= 2) {
        const float rh = 40.f;
        const Box card{x, y, w, cp + 26.f + float(in.largest.size()) * rh + cp - 8.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "Largest inside", "");
        float cy = card.y + cp + 24.f;
        for (int k : in.largest) {
            const arch::Item &it = in.items[size_t(k)];
            const Box row{x + cp - 8.f, cy, inner + 16.f, rh};
            if (live) stateLayer(ui_, "page/arch/big/" + std::to_string(k), row, 10.f, P.colorOnSurface, {.zoomHover = false});
            glyph(ui_, glyphFor(it), row.x + 20.f, row.cy(), 18, muted);
            const std::string sz = bytes(it.size);
            const float sw = textWidth(ui_, sz, type::bodyMedium.tnum());
            const size_t slash = it.path.rfind('/');
            const std::string dir = slash == std::string::npos ? std::string() : it.path.substr(0, slash);
            const float nw = row.w - 40.f - sw - 20.f;
            if (dir.empty()) {
                text(ui_, elided(ui_, baseName(it.path), type::bodyMedium, nw), row.x + 40.f, midBaseline(ui_, type::bodyMedium, row.y, row.h), type::bodyMedium, P.colorOnSurface);
            } else {
                text(ui_, elided(ui_, baseName(it.path), type::bodyMedium, nw), row.x + 40.f, row.y + 17.f, type::bodyMedium, P.colorOnSurface);
                text(ui_, elided(ui_, dir, type::bodySmall, nw), row.x + 40.f, row.y + 33.f, type::bodySmall, muted);
            }
            text(ui_, sz, row.right() - 10.f, midBaseline(ui_, type::bodyMedium.tnum(), row.y, row.h), type::bodyMedium.tnum(), muted, Align::Right);
            cy += rh;
        }
        y = card.bottom() + gap;
    }

    // ── Check it: 7z t ──
    {
        bool running = false, done = false;
        arch::TestResult r;
        {
            auto j = page_.archTest;
            std::lock_guard jl(j->mu);
            if (j->path == f.path) {
                running = j->running;
                done = j->done;
                r = j->test;
            }
        }
        const bool locked = in.needsPassword || (in.contentEncrypted && in.password.empty());
        std::vector<std::string> said;
        if (done) said = pageWrapText(ui_, r.message, type::bodyMedium, inner - 34.f, 3);
        else said = pageWrapText(ui_, locked ? "It needs its password first." : "Reads every file inside and checks it against the archive’s own checksums. Nothing is written.",
                                 type::bodyMedium, inner, 3);
        const size_t badShown = std::min<size_t>(r.bad.size(), 5);
        float hgt = cp + 26.f + float(said.size()) * 19.f + 8.f + float(badShown) * 19.f;
        if (!done) hgt += 42.f;
        const Box card{x, y, w, hgt + cp - 4.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "Check it", done ? "just now" : "");
        float cy = card.y + cp + 26.f;
        if (done) {
            const Rgba tint = r.ok ? Rgba{0.25f, 0.65f, 0.40f, 1.f} : P.errorColor;
            glyph(ui_, r.ok ? "check_circle" : "error", x + cp + 10.f, cy + 8.f, 20, tint);
            for (const auto &l : said) { text(ui_, l, x + cp + 34.f, cy + 14.f, type::bodyMedium, P.colorOnSurface); cy += 19.f; }
            for (size_t i = 0; i < badShown; ++i) { text(ui_, elided(ui_, r.bad[i], type::bodySmall, inner - 34.f), x + cp + 34.f, cy + 14.f, type::bodySmall, muted); cy += 19.f; }
        } else {
            for (const auto &l : said) { text(ui_, l, x + cp, cy + 14.f, type::bodyMedium, muted); cy += 19.f; }
            cy += 8.f;
            if (live)
                pillButton(ui_, "page/arch/test", x + cp, cy, {.text = running ? "Testing…" : "Test the archive", .icon = "fact_check",
                                                               .variant = PillVariant::Tonal, .compact = true, .enabled = !running && !locked});
        }
        y = card.bottom() + gap;
    }
    return y;
}

// ── Input ──

bool App::archivePageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f) {
    auto &du = page_.docUi;
    std::string tail;
    if (b == Ui::kLeftButton && down) {
        if (e.is("page/arch/pw")) {
            if (focus_ == 8) return true;
            focus(0);
            du.propFocus = 0;
            du.props[0].cursor = du.props[0].text.size();
            focus(8);
            return true;
        }
        return false;
    }
    if (e.kind != Event::Click) return false;
    auto box = page_.arch;
    auto withInfo = [&](auto fn) {
        if (!box || box->path != f.path) return;
        std::lock_guard lk(box->mu);
        if (box->have) fn(box->info);
    };
    if (e.is("page/arch/extract")) {
        bool loose = true;
        withInfo([&](const arch::Info &in) { loose = in.oneFolder.empty(); });
        extractArchives({f.path}, loose);
    } else if (e.is("page/arch/browse")) {
        browseArchive(f.path, du.archDir.empty() ? std::string() : "/" + du.archDir);
    } else if (e.is("page/arch/extractto")) {
        auto j = page_.archPick;
        {
            std::lock_guard jl(j->mu);
            if (j->running) return true;
            j->running = true;
            j->done = false;
            j->path = f.path;
            j->picked.clear();
        }
        std::thread([j, start = fs::path(f.path).parent_path().string(), wake = wakeFn()] {
            const std::string p = pickFolder(start);
            {
                std::lock_guard jl(j->mu);
                j->running = false;
                j->done = true;
                j->picked = p;
            }
            wake();
        }).detach();
    } else if (e.is("page/arch/unlock")) {
        if (du.props[0].text.empty()) { focus(8); return true; }
        page_.archTyped = du.props[0].text;
        du.props[0].clear(monoMs());
        if (focus_ == 8) focus(0);
        ++page_.archAttempt;
    } else if (e.is("page/arch/remember")) {
        du.archRemember = !du.archRemember;
    } else if (e.is("page/arch/openextracted")) {
        std::string dir;
        withInfo([&](const arch::Info &in) { dir = in.extracted; });
        if (!dir.empty()) { closePage(); navigateTo(dir); }
    } else if (e.is("page/arch/trash")) {
        int n = pageNeighbour(1);
        if (n < 0) n = pageNeighbour(-1);
        const auto &items = fsModel_.items();
        const std::string next = n >= 0 ? items[size_t(n)].path : std::string();
        trashPaths({f.path});
        pageAfterAction("menu/trash", next);
    } else if (e.under("page/arch/crumb/", &tail)) {
        const int k = std::atoi(tail.c_str());
        std::string dir;
        size_t at = 0;
        for (int i = 0; i < k && at <= du.archDir.size(); ++i) {
            size_t s = du.archDir.find('/', at);
            if (s == std::string::npos) s = du.archDir.size();
            dir = du.archDir.substr(0, s);
            at = s + 1;
        }
        du.archDir = dir;
        du.archSel = -1;
        du.archScroll = 0.f;
    } else if (e.under("page/arch/row/", &tail)) {
        const int k = std::atoi(tail.c_str());
        bool isDir = false;
        std::string path;
        withInfo([&](const arch::Info &in) {
            if (k >= 0 && k < int(in.items.size())) { isDir = in.items[size_t(k)].isDir; path = in.items[size_t(k)].path; }
        });
        if (path.empty()) return true;
        const uint64_t now = monoMs();
        const bool twice = du.archLastRow == k && now - du.archLastClick < 400;
        du.archLastRow = k;
        du.archLastClick = now;
        if (isDir) {
            du.archDir = path;
            du.archSel = -1;
            du.archScroll = 0.f;
        } else if (twice) {
            const size_t s = path.rfind('/');
            browseArchive(f.path, s == std::string::npos ? std::string() : "/" + path.substr(0, s));
        } else {
            du.archSel = du.archSel == k ? -1 : k;
        }
    } else if (e.under("page/arch/big/", &tail)) {
        const int k = std::atoi(tail.c_str());
        std::string path;
        withInfo([&](const arch::Info &in) { if (k >= 0 && k < int(in.items.size())) path = in.items[size_t(k)].path; });
        if (!path.empty()) {
            const size_t s = path.rfind('/');
            du.archDir = s == std::string::npos ? std::string() : path.substr(0, s);
            du.archSel = k;
            du.archBook = false;
            // Into sight in the list
            withInfo([&](const arch::Info &in) {
                if (auto it = in.children.find(du.archDir); it != in.children.end()) {
                    const auto pos = std::find(it->second.begin(), it->second.end(), k);
                    du.archScroll = std::max(0.f, float(pos - it->second.begin()) * kRowH - 60.f);
                }
            });
        }
    } else if (e.is("page/arch/showit")) {
        std::string path;
        withInfo([&](const arch::Info &in) { if (du.archSel >= 0 && du.archSel < int(in.items.size())) path = in.items[size_t(du.archSel)].path; });
        const size_t s = path.rfind('/');
        browseArchive(f.path, s == std::string::npos ? std::string() : "/" + path.substr(0, s));
    } else if (e.is("page/arch/test")) {
        std::string password;
        withInfo([&](const arch::Info &in) { password = in.password; });
        auto j = page_.archTest;
        {
            std::lock_guard jl(j->mu);
            if (j->running && j->path == f.path) return true;
            j->running = true;
            j->done = false;
            j->path = f.path;
        }
        std::thread([j, path = f.path, password, wake = wakeFn()]() mutable {
            arch::TestResult r = arch::test(path, password);
            wipe(password);
            {
                std::lock_guard jl(j->mu);
                if (j->path == path) {
                    j->running = false;
                    j->done = true;
                    j->test = std::move(r);
                }
            }
            wake();
        }).detach();
    } else if (e.is("page/arch/book")) {
        du.archBook = true;
    } else if (e.is("page/arch/list")) {
        du.archBook = false;
    } else if (e.is("page/arch/prevpage")) {
        du.archPage = std::max(0, du.archPage - 2);
    } else if (e.is("page/arch/nextpage")) {
        du.archPage += 2;
    } else if (e.under("page/arch/pg/", &tail)) {
        du.archPage = std::atoi(tail.c_str());
    } else {
        return false;
    }
    dirty_ = true;
    return true;
}

bool App::archivePageKey(uint32_t sym, uint32_t mods) {
    auto &du = page_.docUi;
    const bool enter = sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter;
    if (focus_ == 8) {
        if (sym == XKB_KEY_Escape) { du.props[0].clear(monoMs()); focus(0); return true; }
        if (enter) {
            if (!du.props[0].text.empty()) {
                page_.archTyped = du.props[0].text;
                du.props[0].clear(monoMs());
                ++page_.archAttempt;
            }
            focus(0);
            return true;
        }
        if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) return true;
        return false;
    }
    if ((mods & MS_MOD_CTRL) || (mods & MS_MOD_ALT)) return false;
    // A comic's pages turn; at either end the page steps on to the next item, as ever
    bool book = false;
    int pages = 0;
    if (auto box = page_.arch) {
        std::lock_guard lk(box->mu);
        book = box->have && box->info.comic && du.archBook && !box->info.comicInfo.pages.empty();
        pages = int(box->info.comicInfo.pages.size());
    }
    if (book && (sym == XKB_KEY_Right || sym == XKB_KEY_KP_Right) && du.archPage + 2 < pages) { du.archPage += 2; dirty_ = true; return true; }
    if (book && (sym == XKB_KEY_Left || sym == XKB_KEY_KP_Left) && du.archPage > 0) { du.archPage = std::max(0, du.archPage - 2); dirty_ = true; return true; }
    // Up a folder inside it
    if (sym == XKB_KEY_BackSpace && !book && !du.archDir.empty()) {
        const size_t s = du.archDir.rfind('/');
        du.archDir = s == std::string::npos ? std::string() : du.archDir.substr(0, s);
        du.archSel = -1;
        du.archScroll = 0.f;
        dirty_ = true;
        return true;
    }
    return false;
}

bool App::archivePageWheel(double dy, int v120y) {
    auto &du = page_.docUi;
    if (du.archListBox.w <= 0.f || !du.archListBox.contains(float(px_), float(py_)) || du.archMax <= 0.f) return false;
    const float d = v120y != 0 ? float(v120y) / 120.f * 3.f * kRowH : float(dy);
    du.archScroll = std::clamp(du.archScroll + d, 0.f, du.archMax);
    dirty_ = true;
    return true;
}

}  // namespace files
