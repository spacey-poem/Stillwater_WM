// A package's item page (.rpm, .deb, Flatpak's .flatpakref / .flatpakrepo / bundles): the document page
// (doc_page.cpp) with what the package is and brings where the document goes, the answers first; the panel
// (actions, About, tags and a note, where it came from, related) is the document page's:
//
//   ┌──────────────────────────────────────┐  ┌──────────────────────┐
//   │ ⚠ Signed by a key this system lacks  │  │ ▣ RPM PACKAGE         │
//   │ ⓘ It adds a software source          │  │ [Install] …           │
//   │ ⓘ Runs scripts as root [Show them]   │  ├──────────────────────┤
//   │ (icon) Visual Studio Code            │  │ About                 │
//   │ Apps │ Commands │ Services │ Files   │  │ Installed here        │
//   ├ >_ Terminal ─────────────────────────┤  └──────────────────────┘
//   │ $ sudo dnf install ./code-1.96.rpm   │
//   └──────────────────────────────────────┘
//
// Install, Update and Uninstall type the package manager's command into the page's terminal
// (page_terminal.cpp) in the package's folder: its transaction and its question are answered there. When
// the terminal is back at its prompt the package is read again (App::packageTermIdle) and what changed is
// said. Everything shown is read from the file by packages.hpp, on its thread; nothing in it runs.
#include "app.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/paint.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkImage.h"
#include "include/core/SkRRect.h"
#include "include/core/SkSamplingOptions.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;
namespace fs = std::filesystem;

std::vector<std::string> pageWrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines);  // page.cpp

namespace {

constexpr float kFileRowH = 26.f, kMonoH = 18.f;

std::string count(int64_t n) {
    std::string s = std::to_string(n);
    for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(size_t(i), ",");
    return s;
}
std::string plural(int64_t n, const char *one, const char *many) { return count(n) + " " + (n == 1 ? one : many); }

std::string managerName() {
    const auto &s = Packages::system();
    return s.atomic ? "rpm-ostree" : s.dnf ? "dnf" : s.zypper ? "zypper" : s.yum ? "yum" : s.apt ? "apt" : "the package manager";
}

struct Mono {
    SkFont font;
    float ascent = 12.f;
};
Mono monoFont(Ui &ui) {
    Mono m;
    m.font = SkFont(ui.gpu().face("monospace", SkFontStyle::Normal()), 12.5f);
    m.font.setSubpixel(true);
    SkFontMetrics fm{};
    m.font.getMetrics(&fm);
    m.ascent = -fm.fAscent + std::floor((kMonoH - (fm.fDescent - fm.fAscent)) / 2.f);
    return m;
}

}  // namespace

// ── The left side ──

