// An audio file's item page: the document page (doc_page.cpp) with its cover and a player where the
// document goes; the panel (actions, About, tags and a note, where it came from, related) is the
// document page's, with a Track card (the file's tags, edited in place) and the album's tracks:
//
//   ┌──────────────────────────────────────┐  ┌──────────────────────┐
//   │        ┌──────────┐                  │  │ ♫ MP3 AUDIO           │
//   │        │  cover ✎ │  (the cover's    │  │ [Play] [Open] …       │
//   │        └──────────┘   colours behind)│  ├──────────────────────┤
//   │          Night Ferry                 │  │ About  4:07 320 kb/s  │
//   │      Mira Vale · Harbour Lights      │  │ Track          Edit   │
//   │   ▁▃▅▇▅▃▁▂▅▇▇▅▃▂▁ (seek)              │  │  Title  Night Ferry   │
//   │        ⟲10  ▶  10⟳  1×  🔊           │  │  … (fields when Edit) │
//   │   Lyrics (timed ones follow it)      │  │ On this album …       │
//   └──────────────────────────────────────┘  └──────────────────────┘
//
// It plays in the page's own mpv (media_page.cpp's, as a video does: the same ids and keys). Tags are
// written by doc::writeAudio (ffmpeg, -c copy) on a thread, to the album's other tracks too when asked,
// each with its undo copy: one undo puts them all back.
#include "app.hpp"
#include "picker.hpp"
#include "spawn.hpp"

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
#include <filesystem>
#include <fstream>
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

sk_sp<SkImage> decodeBytes(const std::string &bytes) {
    if (bytes.empty()) return nullptr;
    auto img = SkImages::DeferredFromEncodedData(SkData::MakeWithCopy(bytes.data(), bytes.size()));
    if (!img) return nullptr;
    constexpr int kMax = 1024;
    const int w = img->width(), h = img->height();
    if (std::max(w, h) > kMax) {
        const float s = float(kMax) / float(std::max(w, h));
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

// A few pixels of it, drawn large and smooth behind everything: the cover's colours, blurred for free
sk_sp<SkImage> tinyOf(const sk_sp<SkImage> &img) {
    if (!img) return nullptr;
    SkBitmap bm;
    if (!bm.tryAllocN32Pixels(12, 12) || !img->scalePixels(bm.pixmap(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear)))
        return nullptr;
    bm.setImmutable();
    return bm.asImage();
}

std::string readAll(const std::string &path, size_t cap) {
    std::ifstream in(path, std::ios::binary);
    std::string s;
    if (!in) return s;
    s.assign(cap, '\0');
    in.read(s.data(), std::streamsize(cap));
    s.resize(size_t(in.gcount()));
    return s;
}

// The tags as the Track card shows them now: the fields while editing
media::AudioTags editedTags(const kit::LineEdit *props) {
    media::AudioTags t;
    for (int k = 0; k < media::kAudioFields; ++k) media::audioField(t, k) = props[k].text;
    return t;
}

bool tagsDiffer(const media::AudioTags &a, const media::AudioTags &b, int k) {
    auto trim = [](const std::string &s) {
        size_t x = 0, y = s.size();
        while (x < y && std::isspace(static_cast<unsigned char>(s[x]))) ++x;
        while (y > x && std::isspace(static_cast<unsigned char>(s[y - 1]))) --y;
        return s.substr(x, y - x);
    };
    return trim(media::audioField(a, k)) != trim(media::audioField(b, k));
}

// Pictures in the folder shown that could be its cover (the view's own items: the folder's)
std::vector<const FileItem *> coverChoices(const std::vector<FileItem> &items, const std::string &audioPath) {
    std::vector<const FileItem *> out;
    const std::string dir = fs::path(audioPath).parent_path().string();
    for (const auto &it : items) {
        if (it.isDir || fs::path(it.path).parent_path().string() != dir) continue;
        const std::string k = MediaViewer::detectViewerKind(it.path, it.mime);
        const std::string e = fs::path(it.path).extension().string();
        std::string le = e;
        for (auto &c : le) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (k == "image" && (le == ".jpg" || le == ".jpeg" || le == ".png")) out.push_back(&it);
        if (out.size() >= 5) break;
    }
    return out;
}

// Files' own picker, another process (as the portal starts it): a picture's path, or ""
std::string pickPicture(const std::string &folder) {
    char self[4096];
    const ssize_t n = ::readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) return {};
    self[n] = '\0';
    picker::Request req;
    req.mode = "open";
    req.title = "Choose a cover";
    req.acceptLabel = "Use";
    req.filters = {{"Pictures", {{1, "image/jpeg"}, {1, "image/png"}}}};
    req.currentFilter = 0;
    req.folder = folder;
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

}  // namespace

// ── The fields ──

void App::audioEdit(bool on) {
    auto &du = page_.docUi;
    if (focus_ == 8) focus(0);
    du.audioEditing = on;
    du.coverMenu = false;
    for (int k = 0; k < media::kAudioFields; ++k) du.props[k].set(media::audioField(du.audioShown, k), monoMs());
    if (!on) {
        du.coverMode = 0;
        du.coverPicture.clear();
    } else {
        // The album's fields go to the whole album, unless unticked
        for (int k = 0; k < media::kAudioFields; ++k) du.albumApply[k] = media::audioAlbumField(k);
        du.albumCover = true;
    }
    dirty_ = true;
}

void App::audioSave() {
    auto &du = page_.docUi;
    auto box = page_.doc;
    auto sv = page_.audioSave;
    if (!box || !du.audioEditing) return;
    std::string path;
    media::AudioTags shown;
    std::vector<media::AlbumTrack> album;
    {
        std::lock_guard lk(box->mu);
        if (!box->have || box->kind != doc::Kind::Audio || !box->info.audio.canWrite) return;
        path = box->path;
        shown = box->info.audio.tags;
        album = box->info.album;
    }
    const media::AudioTags to = editedTags(du.props);
    doc::CoverEdit cover;
    cover.mode = doc::CoverEdit::Mode(std::clamp(du.coverMode, 0, 2));
    cover.picture = du.coverPicture;
    const bool coverChanged = cover.mode != doc::CoverEdit::Keep;
    if (to == shown && !coverChanged) { audioEdit(false); return; }
    // The other tracks: the album's fields that changed and stay ticked; the cover when ticked
    struct Job {
        std::string path;
        media::AudioTags from, to;
        doc::CoverEdit cover;
    };
    std::vector<Job> jobs{{path, shown, to, cover}};
    for (const auto &t : album) {
        if (t.path == path) continue;
        media::AudioTags tt = t.tags;
        bool any = false;
        for (int k = 0; k < media::kAudioFields; ++k)
            if (media::audioAlbumField(k) && du.albumApply[k] && tagsDiffer(shown, to, k)) {
                media::audioField(tt, k) = media::audioField(to, k);
                any = true;
            }
        const bool withCover = coverChanged && du.albumCover;
        if (!any && !withCover) continue;
        jobs.push_back({t.path, t.tags, tt, withCover ? cover : doc::CoverEdit{}});
    }
    {
        std::lock_guard lk(sv->mu);
        if (sv->saving) return;
        sv->saving = true;
        sv->done = false;
        sv->at = 0;
        sv->of = int(jobs.size());
        sv->err.clear();
        sv->moves.clear();
    }
    if (focus_ == 8) focus(0);
    std::thread([sv, jobs, wake = wakeFn()] {
        std::string err;
        std::vector<std::pair<std::string, std::string>> moves;
        int failed = 0;
        for (size_t i = 0; i < jobs.size(); ++i) {
            {
                std::lock_guard lk(sv->mu);
                sv->at = int(i) + 1;
            }
            wake();
            std::string backup;
            const std::string e = doc::writeAudio(jobs[i].path, jobs[i].from, jobs[i].to, jobs[i].cover, &backup);
            if (!e.empty()) {
                if (err.empty()) err = i == 0 ? e : fs::path(jobs[i].path).filename().string() + ": " + e;
                ++failed;
                if (i == 0) break;  // the file itself: the album waits
                continue;
            }
            if (!backup.empty()) moves.emplace_back(backup, jobs[i].path);
        }
        {
            std::lock_guard lk(sv->mu);
            sv->saving = false;
            sv->done = true;
            sv->err = err;
            if (failed > 0 && moves.size() > 0) sv->err = err + " (" + std::to_string(failed) + " not changed)";
            const size_t others = moves.empty() ? 0 : moves.size() - (moves.front().second == jobs[0].path ? 1 : 0);
            const bool tagsChanged = !(jobs[0].from == jobs[0].to), coverChanged = jobs[0].cover.mode != doc::CoverEdit::Keep;
            const std::string what = tagsChanged && coverChanged ? "the tags and the cover" : coverChanged ? "the cover" : "the tags";
            sv->info = others > 0 ? "Saved " + what + ", and on " + std::to_string(others) + (others == 1 ? " other track" : " other tracks")
                                  : "Saved " + what;
            sv->moves = std::move(moves);
        }
        wake();
    }).detach();
    dirty_ = true;
}

void App::audioPickCover() {
    auto cp = page_.coverPick;
    {
        std::lock_guard lk(cp->mu);
        if (cp->open) return;
        cp->open = true;
        cp->done = false;
        cp->path.clear();
    }
    const std::string folder = fs::path(page_.docUi.path).parent_path().string();
    std::thread([cp, folder, wake = wakeFn()] {
        const std::string p = pickPicture(folder);
        {
            std::lock_guard lk(cp->mu);
            cp->open = false;
            cp->done = true;
            cp->path = p;
        }
        wake();
    }).detach();
}

void App::audioPoll() {
    auto &du = page_.docUi;
    {
        auto sv = page_.audioSave;
        std::lock_guard lk(sv->mu);
        if (sv->done) {
            sv->done = false;
            if (!sv->moves.empty()) {
                ops::UndoStep step{ops::UndoStep::Replace, sv->moves, {}};
                undo_.push_back(std::move(step));
                if (undo_.size() > 50) undo_.erase(undo_.begin());
            }
            if (!sv->err.empty()) toastError(sv->err);
            if (!sv->moves.empty()) {
                if (sv->err.empty()) toastInfo(sv->info, "undo", "Undo");
                du.audioEditing = false;
                du.coverMode = 0;
                du.coverPicture.clear();
                du.audioFrom.clear();  // the new read fills the card
            }
            fsModel_.refresh();
            dirty_ = true;
        }
    }
    {
        // The cover saved beside it (the frame saver's box: a page has one or the other)
        auto fsv = page_.frameSave;
        std::lock_guard lk(fsv->mu);
        if (fsv->done) {
            fsv->done = false;
            if (!fsv->err.empty()) toastError(fsv->err);
            else toastInfo("Saved the cover as " + fs::path(fsv->path).filename().string());
            fsModel_.refresh();
            dirty_ = true;
        }
    }
    {
        auto cp = page_.coverPick;
        std::lock_guard lk(cp->mu);
        if (cp->done) {
            cp->done = false;
            if (!cp->path.empty()) {
                if (!du.audioEditing) audioEdit(true);
                du.coverMode = doc::CoverEdit::Set;
                du.coverPicture = cp->path;
            }
            dirty_ = true;
        }
    }
}

// ── Drawing: the cover and the player ──

void App::audioPreview(const FileItem *f, const doc::Info &info, bool have, kit::Box pv, bool live, bool front) {
    const auto &P = ui_.pal();
    auto &du = page_.docUi;
    const std::string pre = live ? "" : "peek/";
    const Rgba onDark{1.f, 1.f, 1.f, 0.92f}, onDarkMuted{1.f, 1.f, 1.f, 0.62f};
    if (front && live) audioPoll();
    std::string readKey;
    if (front && page_.doc) {
        std::lock_guard lk(page_.doc->mu);
        readKey = page_.doc->key + "#" + std::to_string(page_.doc->gen);
    }
    if (front && have && du.audioFrom != readKey) {
        // A read came in: the card shows it (and the fields, unless they are being edited)
        du.audioShown = info.audio.tags;
        if (!du.audioEditing)
            for (int k = 0; k < media::kAudioFields; ++k) du.props[k].set(media::audioField(du.audioShown, k), 0);
        du.audioFrom = readKey;
    }

    // The cover: the file's, the picture beside it, or one picked (not saved yet); none once removed
    sk_sp<SkImage> cover, tiny;
    bool coverDone = false;
    if (front && have) {
        const int mode = du.audioEditing ? du.coverMode : 0;
        std::string src;
        if (mode == doc::CoverEdit::Set) src = "pick:" + du.coverPicture;
        else if (mode == doc::CoverEdit::Remove) src = "none";
        else if (info.audio.coverInFile) src = "file";
        else if (!info.audio.coverFile.empty()) src = "beside:" + info.audio.coverFile;
        else src = "none";
        const std::string key = f->path + "\n" + std::to_string(f->mtimeSec) + "." + std::to_string(f->sizeBytes) + "\n" + src;
        if (!page_.pic || page_.pic->key != key) {
            if (page_.pic) page_.pic->cancel = true;
            auto nb = std::make_shared<std::remove_reference_t<decltype(*page_.pic)>>();
            nb->key = key;
            page_.pic = nb;
            std::thread([nb, src, path = f->path, wake = wakeFn()] {
                std::string bytes;
                if (src == "file") bytes = media::coverBytes(path);
                else if (src.rfind("pick:", 0) == 0) bytes = readAll(src.substr(5), 16u << 20);
                else if (src.rfind("beside:", 0) == 0) bytes = readAll(src.substr(7), 16u << 20);
                sk_sp<SkImage> img = decodeBytes(bytes);
                if (nb->cancel) return;
                {
                    std::lock_guard lk(nb->mu);
                    nb->img = std::move(img);
                    nb->done = true;
                    nb->failed = !nb->img;
                }
                wake();
            }).detach();
        }
        std::lock_guard lk(page_.pic->mu);
        cover = page_.pic->img;
        coverDone = page_.pic->done;
    }
    static sk_sp<SkImage> lastTiny;
    static const SkImage *lastFor = nullptr;
    if (cover) {
        if (lastFor != cover.get()) { lastTiny = tinyOf(cover); lastFor = cover.get(); }
        tiny = lastTiny;
    }

    // The stage: dark, with the cover's colours spread behind
    fill(ui_, pv, 20.f, P.dark ? Rgba{0.035f, 0.04f, 0.05f, 1.f} : Rgba{0.10f, 0.11f, 0.12f, 1.f});
    SkCanvas *c = ui_.canvas();
    if (tiny) {
        c->save();
        c->clipRRect(SkRRect::MakeRectXY(pv.sk(), 20.f, 20.f), true);
        SkPaint p;
        p.setAlphaf(0.42f);
        c->drawImageRect(tiny, pv.inset(-40.f).sk(), SkSamplingOptions(SkCubicResampler::Mitchell()), &p);
        c->restore();
        fill(ui_, pv, 20.f, Rgba{0.f, 0.f, 0.f, 0.28f});
    }
    Ui::Scope clip(ui_, pv);

    auto *pl = (front && pageVideo_.player && pageVideo_.loaded == f->path) ? pageVideo_.player.get() : nullptr;
    const double pos = pl ? pl->state().position : 0.0;
    const double dur = pl && pl->state().duration > 0 ? pl->state().duration : (have ? info.audio.duration : 0.0);
    const bool playing = pl && !pl->state().paused && !pl->state().ended;

    // The layout, top to bottom, centred when it all fits
    const bool hasLyrics = have && !info.audio.lyrics.empty();
    const float cs = std::clamp(std::min(pv.w * 0.5f, pv.h * (hasLyrics ? 0.36f : 0.46f)), 110.f, 360.f);
    const float lyrMin = hasLyrics ? 120.f : 0.f;
    const float groupH = cs + 22.f + 58.f + 14.f + 46.f + 20.f + 60.f + (hasLyrics ? 18.f + lyrMin : 0.f);
    float y = pv.y + std::max(24.f, (pv.h - groupH) / 2.f - (hasLyrics ? 0.f : 10.f));
    if (hasLyrics) y = pv.y + std::max(24.f, std::min((pv.h - groupH) / 2.f, 48.f));
    const Box cb{pv.cx() - cs / 2.f, y, cs, cs};
    if (live) du.coverBox = cb;

    // ── The cover ──
    {
        // A soft shadow under it
        for (int i = 4; i >= 1; --i)
            { const Box sb = cb.inset(-float(i) * 3.f); fill(ui_, Box{sb.x, sb.y + float(i) * 3.f, sb.w, sb.h}, 14.f + float(i) * 3.f, Rgba{0.f, 0.f, 0.f, 0.07f}); }
        if (cover) {
            const float iw = float(cover->width()), ih = float(cover->height());
            const float sc = std::max(cb.w / iw, cb.h / ih);
            c->save();
            c->clipRRect(SkRRect::MakeRectXY(cb.sk(), 14.f, 14.f), true);
            c->drawImageRect(cover, SkRect::MakeXYWH(cb.cx() - iw * sc / 2.f, cb.cy() - ih * sc / 2.f, iw * sc, ih * sc),
                             SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
            c->restore();
        } else {
            fill(ui_, cb, 14.f, Rgba{1.f, 1.f, 1.f, 0.07f});
            const bool memo = have && info.audio.tags.title.empty() && info.audio.tags.artist.empty() && info.audio.tags.album.empty();
            glyph(ui_, memo ? "mic" : "music_note", cb.cx(), cb.cy() - 10.f, int(std::min(72.f, cs * 0.3f)), onDarkMuted);
            const std::string t = !have || (front && !coverDone) ? "" : du.audioEditing && du.coverMode == doc::CoverEdit::Remove ? "Removed when you save" : "No cover";
            text(ui_, t, cb.cx(), cb.cy() + cs * 0.18f + 10.f, type::labelLarge, onDarkMuted, Align::Center);
        }
        // Where it comes from
        std::string from;
        if (cover && have) {
            if (du.audioEditing && du.coverMode == doc::CoverEdit::Set) from = "Not saved yet";
            else if (info.audio.coverInFile) from = "In the file";
            else if (!info.audio.coverFile.empty()) from = fs::path(info.audio.coverFile).filename().string() + ", beside it";
        }
        if (!from.empty()) {
            const float tw = std::min(cb.w - 20.f, textWidth(ui_, from, type::labelMedium) + 16.f);
            const Box lb{cb.x + 10.f, cb.bottom() - 34.f, tw, 24.f};
            fill(ui_, lb, 8.f, Rgba{0.f, 0.f, 0.f, 0.6f});
            text(ui_, elided(ui_, from, type::labelMedium, tw - 16.f), lb.x + 8.f, midBaseline(ui_, type::labelMedium, lb.y, lb.h), type::labelMedium, onDark);
        }
        if (live && front && have && info.audio.canWrite) {
            fill(ui_, Box{cb.right() - 46.f, cb.y + 8.f, 38.f, 38.f}, 19.f, Rgba{0.f, 0.f, 0.f, 0.55f});
            iconButton(ui_, "page/audio/covermenu", cb.right() - 46.f, cb.y + 8.f,
                       {.icon = "edit", .size = 38, .iconColor = onDark, .tip = "Change the cover"});
        }
        y = cb.bottom() + 22.f;
    }

    // ── Its name ──
    {
        const media::AudioTags &tg = du.audioEditing && front ? editedTags(du.props) : info.audio.tags;
        std::string title = tg.title;
        if (title.empty()) title = fs::path(f->path).stem().string();
        std::string who;
        if (!tg.artist.empty()) who = tg.artist;
        if (!tg.album.empty()) who += (who.empty() ? "" : " · ") + tg.album;
        if (who.empty() && have) who = "No artist or album in the file";
        const float tw = std::min(pv.w - 48.f, 640.f);
        text(ui_, elided(ui_, title, type::headlineSmall.bold(700), tw), pv.cx(), y + 26.f, type::headlineSmall.bold(700), onDark, Align::Center);
        text(ui_, elided(ui_, who, type::bodyLarge, tw), pv.cx(), y + 50.f, type::bodyLarge, onDarkMuted, Align::Center);
        y += 58.f + 14.f;
    }
    if (!live || !front) return;

    // ── The seek bar: its loudness ──
    const float pw = std::min(pv.w - 64.f, 560.f);
    const Box wb{pv.cx() - pw / 2.f, y, pw, 46.f};
    if (pageVideo_.resumeAt > 0.0 && dur >= 600.0 && !du.resumeGone && pos < 1.0 && !playing && pl) {
        // A long one (a book, a talk): where it was left, offered once
        const std::string t = "Resume from " + media::clock(pageVideo_.resumeAt);
        PillSpec go{.text = "Resume", .icon = "play_arrow", .variant = PillVariant::Filled, .compact = true};
        const float gw = pillWidth(ui_, go), tw = textWidth(ui_, t, type::labelLarge);
        const float bw = 16.f + tw + 12.f + gw + 4.f + 32.f + 6.f;
        const Box rb{pv.cx() - bw / 2.f, wb.y - 50.f, bw, 40.f};
        fill(ui_, rb, 20.f, Rgba{0.08f, 0.09f, 0.10f, 0.92f});
        text(ui_, t, rb.x + 16.f, midBaseline(ui_, type::labelLarge, rb.y, rb.h), type::labelLarge, onDark);
        pillButton(ui_, "page/media/resume", rb.x + 16.f + tw + 12.f, rb.y + 4.f, go);
        iconButton(ui_, "page/media/resume/x", rb.right() - 38.f, rb.y + 4.f, {.icon = "close", .size = 32, .iconColor = onDarkMuted, .tip = "Start from the beginning"});
    }
    {
        const int n = std::clamp(int(wb.w / 6.f), 40, 120);
        std::vector<float> bars;
        if (have && dur > 0) {
            const std::string key = f->path + "\n" + std::to_string(f->mtimeSec) + "." + std::to_string(f->sizeBytes) + "\n" + std::to_string(n);
            if (!page_.wave || page_.wave->key != key) {
                auto nb = std::make_shared<std::remove_reference_t<decltype(*page_.wave)>>();
                nb->key = key;
                page_.wave = nb;
                std::thread([nb, n, path = f->path, d = dur, wake = wakeFn()] {
                    auto b = media::waveform(path, n, d);
                    {
                        std::lock_guard lk(nb->mu);
                        nb->bars = std::move(b);
                        nb->done = true;
                    }
                    wake();
                }).detach();
            }
            std::lock_guard lk(page_.wave->mu);
            bars = page_.wave->bars;
        }
        const float gap = 2.f, bw = (wb.w - gap * float(n - 1)) / float(n);
        const float k = dur > 0 ? float(std::clamp(pos / dur, 0.0, 1.0)) : 0.f;
        float hoverR = -1.f;
        if (ui_.over("page/media/seek")) hoverR = std::clamp((float(px_) - wb.x) / std::max(1.f, wb.w), 0.f, 1.f);
        for (int i = 0; i < n; ++i) {
            const float v = bars.size() == size_t(n) ? std::max(0.08f, bars[size_t(i)]) : 0.12f;
            const float h = std::max(3.f, wb.h * v);
            const float x = wb.x + float(i) * (bw + gap);
            const float mid = (float(i) + 0.5f) / float(n);
            Rgba col = mid <= k ? P.primary : Rgba{1.f, 1.f, 1.f, 0.28f};
            if (hoverR >= 0.f && mid <= hoverR && mid > k) col = Rgba{1.f, 1.f, 1.f, 0.5f};
            fill(ui_, {x, wb.cy() - h / 2.f, bw, h}, std::min(bw / 2.f, 2.f), col);
        }
        ui_.hit("page/media/seek", wb, 0.f, kClick | kDrag);
        du.seekBox = wb;
        if (hoverR >= 0.f && dur > 0) {
            const std::string t = media::clock(double(hoverR) * dur);
            const float tw = textWidth(ui_, t, type::labelMedium.tnum()) + 16.f;
            const Box tb{std::clamp(wb.x + wb.w * hoverR - tw / 2.f, pv.x + 4.f, pv.right() - tw - 4.f), wb.y - 30.f, tw, 24.f};
            fill(ui_, tb, 8.f, Rgba{0.08f, 0.09f, 0.10f, 0.95f});
            text(ui_, t, tb.cx(), midBaseline(ui_, type::labelMedium.tnum(), tb.y, tb.h), type::labelMedium.tnum(), onDark, Align::Center);
        }
        text(ui_, media::clock(pos), wb.x, wb.bottom() + 16.f, type::labelMedium.tnum(), onDarkMuted);
        text(ui_, "−" + media::clock(std::max(0.0, dur - pos)), wb.right(), wb.bottom() + 16.f, type::labelMedium.tnum(), onDarkMuted, Align::Right);
        y = wb.bottom() + 20.f;
    }

    // ── The controls ──
    {
        const float row = 60.f;
        const float bigW = 60.f;
        PillSpec sp;
        char spt[16];
        std::snprintf(spt, sizeof spt, "%g×", pageVideo_.speed);
        sp = {.text = spt, .variant = PillVariant::Tonal, .compact = true, .enabled = pl != nullptr};
        const float spw = pillWidth(ui_, sp);
        const float total = 44.f + 10.f + bigW + 10.f + 44.f + 18.f + spw + 6.f + 44.f;
        float x = pv.cx() - total / 2.f;
        iconButton(ui_, "page/media/back", x, y + (row - 44.f) / 2.f, {.icon = "replay_10", .size = 44, .iconColor = onDark, .enabled = pl != nullptr, .tip = "Back 10 seconds (J)"});
        x += 44.f + 10.f;
        fill(ui_, {x, y, bigW, bigW}, bigW / 2.f, pl ? P.primary : fade(P.primary, 0.4f));
        iconButton(ui_, "page/media/play", x, y, {.icon = playing ? "pause" : "play_arrow", .size = 60, .iconSize = 34, .fill = 1.f,
                                                  .iconColor = P.colorOnPrimary, .enabled = pl != nullptr, .tip = playing ? "Pause (Space)" : "Play (Space)"});
        x += bigW + 10.f;
        iconButton(ui_, "page/media/fwd", x, y + (row - 44.f) / 2.f, {.icon = "forward_10", .size = 44, .iconColor = onDark, .enabled = pl != nullptr, .tip = "On 10 seconds (L)"});
        x += 44.f + 18.f;
        pillButton(ui_, "page/media/speed", x, y + (row - 32.f) / 2.f, sp);
        ui_.tip("page/media/speed", "Speed");
        x += spw + 6.f;
        iconButton(ui_, "page/media/mute", x, y + (row - 44.f) / 2.f,
                   {.icon = pageVideo_.muted ? "volume_off" : "volume_up", .size = 44, .iconColor = onDark, .enabled = pl != nullptr,
                    .tip = pageVideo_.muted ? "Sound on (M)" : "Sound off (M)"});
        y += row + 18.f;
        if (pageVideo_.failed) {
            text(ui_, elided(ui_, "Files can’t play it here (" + pageVideo_.why + "). Open plays it in its app.", type::bodyMedium, pv.w - 40.f),
                 pv.cx(), y + 4.f, type::bodyMedium, onDarkMuted, Align::Center);
            y += 24.f;
        } else if (!pl) {
            text(ui_, "Starting the player…", pv.cx(), y + 4.f, type::labelLarge, onDarkMuted, Align::Center);
        }
    }

    // ── Lyrics ──
    if (hasLyrics) {
        const auto &ls = info.audio.lyrics;
        const float lw = std::min(pv.w - 48.f, 560.f);
        const float lh = std::max(lyrMin, pv.bottom() - 24.f - y);
        const Box lb{pv.cx() - lw / 2.f, y, lw, lh};
        du.lyrBox = lb;
        fill(ui_, lb, 14.f, Rgba{1.f, 1.f, 1.f, 0.06f});
        text(ui_, "Lyrics", lb.x + 16.f, lb.y + 22.f, type::labelMedium, onDarkMuted);
        text(ui_, elided(ui_, info.audio.lyricsFrom, type::labelMedium, lw * 0.6f), lb.right() - 16.f, lb.y + 22.f, type::labelMedium, onDarkMuted,
             Align::Right);
        const Box body{lb.x + 16.f, lb.y + 32.f, lb.w - 32.f, lb.h - 40.f};
        const float lineH = 24.f;
        int cur = -1;
        if (info.audio.lyricsTimed)
            for (size_t i = 0; i < ls.size(); ++i)
                if (ls[i].at <= pos + 0.15) cur = int(i);
        du.lyrMax = std::max(0.f, float(ls.size()) * lineH - body.h);
        if (info.audio.lyricsTimed && playing && cur >= 0) du.lyrScroll = std::clamp(float(cur) * lineH - body.h / 2.f + lineH, 0.f, du.lyrMax);
        du.lyrScroll = std::clamp(du.lyrScroll, 0.f, du.lyrMax);
        Ui::Scope lc(ui_, body);
        for (size_t i = 0; i < ls.size(); ++i) {
            const float ly = body.y + float(i) * lineH - du.lyrScroll;
            if (ly + lineH < body.y || ly > body.bottom()) continue;
            const bool now = int(i) == cur;
            const Font fnt = now ? type::bodyLarge.bold(650) : type::bodyLarge;
            text(ui_, elided(ui_, ls[i].text, fnt, body.w), body.x, ly + 17.f, fnt, now ? onDark : info.audio.lyricsTimed ? onDarkMuted : fade(onDark, 0.8f));
        }
    }

    // ── The cover's menu, over it all ──
    if (du.coverMenu && have && info.audio.canWrite) {
        const auto choices = coverChoices(fsModel_.items(), f->path);
        const bool inFile = info.audio.coverInFile && !(du.audioEditing && du.coverMode != 0);
        const bool changed = du.audioEditing && du.coverMode != 0;
        const float mw = 280.f;
        float mh = 12.f;
        if (!choices.empty()) mh += 22.f + 62.f;
        mh += 48.f;                       // choose
        if (inFile) mh += 48.f * 2.f;    // save beside, remove
        else if (cover && !changed) mh += 48.f;  // a picture beside it: put it in the file
        if (changed) mh += 48.f;
        const Box mb{std::min(cb.right() - 8.f, pv.right() - mw - 12.f), cb.y + 52.f, mw, mh};
        ui_.hit("page/audio/cover/menu", mb, 14.f, kClick);
        fill(ui_, Box{mb.x, mb.y + 4.f, mb.w, mb.h}, 14.f, Rgba{0.f, 0.f, 0.f, 0.25f});
        fill(ui_, mb, 14.f, P.dark ? P.surfaceContainerHigh : P.surfaceContainerLowest);
        float my = mb.y + 6.f;
        if (!choices.empty()) {
            text(ui_, "Pictures in this folder", mb.x + 14.f, my + 16.f, type::labelMedium, P.colorOnSurfaceVariant);
            my += 22.f;
            float tx = mb.x + 12.f;
            for (size_t i = 0; i < choices.size(); ++i) {
                const Box tb{tx, my + 4.f, 50.f, 50.f};
                const std::string id = "page/audio/cover/pick/" + std::to_string(i);
                bool wake = false;
                auto th = thumbCache_.get(choices[i]->path, choices[i]->mime, choices[i]->mtimeSec, choices[i]->sizeBytes, wake);
                if (wake) dirty_ = true;
                fill(ui_, tb, 8.f, fade(P.colorOnSurface, 0.08f));
                if (th.image && th.image->width() > 0) {
                    const float iw = float(th.image->width()), ih = float(th.image->height()), sc = std::max(tb.w / iw, tb.h / ih);
                    c->save();
                    c->clipRRect(SkRRect::MakeRectXY(tb.sk(), 8.f, 8.f), true);
                    c->drawImageRect(th.image, SkRect::MakeXYWH(tb.cx() - iw * sc / 2.f, tb.cy() - ih * sc / 2.f, iw * sc, ih * sc),
                                     SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
                    c->restore();
                }
                stateLayer(ui_, id, tb, 8.f, P.colorOnSurface, {.zoomHover = false});
                ui_.tip(id, choices[i]->label());
                tx += 56.f;
            }
            my += 62.f;
        }
        auto item = [&](const std::string &id, const std::string &icon, const std::string &label, const std::string &sub, bool danger = false) {
            const Box rb{mb.x + 6.f, my, mb.w - 12.f, 46.f};
            stateLayer(ui_, id, rb, 10.f, P.colorOnSurface, {.zoomHover = false});
            const Rgba col = danger ? P.errorColor : P.colorOnSurface;
            glyph(ui_, icon, rb.x + 20.f, rb.cy(), 20, danger ? P.errorColor : P.colorOnSurfaceVariant);
            if (sub.empty()) {
                text(ui_, label, rb.x + 42.f, midBaseline(ui_, type::bodyMedium, rb.y, rb.h), type::bodyMedium, col);
            } else {
                text(ui_, label, rb.x + 42.f, rb.y + 19.f, type::bodyMedium, col);
                text(ui_, elided(ui_, sub, type::bodySmall, rb.w - 52.f), rb.x + 42.f, rb.y + 36.f, type::bodySmall, P.colorOnSurfaceVariant);
            }
            my += 48.f;
        };
        item("page/audio/cover/choose", "image", "Choose a picture…", "Files’ picker, JPEG or PNG");
        if (inFile) {
            item("page/audio/cover/save", "download", "Save as cover.jpg", "Beside the file");
            item("page/audio/cover/remove", "hide_image", "Remove from the file", "", true);
        } else if (cover && !changed) {
            item("page/audio/cover/embed", "add_photo_alternate", "Put it in the file", fs::path(info.audio.coverFile).filename().string());
        }
        if (changed) item("page/audio/cover/undo", "undo", "Keep the cover as it was", "");
    }
}

// ── The panel's cards ──

float App::audioCards(const FileItem &f, const doc::Info &info, float x, float y, float w, bool live) {
    const auto &P = ui_.pal();
    auto &du = page_.docUi;
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const float cp = 18.f, inner = w - cp * 2.f, gap = 12.f;
    const auto &a = info.audio;
    bool saving = false;
    int at = 0, of = 0;
    {
        auto sv = page_.audioSave;
        std::lock_guard lk(sv->mu);
        saving = sv->saving;
        at = sv->at;
        of = sv->of;
    }
    const bool edit = du.audioEditing && live && a.canWrite;
    const media::AudioTags &shown = du.audioShown;
    const media::AudioTags now = edit ? editedTags(du.props) : shown;
    auto cardTitle = [&](float cy, const std::string &t, const std::string &right) {
        text(ui_, t, x + cp, cy + 16.f, type::titleSmall, P.colorOnSurface);
        if (!right.empty()) text(ui_, elided(ui_, right, type::bodySmall, inner * 0.6f), x + w - cp, cy + 16.f, type::bodySmall, muted, Align::Right);
    };

    // ── Track: its tags ──
    {
        const float labW = 104.f;
        // What view mode shows: the fields that say something
        struct Row { std::string label, value; int lines = 1; };
        std::vector<Row> rows;
        std::vector<std::vector<std::string>> wrapped;
        if (!edit) {
            auto num = [](const std::string &n, const std::string &t) { return n.empty() ? std::string() : t.empty() ? n : n + " of " + t; };
            const std::pair<const char *, std::string> all[] = {
                {"Title", shown.title}, {"Artist", shown.artist}, {"Album", shown.album}, {"Album artist", shown.albumArtist},
                {"Track", num(shown.track, shown.trackTotal)}, {"Disc", num(shown.disc, shown.discTotal)}, {"Year", shown.year},
                {"Genre", shown.genre}, {"Composer", shown.composer}, {"Comment", shown.comment}};
            for (const auto &[l, v] : all)
                if (!v.empty()) {
                    rows.push_back({l, v});
                    wrapped.push_back(pageWrapText(ui_, v, type::bodyMedium, inner - labW, std::string(l) == "Comment" ? 4 : 2));
                }
        }
        const bool none = !edit && rows.empty();
        const bool album = edit && info.album.size() >= 2;
        // The height: rows, or fields; the album's ticks; the buttons
        float hgt = cp + 26.f;
        if (edit) {
            hgt += 9.f * (18.f + 40.f + 8.f);  // title artist album albumArtist [track/of disc/of] year genre composer comment: 9 rows
            if (album) hgt += 30.f + 5.f * 30.f + 8.f;
            hgt += 46.f;
        } else if (none) {
            hgt += 22.f + (a.canWrite && live ? 46.f : 0.f);
        } else {
            for (const auto &wl : wrapped) hgt += float(std::max<size_t>(1, wl.size())) * 19.f + 4.f;
        }
        if (!a.canWrite && !a.writeWhy.empty()) hgt += 22.f;
        const Box card{x, y, w, hgt + cp - 6.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "Track", edit ? "" : a.canWrite ? "" : a.tagFormat);
        if (!edit && a.canWrite && live && !none) {
            PillSpec es{.text = "Edit", .icon = "edit", .variant = PillVariant::Text, .compact = true};
            const float ew = pillWidth(ui_, es);
            pillButton(ui_, "page/audio/edit", x + w - cp - ew + 8.f, card.y + cp - 8.f, es);
            ui_.tip("page/audio/edit", "Change its tags: title, artist, album…");
        }
        float cy = card.y + cp + 26.f;
        if (edit) {
            auto field = [&](int k, float fx, float fw, const std::string &placeholder) {
                const bool changed = tagsDiffer(shown, now, k);
                textField(ui_, "page/audio/f/" + std::to_string(k), {fx, cy, fw, 40.f}, du.props[k],
                          {.placeholder = placeholder, .focused = focus_ == 8 && du.propFocus == k});
                if (changed) stroke(ui_, Box{fx, cy, fw, 40.f}.inset(-1.f), 11.f, 1.5f, P.warningOrange);
            };
            auto label = [&](const std::string &l) {
                text(ui_, l, x + cp, cy + 13.f, type::labelMedium, muted);
                cy += 18.f;
            };
            const std::pair<int, const char *> plain[] = {{0, "Add a title"}, {1, "Add an artist"}, {2, "Add an album"}, {3, ""}};
            for (const auto &[k, ph] : plain) {
                label(media::audioFieldName(k));
                field(k, x + cp, inner, k == 3 && !now.artist.empty() ? now.artist : ph);
                cy += 48.f;
            }
            // Track and disc: two numbers each, on one row
            {
                const float half = (inner - 12.f) / 2.f, nw = (half - 28.f) / 2.f;
                text(ui_, "Track", x + cp, cy + 13.f, type::labelMedium, muted);
                text(ui_, "Disc", x + cp + half + 12.f, cy + 13.f, type::labelMedium, muted);
                cy += 18.f;
                for (int side = 0; side < 2; ++side) {
                    const float fx = x + cp + float(side) * (half + 12.f);
                    field(4 + side * 2, fx, nw, "");
                    text(ui_, "of", fx + nw + 14.f, midBaseline(ui_, type::bodyMedium, cy, 40.f), type::bodyMedium, muted, Align::Center);
                    field(5 + side * 2, fx + nw + 28.f, nw, "");
                }
                cy += 48.f;
            }
            const std::pair<int, const char *> rest[] = {{8, "Add a year"}, {9, "Add a genre"}, {10, "Add a composer"}, {11, "Add a comment"}};
            for (const auto &[k, ph] : rest) {
                label(media::audioFieldName(k));
                field(k, x + cp, inner, ph);
                cy += 48.f;
            }
            if (album) {
                // The rest of the album: its shared fields, and the cover
                const int others = int(info.album.size()) - 1;
                text(ui_, elided(ui_, "Also on the album’s other " + std::to_string(others) + (others == 1 ? " track" : " tracks") + " here:",
                                 type::bodyMedium, inner), x + cp, cy + 18.f, type::bodyMedium, P.colorOnSurface);
                cy += 30.f;
                auto tick = [&](const std::string &id, const std::string &l, bool on, bool changed) {
                    const Box row{x + cp - 6.f, cy, inner + 12.f, 30.f};
                    stateLayer(ui_, id, row, 15.f, P.colorOnSurface, {.zoomHover = false});
                    const Box ind{row.x + 10.f, row.cy() - 9.f, 18.f, 18.f};
                    if (on) {
                        fill(ui_, ind, 4.f, P.primary);
                        glyph(ui_, "check", ind.cx(), ind.cy(), 14, P.colorOnPrimary);
                    } else {
                        stroke(ui_, ind, 4.f, 2.f, fade(muted, 0.7f));
                    }
                    text(ui_, l, ind.right() + 12.f, midBaseline(ui_, type::bodyMedium, row.y, row.h), type::bodyMedium, P.colorOnSurface);
                    if (changed) text(ui_, "changed", row.right() - 10.f, midBaseline(ui_, type::bodySmall, row.y, row.h), type::bodySmall, P.warningOrange, Align::Right);
                    cy += 30.f;
                };
                for (int k : {2, 3, 8, 9}) tick("page/audio/ap/" + std::to_string(k), media::audioFieldName(k), du.albumApply[k], tagsDiffer(shown, now, k));
                tick("page/audio/apcover", "The cover", du.albumCover, du.coverMode != 0);
                cy += 8.f;
            }
            const bool changed = !(now == shown) || du.coverMode != 0;
            cy += 4.f;
            const std::string st = saving ? (of > 1 ? "Saving " + std::to_string(at) + " of " + std::to_string(of) + "…" : "Saving…") : "Save";
            PillSpec save{.text = st, .icon = "save", .variant = PillVariant::Filled, .compact = true, .enabled = changed && !saving};
            const float sw = pillWidth(ui_, save);
            pillButton(ui_, "page/audio/save", x + cp, cy, save);
            ui_.tip("page/audio/save", "Writes a new copy over it (the sound as it is). Undo is offered after.");
            pillButton(ui_, "page/audio/cancel", x + cp + sw + 8.f, cy, {.text = "Cancel", .variant = PillVariant::Text, .compact = true, .enabled = !saving});
            if (!changed && !saving)
                text(ui_, "Nothing changed yet", x + w - cp, cy + 22.f, type::bodySmall, muted, Align::Right);
            cy += 42.f;
        } else if (none) {
            text(ui_, "The file has no title, artist or album.", x + cp, cy + 12.f, type::bodyMedium, muted);
            cy += 22.f;
            if (a.canWrite && live) {
                pillButton(ui_, "page/audio/edit", x + cp, cy + 6.f, {.text = "Add them", .icon = "edit", .variant = PillVariant::Tonal, .compact = true});
                cy += 46.f;
            }
        } else {
            for (size_t k = 0; k < rows.size(); ++k) {
                text(ui_, rows[k].label, x + cp, cy + 14.f, type::bodyMedium, muted);
                kit::lines(ui_, wrapped[k], x + cp + labW, cy + 14.f, 19.f, type::bodyMedium, P.colorOnSurface);
                cy += float(std::max<size_t>(1, wrapped[k].size())) * 19.f + 4.f;
            }
        }
        if (!a.canWrite && !a.writeWhy.empty()) text(ui_, elided(ui_, a.writeWhy, type::bodySmall, inner), x + cp, cy + 14.f, type::bodySmall, muted);
        y = card.bottom() + gap;
    }

    // ── The album's tracks here ──
    if (info.album.size() >= 2) {
        const size_t show = std::min<size_t>(info.album.size(), 14);
        const float rh = 36.f;
        const bool more = info.album.size() > show;
        const Box card{x, y, w, cp + 26.f + float(show) * rh + (more ? 28.f : 0.f) + cp - 8.f};
        fill(ui_, card, 20.f, cardFill);
        cardTitle(card.y + cp - 4.f, "On this album", "in this folder");
        float cy = card.y + cp + 24.f;
        for (size_t i = 0; i < show; ++i) {
            const auto &t = info.album[i];
            const Box row{x + cp - 8.f, cy, inner + 16.f, rh};
            const bool me = t.path == f.path;
            const std::string id = "page/audio/trk/" + std::to_string(i);
            if (me) fill(ui_, row, 10.f, fade(P.primary, P.dark ? 0.22f : 0.14f));
            else if (live) stateLayer(ui_, id, row, 10.f, P.colorOnSurface, {.zoomHover = false});
            const std::string n = t.tags.track;
            text(ui_, n, row.x + 30.f, midBaseline(ui_, type::bodyMedium.tnum(), row.y, row.h), type::bodyMedium.tnum(), muted, Align::Right);
            const std::string title = !t.tags.title.empty() ? t.tags.title : fs::path(t.path).stem().string();
            const std::string d = t.duration > 0 ? media::clock(t.duration) : std::string();
            const float dw = textWidth(ui_, d, type::bodyMedium.tnum());
            text(ui_, elided(ui_, title, me ? type::bodyMedium.bold(600) : type::bodyMedium, row.w - 52.f - dw - 16.f), row.x + 42.f,
                 midBaseline(ui_, type::bodyMedium, row.y, row.h), me ? type::bodyMedium.bold(600) : type::bodyMedium, P.colorOnSurface);
            text(ui_, d, row.right() - 10.f, midBaseline(ui_, type::bodyMedium.tnum(), row.y, row.h), type::bodyMedium.tnum(), muted, Align::Right);
            cy += rh;
        }
        if (more) text(ui_, std::to_string(info.album.size() - show) + " more", x + cp, cy + 18.f, type::bodyMedium, muted);
        y = card.bottom() + gap;
    }
    return y;
}

// ── Input ──

bool App::audioPageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f) {
    auto &du = page_.docUi;
    std::string tail;
    if (b == Ui::kLeftButton && down) {
        if (e.under("page/audio/f/", &tail)) {
            const int k = std::clamp(std::atoi(tail.c_str()), 0, media::kAudioFields - 1);
            if (focus_ == 8 && du.propFocus == k) return true;
            focus(0);
            du.propFocus = k;
            du.props[k].cursor = du.props[k].text.size();
            focus(8);
            return true;
        }
        // A press anywhere but the menu closes it
        if (du.coverMenu && !e.under("page/audio/cover/") && !e.is("page/audio/covermenu")) { du.coverMenu = false; dirty_ = true; }
        return false;
    }
    if (e.kind != Event::Click) return false;
    if (e.is("page/audio/edit")) audioEdit(true);
    else if (e.is("page/audio/cancel")) audioEdit(false);
    else if (e.is("page/audio/save")) audioSave();
    else if (e.under("page/audio/ap/", &tail)) {
        const int k = std::clamp(std::atoi(tail.c_str()), 0, media::kAudioFields - 1);
        du.albumApply[k] = !du.albumApply[k];
    }
    else if (e.is("page/audio/apcover")) du.albumCover = !du.albumCover;
    else if (e.is("page/audio/covermenu")) du.coverMenu = !du.coverMenu;
    else if (e.is("page/audio/cover/menu")) {}
    else if (e.under("page/audio/cover/pick/", &tail)) {
        const auto choices = coverChoices(fsModel_.items(), f.path);
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (k < choices.size()) {
            const std::string p = choices[k]->path;
            if (!du.audioEditing) audioEdit(true);
            du.coverMode = doc::CoverEdit::Set;
            du.coverPicture = p;
        }
        du.coverMenu = false;
    }
    else if (e.is("page/audio/cover/choose")) { du.coverMenu = false; audioPickCover(); }
    else if (e.is("page/audio/cover/embed")) {
        std::string beside;
        if (auto box = page_.doc) { std::lock_guard lk(box->mu); beside = box->info.audio.coverFile; }
        if (!beside.empty()) {
            if (!du.audioEditing) audioEdit(true);
            du.coverMode = doc::CoverEdit::Set;
            du.coverPicture = beside;
        }
        du.coverMenu = false;
    }
    else if (e.is("page/audio/cover/remove")) {
        if (!du.audioEditing) audioEdit(true);
        du.coverMode = doc::CoverEdit::Remove;
        du.coverPicture.clear();
        du.coverMenu = false;
    }
    else if (e.is("page/audio/cover/undo")) {
        du.coverMode = doc::CoverEdit::Keep;
        du.coverPicture.clear();
        du.coverMenu = false;
    }
    else if (e.is("page/audio/cover/save")) {
        du.coverMenu = false;
        std::thread([fsv = page_.frameSave, path = f.path, wake = wakeFn()] {
            std::string err;
            const std::string out = doc::saveCoverBeside(path, &err);
            {
                std::lock_guard lk(fsv->mu);
                fsv->done = true;
                fsv->err = out.empty() ? err : std::string();
                fsv->path = out;
            }
            wake();
        }).detach();
    }
    else if (e.under("page/audio/trk/", &tail)) {
        std::string path;
        if (auto box = page_.doc) {
            std::lock_guard lk(box->mu);
            const size_t k = size_t(std::atoi(tail.c_str()));
            if (k < box->info.album.size()) path = box->info.album[k].path;
        }
        const auto &items = fsModel_.items();
        for (size_t i = 0; i < items.size() && !path.empty(); ++i)
            if (items[i].path == path) {
                if (du.audioEditing) audioEdit(false);
                page_.path = page_.shownPath = path;
                page_.scroll = 0.f;
                pageResetFolder();
                if (!pagePooled()) {
                    selectedPaths_ = {path};
                    selectedItem_ = selectAnchor_ = lastToggledItem_ = int(i);
                }
                requestPeek(items[i]);
                ui_.snap("page/slide", page_.width * 0.25f);
                break;
            }
    }
    else return false;
    dirty_ = true;
    return true;
}

bool App::audioPageKey(uint32_t sym, uint32_t mods) {
    auto &du = page_.docUi;
    if (focus_ != 8 || !du.audioEditing) return false;
    const bool enter = sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter;
    if (sym == XKB_KEY_Escape) {
        du.props[du.propFocus].set(media::audioField(du.audioShown, du.propFocus), monoMs());
        focus(0);
        return true;
    }
    if (enter) { focus(0); audioSave(); return true; }
    if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
        const int n = media::kAudioFields;
        du.propFocus = (du.propFocus + ((mods & MS_MOD_SHIFT) || sym == XKB_KEY_ISO_Left_Tab ? n - 1 : 1)) % n;
        du.props[du.propFocus].cursor = du.props[du.propFocus].text.size();
        dirty_ = true;
        return true;
    }
    return false;
}

bool App::audioPageWheel(double dy, int v120y) {
    auto &du = page_.docUi;
    if (du.lyrBox.w <= 0.f || !du.lyrBox.contains(float(px_), float(py_)) || du.lyrMax <= 0.f) return false;
    const float d = v120y != 0 ? float(v120y) / 120.f * 48.f : float(dy);
    du.lyrScroll = std::clamp(du.lyrScroll + d, 0.f, du.lyrMax);
    dirty_ = true;
    return true;
}

}  // namespace files