void App::packagePreview(const FileItem *f, kit::Box pv, bool live, bool front) {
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
    const Packages::Info *pi = packages_.askDetailed(f->path);
    if (!pi || !pi->detailed) {
        if (pi && !pi->read && !pi->note.empty()) {
            glyph(ui_, "error", pv.cx(), pv.cy() - 30.f, 56, P.errorColor);
            const auto ls = pageWrapText(ui_, pi->note, type::bodyLarge, std::min(pv.w - 80.f, 520.f), 4);
            float ty = pv.cy() + 20.f;
            for (const auto &l : ls) { text(ui_, l, pv.cx(), ty, type::bodyLarge, P.colorOnSurface, Align::Center); ty += 22.f; }
            return;
        }
        glyph(ui_, "package_2", pv.cx(), pv.cy() - 18.f, 56, fade(muted, 0.6f));
        text(ui_, "Reading the package…", pv.cx(), pv.cy() + 30.f, type::bodyLarge, muted, Align::Center);
        return;
    }
    const Packages::Info &in = *pi;
    if (!in.read) {
        glyph(ui_, "error", pv.cx(), pv.cy() - 30.f, 56, P.errorColor);
        const auto ls = pageWrapText(ui_, in.note.empty() ? "It couldn’t be read." : in.note, type::bodyLarge, std::min(pv.w - 80.f, 520.f), 4);
        float ty = pv.cy() + 20.f;
        for (const auto &l : ls) { text(ui_, l, pv.cx(), ty, type::bodyLarge, P.colorOnSurface, Align::Center); ty += 22.f; }
        return;
    }
    const bool flat = Packages::isFlatpak(in.format);
    const bool repo = in.format == Packages::Format::FlatpakRepo;
    const float px = pv.x + 16.f, pw = pv.w - 32.f;
    du.pkgScroll = std::clamp(du.pkgScroll, 0.f, du.pkgMax);
    Ui::Scope clip(ui_, pv, 0.f, -du.pkgScroll);
    float y = pv.y + 16.f;
    auto backRow = [&](const std::string &title) {
        PillSpec back{.text = "What it brings", .icon = "arrow_back", .variant = PillVariant::Text, .compact = true};
        if (live) pillButton(ui_, "page/pkg/back", px - 6.f, y, back);
        text(ui_, title, px + pillWidth(ui_, back) + 6.f, midBaseline(ui_, type::titleSmall, y, 32.f), type::titleSmall, P.colorOnSurface);
        y += 44.f;
    };

    // ── Its files ──
    if (du.pkgView == 1 && !in.files.empty()) {
        backRow(plural(in.fileCount, "file", "files") + (in.files.size() >= Packages::kMaxFiles ? " (the first " + count(int64_t(in.files.size())) + " listed)" : ""));
        const float top = y;
        const float visTop = pv.y + du.pkgScroll, visBottom = pv.bottom() + du.pkgScroll;
        const size_t first = size_t(std::max(0.f, std::floor((visTop - top) / kFileRowH)));
        for (size_t i = first; i < in.files.size(); ++i) {
            const float ry = top + float(i) * kFileRowH;
            if (ry > visBottom) break;
            const auto &fe = in.files[i];
            glyph(ui_, fe.dir ? "folder" : fe.link ? "link" : "draft", px + 10.f, ry + kFileRowH / 2.f, 16, fe.dir ? P.primary : muted);
            const std::string sz = fe.dir || fe.link ? std::string() : FsModel::formatSize(fe.size, false);
            const float sw = sz.empty() ? 0.f : textWidth(ui_, sz, type::bodySmall.tnum()) + 12.f;
            text(ui_, elided(ui_, fe.path, type::bodyMedium, pw - 30.f - sw), px + 26.f, midBaseline(ui_, type::bodyMedium, ry, kFileRowH), type::bodyMedium,
                 P.colorOnSurface);
            if (!sz.empty()) text(ui_, sz, px + pw, midBaseline(ui_, type::bodySmall, ry, kFileRowH), type::bodySmall.tnum(), muted, Align::Right);
        }
        y = top + float(in.files.size()) * kFileRowH + 16.f;
        du.pkgMax = std::max(0.f, y - pv.y - pv.h);
        return;
    }
    // ── Its scripts ──
    if (du.pkgView == 2 && !in.scripts.empty()) {
        backRow("The scripts it runs as root");
        const Mono m = monoFont(ui_);
        SkPaint ink;
        ink.setAntiAlias(true);
        ink.setColor(SkColor4f{P.colorOnSurface.r, P.colorOnSurface.g, P.colorOnSurface.b, 0.9f}.toSkColor());
        const float maxChars = std::max(10.f, (pw - 16.f) / std::max(4.f, m.font.measureText("M", 1, SkTextEncoding::kUTF8)));
        for (const auto &s : in.scripts) {
            text(ui_, s.when + "  ·  " + plural(s.lines, "line", "lines"), px, y + 16.f, type::titleSmall, P.colorOnSurface);
            y += 28.f;
            size_t a = 0;
            while (a < s.text.size()) {
                size_t b = s.text.find('\n', a);
                if (b == std::string::npos) b = s.text.size();
                std::string line = s.text.substr(a, b - a);
                for (size_t t; (t = line.find('\t')) != std::string::npos;) line.replace(t, 1, "    ");
                if (line.size() > size_t(maxChars)) line = line.substr(0, size_t(maxChars) - 1) + "…";
                if (y + kMonoH > pv.y + du.pkgScroll - 40.f && y < pv.bottom() + du.pkgScroll + 40.f)
                    ui_.canvas()->drawSimpleText(line.data(), line.size(), SkTextEncoding::kUTF8, px + 8.f, y + m.ascent, m.font, ink);
                y += kMonoH;
                a = b + 1;
            }
            y += 18.f;
        }
        du.pkgMax = std::max(0.f, y - pv.y - pv.h);
        return;
    }
    du.pkgView = 0;

    // ── Notices: what people ask first ──
    enum Tone { Info, Ok, Warn, Bad };
    struct Notice {
        Tone tone;
        std::string icon, title, detail;
        std::vector<std::pair<std::string, std::string>> acts;  // id, label (the first filled)
    };
    std::vector<Notice> notes;
    const bool mine = pkgRun_.path == f->path;
    const std::string what = repo ? "source" : "package";
    if (mine && pkgRun_.waiting) {
        notes.push_back({Info, "terminal", std::string(pkgRun_.remove ? (repo ? "Removing it" : "Uninstalling it") : (repo ? "Adding it" : "Installing it")) + " in the terminal below",
                         "Answer its questions there. When it’s back at its prompt, this page reads the " + what + " again.", {}});
    } else if (mine && pkgRun_.done && !pkgRun_.outcome.empty()) {
        if (pkgRun_.remove) {
            notes.push_back({Ok, "check_circle", pkgRun_.outcome, repo ? "Flatpak no longer installs from it." : "Its settings in your home folder stay.", {}});
        } else {
            std::vector<std::pair<std::string, std::string>> acts;
            const bool canOpen = flat ? (!repo && !in.isRuntime) : !in.apps.empty();
            const std::string app = in.appEntries.empty() ? in.name : in.appEntries.front().name;
            if (canOpen) acts.push_back({"page/pkg/open", app.size() <= 18 ? "Open " + app : std::string("Open the app")});
            acts.push_back({"page/pkg/trash", repo ? "Move the file to the trash" : "Move the installer to the trash"});
            notes.push_back({Ok, "check_circle", pkgRun_.outcome, repo ? "Flatpak can install apps from it now." : "It’s on this computer now: the installer isn’t needed any more.", acts});
        }
    } else if (in.installed) {
        if (repo)
            notes.push_back({Ok, "check_circle", "A source here already, as “" + in.installedVersion + "”", "Flatpak installs from " + in.remoteUrl + ".", {}});
        else if (in.compare > 0)
            notes.push_back({Info, "upgrade", "Version " + in.installedVersion + " is installed", "This one is newer: Update replaces it.", {}});
        else if (in.compare < 0)
            notes.push_back({Info, "info", "A newer version is installed (" + in.installedVersion + ")", "This one is older; the installed one stays.", {}});
        else
            notes.push_back({Ok, "check_circle", "Installed, this version" + std::string(in.installation.empty() ? "" : " (" + in.installation + ")"),
                             "Nothing to do with this file but keep it or put it away.", {{"page/pkg/trash", "Move the installer to the trash"}}});
    }
    if (!in.note.empty()) {
        const bool other = !flat && in.format != Packages::systemFormat();
        notes.push_back({other || !in.archOk || in.sourcePackage ? Bad : Info, other || !in.archOk ? "block" : "info",
                         other ? Packages::systemName() + " installs " + Packages::formatName(Packages::systemFormat()) + " packages"
                               : !in.archOk ? "Made for another kind of computer" : in.sourcePackage ? "A source package" : "It can’t be installed here",
                         in.note + (other ? " Its files are listed; it isn’t installed here." : ""), {}});
    }
    switch (in.sig) {
    case Packages::Sig::Good:
        notes.push_back({Ok, "verified_user", in.signer.empty() ? "Signed" : "Signed by " + in.signer,
                         "Key " + in.sigKey + ", which this system has: it’s the file its maker signed.", {}});
        break;
    case Packages::Sig::NoKey:
        notes.push_back({Warn, "shield", "Signed by a key this system doesn’t have",
                         (in.signer.empty() ? std::string() : in.signer + ", ") + "key " + in.sigKey + ". " +
                             (Packages::system().dnf ? "dnf installs it anyway: it doesn’t check a downloaded file’s signature by default."
                                                     : "Whether it’s the maker’s file can’t be told from here."), {}});
        break;
    case Packages::Sig::Bad:
        notes.push_back({Bad, "gpp_bad", "Its signature doesn’t match",
                         "It was changed after it was signed: a damaged download, or not the maker’s file.", {}});
        break;
    case Packages::Sig::None:
        if (in.format == Packages::Format::Rpm)
            notes.push_back({Warn, "shield", "Not signed", "Nothing says who made it; " + managerName() + " installs it without asking about that.", {}});
        break;
    case Packages::Sig::Unknown: break;
    }
    if (flat && !repo && !in.installed) {
        if (in.keyIncluded) notes.push_back({Ok, "verified_user", "Its source’s key comes with it", "Flatpak checks what it downloads against that key.", {}});
        else if (in.format == Packages::Format::FlatpakBundle) notes.push_back({Info, "shield", "Not signed", "Nothing in the bundle says who made it.", {}});
    }
    if (!in.sources.empty() && !(mine && pkgRun_.done && !pkgRun_.remove)) {
        std::string list;
        for (const auto &s : in.sources) list += (list.empty() ? "" : ", ") + s;
        if (repo)
            notes.push_back({Info, "dns", "It adds a source to Flatpak", list + ". Apps installed from it get their updates from there.", {}});
        else if (flat)
            notes.push_back({Info, "dns", "It adds a source to Flatpak", list + ", which it installs from and keeps for updates.", {}});
        else
            notes.push_back({Info, "dns", "It adds a software source", list + ": later updates come through " + managerName() + " with everything else.", {}});
    }
    if (!in.scripts.empty()) {
        std::string sum;
        for (const auto &s : in.scripts) sum += (sum.empty() ? "" : "; ") + s.when + ": " + plural(s.lines, "line", "lines");
        notes.push_back({Info, "code", "Runs scripts as root while installing", sum + ".", {{"page/pkg/scripts", "Show them"}}});
    }
    if (in.format == Packages::Format::Rpm && Packages::atomic() && !in.installed)
        notes.push_back({Info, "layers", "Layered onto the system", "On " + Packages::systemName() + " rpm-ostree adds it to the next system image: it’s there after a restart.", {}});
    if (in.isRuntime) notes.push_back({Info, "info", "A runtime", "What Flatpak apps run on, not an app of its own.", {}});

    for (const auto &n : notes) {
        const Rgba tint = n.tone == Ok ? Rgba{0.25f, 0.65f, 0.40f, 1.f} : n.tone == Warn ? P.warningOrange : n.tone == Bad ? P.errorColor : P.primary;
        const float tx = px + 46.f, tw = pw - 46.f - 14.f;
        const auto ls = pageWrapText(ui_, n.detail, type::bodyMedium, tw, 4);
        float h = 12.f + 20.f + float(ls.size()) * 19.f + 12.f;
        if (!n.acts.empty()) h += 42.f;
        const Box nb{px, y, pw, h};
        fill(ui_, nb, 14.f, fade(tint, P.dark ? 0.16f : 0.12f));
        glyph(ui_, n.icon, px + 24.f, y + 24.f, 22, tint);
        text(ui_, elided(ui_, n.title, type::titleSmall, tw), tx, y + 12.f + 15.f, type::titleSmall, P.colorOnSurface);
        float ly = y + 12.f + 20.f + 14.f;
        for (const auto &l : ls) { text(ui_, l, tx, ly, type::bodyMedium, P.colorOnSurface); ly += 19.f; }
        if (!n.acts.empty() && live) {
            float ax = tx;
            const float ay = y + 12.f + 20.f + float(ls.size()) * 19.f + 8.f;
            for (size_t k = 0; k < n.acts.size(); ++k) {
                PillSpec ps{.text = n.acts[k].second, .variant = k == 0 ? PillVariant::Filled : PillVariant::Tonal, .compact = true};
                const float aw = pillWidth(ui_, ps);
                if (ax > tx && ax + aw > tx + tw) break;
                pillButton(ui_, pre + n.acts[k].first, ax, ay, ps);
                ax += aw + 8.f;
            }
        }
        y += h + 10.f;
    }

    // ── What it is ──
    y += 8.f;
    {
        const float tile = 64.f;
        const Box ib{px, y, tile, tile};
        sk_sp<SkImage> img = in.icon.empty() ? nullptr : kit::iconImage(in.icon, 128);
        if (img) {
            const float s = std::min(ib.w / float(img->width()), ib.h / float(img->height()));
            const Box d{ib.cx() - float(img->width()) * s / 2.f, ib.cy() - float(img->height()) * s / 2.f, float(img->width()) * s, float(img->height()) * s};
            ui_.canvas()->drawImageRect(img, d.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
        } else {
            fill(ui_, ib, 16.f, fade(P.primary, 0.14f));
            glyph(ui_, repo ? "dns" : "package_2", ib.cx(), ib.cy(), 34, P.primary);
        }
        const float tx = ib.right() + 16.f, tw = pw - (tx - px);
        const std::string title = !in.appEntries.empty() && in.appEntries.size() == 1 ? in.appEntries.front().name : in.name;
        text(ui_, elided(ui_, title, type::titleLarge.bold(600), tw), tx, y + 26.f, type::titleLarge.bold(600), P.colorOnSurface);
        std::string sub = in.summary;
        if (flat && !in.id.empty() && in.id != title) sub = sub.empty() ? in.id : sub + "  ·  " + in.id;
        else if (!flat && in.name != title) sub = sub.empty() ? in.name : sub + "  ·  " + in.name;
        const auto sl = pageWrapText(ui_, sub, type::bodyMedium, tw, 2);
        float sy = y + 50.f;
        for (const auto &l : sl) { text(ui_, l, tx, sy, type::bodyMedium, muted); sy += 19.f; }
        y = std::max(ib.bottom(), sy - 6.f) + 14.f;
    }
    if (!in.description.empty()) {
        const auto dl = pageWrapText(ui_, in.description, type::bodyMedium, std::min(pw, 760.f), 14);
        for (const auto &l : dl) { text(ui_, l, px, y + 14.f, type::bodyMedium, P.colorOnSurface); y += 20.f; }
        y += 12.f;
    }

    // ── What it brings: tiles ──
    struct Tile {
        std::string title;
        std::vector<std::pair<std::string, bool>> lines;  // text, notable
        bool apps = false, mono = false;
    };
    std::vector<Tile> tiles;
    if (!in.appEntries.empty()) {
        Tile t{"Apps", {}, true, false};
        for (const auto &a : in.appEntries) t.lines.push_back({a.name, false});
        tiles.push_back(t);
    }
    auto listTile = [&](const char *title, const std::vector<std::string> &v, size_t max, bool mono) {
        if (v.empty()) return;
        Tile t{title, {}, false, mono};
        for (size_t i = 0; i < v.size() && i < max; ++i) t.lines.push_back({v[i], false});
        if (v.size() > max) t.lines.push_back({"and " + count(int64_t(v.size() - max)) + " more", false});
        tiles.push_back(t);
    };
    listTile("Commands", in.commands, 5, true);
    listTile("Services", in.services, 4, true);
    if (!in.permissions.empty()) {
        Tile t{"What it may reach", {}, false, false};
        for (const auto &p : in.permissions) t.lines.push_back({p.text, p.notable});
        tiles.push_back(t);
    }
    if (flat && !in.runtime.empty()) tiles.push_back({in.isRuntime ? "Source" : "Runs on", {{in.runtime, false}}, false, true});
    if (flat && !in.remoteUrl.empty() && !repo) tiles.push_back({"Comes from", {{in.remoteUrl, false}}, false, false});
    if (in.fileCount > 0) {
        Tile t{"Other files", {{plural(in.fileCount, "file", "files"), false}}, false, false};
        if (!in.mainDir.empty() && in.mainDirCount * 2 >= in.fileCount) t.lines.push_back({"most in " + in.mainDir, false});
        tiles.push_back(t);
    }
    if (!tiles.empty()) {
        const int cols = std::max(1, std::min(int(tiles.size()), int((pw + 10.f) / 230.f)));
        const float tw = (pw - 10.f * float(cols - 1)) / float(cols);
        for (size_t r = 0; r < tiles.size(); r += size_t(cols)) {
            float rowH = 0.f;
            for (size_t c = r; c < std::min(tiles.size(), r + size_t(cols)); ++c)
                rowH = std::max(rowH, 14.f + 18.f + float(tiles[c].lines.size()) * (tiles[c].apps ? 30.f : 21.f) + 12.f);
            for (size_t c = r; c < std::min(tiles.size(), r + size_t(cols)); ++c) {
                const Tile &t = tiles[c];
                const Box tb{px + float(c - r) * (tw + 10.f), y, tw, rowH};
                fill(ui_, tb, 14.f, P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainerLowest);
                std::string up = t.title;
                for (auto &ch : up) ch = char(std::toupper(static_cast<unsigned char>(ch)));
                text(ui_, up, tb.x + 14.f, tb.y + 14.f + 11.f, type::labelSmall, muted);
                float ly = tb.y + 14.f + 18.f;
                for (size_t k = 0; k < t.lines.size(); ++k) {
                    const auto &[s, notable] = t.lines[k];
                    if (t.apps) {
                        const auto &a = in.appEntries[k];
                        sk_sp<SkImage> ai = a.icon.empty() ? nullptr : kit::iconImage(a.icon, 48);
                        const Box ab{tb.x + 14.f, ly + 3.f, 24.f, 24.f};
                        if (ai) ui_.canvas()->drawImageRect(ai, ab.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
                        else glyph(ui_, "apps", ab.cx(), ab.cy(), 20, P.primary);
                        float nameW = tb.w - 14.f - 32.f - 14.f;
                        if (in.installed && live) {
                            PillSpec op{.text = "Open", .variant = PillVariant::Text, .compact = true};
                            const float ow = pillWidth(ui_, op);
                            pillButton(ui_, "page/pkg/app/" + std::to_string(k), tb.right() - 8.f - ow, ly - 1.f, op);
                            nameW -= ow;
                        }
                        text(ui_, elided(ui_, s, type::bodyMedium, nameW), ab.right() + 8.f, midBaseline(ui_, type::bodyMedium, ly, 30.f), type::bodyMedium,
                             P.colorOnSurface);
                        ly += 30.f;
                    } else {
                        const bool more = k + 1 == t.lines.size() && s.rfind("and ", 0) == 0 && s.find(" more") != std::string::npos;
                        const Rgba ink = notable ? P.warningOrange : more ? muted : P.colorOnSurface;
                        text(ui_, elided(ui_, s, type::bodyMedium, tb.w - 28.f), tb.x + 14.f, ly + 15.f, type::bodyMedium, ink);
                        ly += 21.f;
                    }
                }
            }
            y += rowH + 10.f;
        }
    }
    // The whole list, the scripts
    {
        float bx = px - 6.f;
        if (!in.files.empty() && live) {
            PillSpec ps{.text = "Every file it puts", .icon = "list", .variant = PillVariant::Text, .compact = true};
            pillButton(ui_, "page/pkg/files", bx, y + 2.f, ps);
            bx += pillWidth(ui_, ps) + 6.f;
        }
        if (!in.scripts.empty() && live) {
            PillSpec ps{.text = "Its scripts", .icon = "code", .variant = PillVariant::Text, .compact = true};
            pillButton(ui_, "page/pkg/scripts", bx, y + 2.f, ps);
        }
        if (!in.files.empty() || !in.scripts.empty()) y += 44.f;
    }
    du.pkgMax = std::max(0.f, y + 8.f - pv.y - pv.h);
}

// ── The panel ──

void App::packageAboutRows(const FileItem &f, std::vector<std::pair<std::string, std::string>> &bigs,
                           std::vector<std::pair<std::string, std::string>> &facts) {
    const Packages::Info *pi = packages_.info(f.path);
    if (pi && pi->read) {
        const auto &in = *pi;
        const bool flat = Packages::isFlatpak(in.format), repo = in.format == Packages::Format::FlatpakRepo;
        if (!repo && !in.version.empty() && in.version.size() <= 16) bigs.push_back({in.version, flat && in.version == in.branch ? "branch" : "version"});
        if (!in.size.empty()) bigs.push_back({in.size, "installed"});
        if (in.fileCount > 0) bigs.push_back({count(in.fileCount), in.fileCount == 1 ? "file" : "files"});
        facts.push_back({flat ? (repo ? "Source" : "App ID") : "Package", flat && !repo ? in.id : in.name});
        if (!repo && !in.version.empty() && in.version.size() > 16) facts.push_back({"Version", in.version});
        if (flat && !repo && in.version != in.branch && !in.branch.empty()) facts.push_back({"Branch", in.branch});
        if (!in.arch.empty())
            facts.push_back({"Architecture", in.arch + (in.archOk && in.arch != "noarch" && in.arch != "all" ? " (this computer’s)" : in.archOk ? " (any computer)" : "")});
        if (!in.license.empty()) facts.push_back({"License", in.license});
        if (!in.vendor.empty()) facts.push_back({in.format == Packages::Format::Deb ? "Maintainer" : flat ? "Developer" : "Vendor", in.vendor});
        if (!in.built.empty()) facts.push_back({"Built", in.built});
        if (!in.homepage.empty()) facts.push_back({"Homepage", in.homepage});
        if (in.sig == Packages::Sig::Good) facts.push_back({"Signed", in.signer.empty() ? "Yes (" + in.sigKey + ")" : in.signer});
        else if (in.sig == Packages::Sig::NoKey) facts.push_back({"Signed", "Key " + in.sigKey + ", not on this system"});
        else if (in.sig == Packages::Sig::None && in.format == Packages::Format::Rpm) facts.push_back({"Signed", "No"});
        if (repo || (flat && !in.remoteUrl.empty())) facts.push_back({repo ? "Address" : "From", in.remoteUrl});
    } else {
        bigs.clear();
    }
    facts.push_back({"Size", f.size});
    facts.push_back({"Changed", f.modified});
    facts.push_back({"Location", FsModel::collapseHome(fs::path(f.path).parent_path().string())});
}

float App::packageCards(const FileItem &f, float x, float y, float w, bool live) {
    (void)live;
    const Packages::Info *pi = packages_.info(f.path);
    if (!pi || !pi->read || !pi->installed || pi->format == Packages::Format::FlatpakRepo) return y;
    const auto &P = ui_.pal();
    const Rgba cardFill = P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainer;
    const Rgba muted = P.colorOnSurfaceVariant;
    const float cp = 18.f;
    std::vector<std::pair<std::string, std::string>> rows{{"Version", pi->installedVersion}};
    if (!pi->installation.empty()) rows.push_back({"For", pi->installation == "user" ? "You (your own installation)" : "Everyone (the system’s)"});
    rows.push_back({"This file", pi->compare > 0 ? "Newer" : pi->compare < 0 ? "Older" : "The same version"});
    const Box card{x, y, w, cp + 24.f + float(rows.size()) * 23.f + cp - 4.f};
    fill(ui_, card, 20.f, cardFill);
    text(ui_, "Installed here", x + cp, card.y + cp - 4.f + 16.f, type::titleSmall, P.colorOnSurface);
    float cy = card.y + cp + 24.f;
    for (const auto &[k, v] : rows) {
        text(ui_, k, x + cp, cy + 14.f, type::bodyMedium, muted);
        text(ui_, elided(ui_, v, type::bodyMedium, w - cp * 2.f - 104.f), x + cp + 104.f, cy + 14.f, type::bodyMedium, P.colorOnSurface);
        cy += 23.f;
    }
    return card.bottom() + 12.f;
}

bool App::packagePageButton(const kit::Event &e, uint32_t b, bool down, const FileItem &f) {
    (void)b;
    (void)down;
    if (!e.under("page/pkg/")) return false;
    if (e.kind != Event::Click) return true;
    auto &du = page_.docUi;
    const Packages::Info *pi = packages_.info(f.path);
    std::string tail;
    if (e.is("page/pkg/files")) { du.pkgView = 1; du.pkgScroll = 0.f; }
    else if (e.is("page/pkg/scripts")) { du.pkgView = 2; du.pkgScroll = 0.f; }
    else if (e.is("page/pkg/back")) { du.pkgView = 0; du.pkgScroll = 0.f; }
    else if (e.is("page/pkg/open") && pi) {
        const bool ok = Packages::isFlatpak(pi->format) ? Packages::launchFlatpak(pi->id) : !pi->apps.empty() && Packages::launchApp(pi->apps.front());
        if (!ok) toastError("Couldn’t start “" + pi->name + "”");
    } else if (e.under("page/pkg/app/", &tail) && pi) {
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (k < pi->appEntries.size() && !Packages::launchApp(pi->appEntries[k].desktop)) toastError("Couldn’t start “" + pi->appEntries[k].name + "”");
    } else if (e.is("page/pkg/trash")) {
        int n = pageNeighbour(1);
        if (n < 0) n = pageNeighbour(-1);
        const auto &items = fsModel_.items();
        const std::string next = n >= 0 ? items[size_t(n)].path : std::string();
        trashPaths({f.path});
        pageAfterAction("menu/trash", next);
    }
    dirty_ = true;
    return true;
}

bool App::packagePageWheel(double dy, int v120y) {
    auto &du = page_.docUi;
    if (du.pvBox.w <= 0.f || !du.pvBox.contains(float(px_), float(py_)) || du.pkgMax <= 0.f) return false;
    const float d = v120y != 0 ? float(v120y) / 120.f * 3.f * kFileRowH : float(dy);
    du.pkgScroll = std::clamp(du.pkgScroll + d, 0.f, du.pkgMax);
    dirty_ = true;
    return true;
}

}  // namespace files
