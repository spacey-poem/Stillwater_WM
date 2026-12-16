// A Windows program's item page (.exe, .msi): the document page (doc_page.cpp) with what the program is and
// how it runs here where the document goes; the panel (Run and its other ways, About, tags and a note,
// where it came from, related) is the document page's:
//
//   ┌──────────────────────────────────────┐  ┌──────────────────────┐
//   │ ⚠ It needed MSVCP140.dll last time   │  │ ▣ WINDOWS INSTALLER   │
//   │   [Install vcrun2022] [What it printed]│ │ [Install] …          │
//   │ (icon) Acme Studio                    │  ├──────────────────────┤
//   │ Acme Ltd · Acme Studio Setup          │  │ About                 │
//   │ Runs with │ Its Windows │ Installed   │  └──────────────────────┘
//   ├ >_ Terminal ─────────────────────────┤
//   │ $ WINEPREFIX=… winetricks vcrun2022  │
//   └──────────────────────────────────────┘
//
// Everything shown is read from the file (win_info.hpp: PE headers, VERSIONINFO, an MSI's summary), from the
// prefix it runs in (folder_wine.hpp) and from the log its last run left (windows_apps.hpp); nothing runs
// until a button is pressed. Install Wine and the winetricks fixes are typed into the page's terminal
// (page_terminal.cpp) and followed to its prompt (App::winTermIdle).
#include "app.hpp"

#include "ui/kit/controls.hpp"
#include "ui/kit/icon.hpp"
#include "ui/kit/paint.hpp"
#include "util/pe_icon.hpp"

#include "include/core/SkCanvas.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkImage.h"
#include "include/core/SkSamplingOptions.h"

#include <sys/stat.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace files {
using namespace kit;
using stillwater::ui::Rgba;
namespace fs = std::filesystem;

std::vector<std::string> pageWrapText(Ui &ui, const std::string &s, Font f, float maxW, int maxLines);  // page.cpp

namespace {

constexpr float kMonoH = 18.f;

int64_t mtimeOf(const std::string &p) {
    struct stat st{};
    return ::stat(p.c_str(), &st) == 0 ? int64_t(st.st_mtime) : -1;
}

std::string when(int64_t t) {
    if (t <= 0) return {};
    const time_t tt = time_t(t), now = time(nullptr);
    std::tm lt{}, ln{};
    localtime_r(&tt, &lt);
    localtime_r(&now, &ln);
    char buf[64];
    if (lt.tm_year == ln.tm_year && lt.tm_yday == ln.tm_yday) strftime(buf, sizeof buf, "today, %H:%M", &lt);
    else if (lt.tm_year == ln.tm_year && lt.tm_yday + 1 == ln.tm_yday) strftime(buf, sizeof buf, "yesterday, %H:%M", &lt);
    else strftime(buf, sizeof buf, "%-d %B %Y, %H:%M", &lt);
    return buf;
}
std::string day(int64_t t) {
    if (t <= 0) return {};
    const time_t tt = time_t(t);
    std::tm lt{};
    localtime_r(&tt, &lt);
    char buf[48];
    strftime(buf, sizeof buf, "%-d %B %Y", &lt);
    return buf;
}

// The distribution's command that installs these packages ("" when it isn't known)
std::string systemInstall(const std::string &pkgs) {
    const auto &s = Packages::system();
    const std::string root = s.root.empty() ? std::string() : s.root + " ";
    if (s.atomic) return root + "rpm-ostree install " + pkgs;
    if (s.dnf) return root + "dnf install " + pkgs;
    if (s.zypper) return root + "zypper install " + pkgs;
    if (s.yum) return root + "yum install " + pkgs;
    if (s.apt) return root + "apt install " + pkgs;
    return {};
}

bool armOnly(const wininfo::Info &in) {
    const std::string m = Packages::machineArch();
    return in.machine == "ARM64" && m != "aarch64" && m != "arm64";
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

// ── What's read ──

const App::WinPage &App::winPageFor(const FileItem &f) {
    auto &w = winPage_;
    const auto now = std::chrono::steady_clock::now();
    const bool fresh = w.path != f.path || w.mtime != f.mtimeSec || w.size != f.sizeBytes;
    if (!fresh && now - w.checked < std::chrono::seconds(2)) return w;
    w.checked = now;
    if (fresh) {
        w = WinPage{};
        w.checked = now;
        w.path = f.path;
        w.mtime = f.mtimeSec;
        w.size = f.sizeBytes;
        w.info = wininfo::read(f.path);
        w.icon = w.info.pe ? stillwater::pe::cachedIconPng(f.path) : std::string();
    }
    // How it runs: again each time (Wine installed in the terminal, a Proton build added)
    w.planOk = winapps::plan(f.path, windowsRunner_, false, false, &w.plan);
    std::string dir = w.planOk ? w.plan.prefix : winapps::enclosingPrefix(f.path);
    if (dir.empty()) dir = winapps::isInstaller(f.path) ? winapps::installerPrefix(f.path) : winapps::sharedPrefix(winapps::RunnerKind::Wine);
    if (dir != w.prefixDir) { w.prefixDir = dir; w.prefixStamp = w.tricksStamp = -1; w.prefix = {}; w.tricks.clear(); }
    const int64_t ps = mtimeOf(dir + "/system.reg");
    w.prefixExists = ps >= 0;
    if (ps != w.prefixStamp) {
        w.prefixStamp = ps;
        w.prefix = ps >= 0 ? wineprefix::read(dir) : wineprefix::Info{};
    }
    const int64_t ts = mtimeOf(dir + "/winetricks.log");
    if (ts != w.tricksStamp) {
        w.tricksStamp = ts;
        w.tricks.clear();
        std::ifstream in(dir + "/winetricks.log");
        for (std::string l; std::getline(in, l);) {
            while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
            if (!l.empty()) w.tricks.insert(l);
        }
    }
    const std::string lp = winapps::logPath(f.path);
    const int64_t ls = mtimeOf(lp);
    if (ls != w.logStamp) {
        w.logStamp = ls;
        w.log = ls >= 0 ? wininfo::readLog(lp) : wininfo::LogInfo{};
    }
    return w;
}

std::string App::winKindLabel(const FileItem &f) {
    const auto &in = winPageFor(f).info;
    if (in.msi) return "Windows installer (MSI)";
    if (!in.installer.empty()) return "Windows installer (" + in.installer + ")";
    if (in.dll) return "Windows library";
    if (winapps::isInstaller(f.path)) return "Windows installer";
    if (in.dotnet) return ".NET program";
    return in.console ? "Windows console program" : "Windows program";
}

std::string App::winIcon(const FileItem &f) { return winPageFor(f).icon; }

// ── The left side ──

void App::winPreview(const FileItem *f, kit::Box pv, bool live, bool front) {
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
    const WinPage &wp = winPageFor(*f);
    const wininfo::Info &in = wp.info;
    if (!in.pe && !in.msi) {
        glyph(ui_, "error", pv.cx(), pv.cy() - 30.f, 56, P.errorColor);
        const auto ls = pageWrapText(ui_, in.error.empty() ? "It isn’t a Windows program: its name says so, its contents don’t." : in.error,
                                     type::bodyLarge, std::min(pv.w - 80.f, 520.f), 4);
        float ty = pv.cy() + 20.f;
        for (const auto &l : ls) { text(ui_, l, pv.cx(), ty, type::bodyLarge, P.colorOnSurface, Align::Center); ty += 22.f; }
        return;
    }
    const float px = pv.x + 16.f, pw = pv.w - 32.f;
    du.winScroll = std::clamp(du.winScroll, 0.f, du.winMax);
    Ui::Scope clip(ui_, pv, 0.f, -du.winScroll);
    float y = pv.y + 16.f;
    const wininfo::LogInfo &lg = wp.log;

    // ── What it printed ──
    if (du.winView == 1 && lg.exists) {
        PillSpec back{.text = "What it is", .icon = "arrow_back", .variant = PillVariant::Text, .compact = true};
        if (live) pillButton(ui_, "page/win/back", px - 6.f, y, back);
        text(ui_, "What it printed, " + when(lg.mtime), px + pillWidth(ui_, back) + 6.f, midBaseline(ui_, type::titleSmall, y, 32.f), type::titleSmall,
             P.colorOnSurface);
        y += 40.f;
        text(ui_, FsModel::collapseHome(winapps::logPath(f->path)), px, y + 12.f, type::bodySmall, muted);
        y += 26.f;
        const Mono m = monoFont(ui_);
        SkPaint ink;
        ink.setAntiAlias(true);
        const float maxChars = std::max(10.f, (pw - 16.f) / std::max(4.f, m.font.measureText("M", 1, SkTextEncoding::kUTF8)));
        for (const auto &raw : lg.tail) {
            std::string line = raw;
            for (size_t t; (t = line.find('\t')) != std::string::npos;) line.replace(t, 1, "    ");
            const bool bad = raw.find("err:") != std::string::npos || raw.find("not found") != std::string::npos ||
                             raw.find("Unhandled") != std::string::npos;
            const Rgba c = bad ? P.errorColor : P.colorOnSurface;
            ink.setColor(SkColor4f{c.r, c.g, c.b, bad ? 1.f : 0.88f}.toSkColor());
            // Wrapped, not cut: a log's ends matter; continuation rows indented
            size_t a = 0;
            bool first = true;
            do {
                const size_t room = size_t(maxChars) - (first ? 0 : 2);
                size_t n = std::min(room, line.size() - a);
                while (n > 0 && a + n < line.size() && (static_cast<unsigned char>(line[a + n]) & 0xC0) == 0x80) --n;  // whole characters
                if (n == 0) n = line.size() - a;
                if (y + kMonoH > pv.y + du.winScroll - 40.f && y < pv.bottom() + du.winScroll + 40.f)
                    ui_.canvas()->drawSimpleText(line.data() + a, n, SkTextEncoding::kUTF8, px + 8.f + (first ? 0.f : 16.f), y + m.ascent, m.font, ink);
                y += kMonoH;
                a += n;
                first = false;
            } while (a < line.size());
        }
        du.winMax = std::max(0.f, y + 16.f - pv.y - pv.h);
        return;
    }
    du.winView = 0;

    // ── Notices: what people ask first ──
    enum Tone { Info, Ok, Warn, Bad };
    struct Notice {
        Tone tone;
        std::string icon, title, detail;
        std::vector<std::pair<std::string, std::string>> acts;  // id, label (the first filled)
    };
    std::vector<Notice> notes;
    const bool mine = winRun_.path == f->path;
    const std::string runner = wp.planOk ? wp.plan.runner.label : std::string();
    const bool installer = in.msi || !in.installer.empty() || winapps::isInstaller(f->path);
    if (mine && winRun_.waiting)
        notes.push_back({Info, "terminal", winRun_.what + " in the terminal below", "Answer its questions there. When it’s back at its prompt, this page looks again.", {}});
    if (armOnly(in))
        notes.push_back({Bad, "block", "Made for ARM computers", "It’s a Windows on ARM program; Wine runs it only on an ARM computer, and this one is " +
                         Packages::machineArch() + ".", {}});
    if (in.dll)
        notes.push_back({Info, "info", "A library, not a program", "Programs beside it load it; on its own it doesn’t run.", {}});
    if (!wp.planOk) {
        const std::string cmd = systemInstall("wine winetricks");
        std::vector<std::pair<std::string, std::string>> acts;
        if (!cmd.empty()) acts.push_back({"page/win/getwine", "Install Wine"});
        notes.push_back({Bad, "block", "Nothing here runs Windows programs",
                         std::string("Wine runs most of them") + (cmd.empty() ? ": install it with your distribution’s software tool." : ".") +
                             " Lutris brings Proton and umu-run too, for games." +
                             (Packages::system().apt ? " 32-bit programs need i386 packages too (dpkg --add-architecture i386)." : ""),
                         acts});
    }
    // An installer that has run already: its own Windows holds what it installed
    if (installer && wp.planOk && wp.plan.ownPrefix && wp.prefixExists && !wp.prefix.programs.empty()) {
        std::string names;
        for (size_t i = 0; i < wp.prefix.programs.size() && i < 3; ++i) names += (i ? ", " : "") + wp.prefix.programs[i].name;
        if (wp.prefix.programs.size() > 3) names += " and " + std::to_string(wp.prefix.programs.size() - 3) + " more";
        const std::string first = wp.prefix.programs.front().name;
        notes.push_back({Ok, "check_circle", "Installed already, in a Windows of its own",
                         names + ", in " + FsModel::collapseHome(wp.prefixDir) + ". Running the installer again repairs or updates it.",
                         {{"page/win/prog/0", first.size() <= 20 ? "Open " + first : std::string("Open it")}, {"page/win/trash", "Move the installer to the trash"}}});
    }
    if (wp.planOk && wp.plan.insidePrefix)
        notes.push_back({Info, "wine_bar", "Part of a Windows prefix", "It runs in " + FsModel::collapseHome(wp.prefixDir) + ", with " + runner +
                         ", among what was installed there.", {{"page/win/prefix", "Open the prefix"}}});
    // The last run: what went wrong, and the fix
    if (lg.exists) {
        std::vector<std::pair<std::string, std::string>> acts;
        std::vector<std::string> pending, done, noVerb;
        for (size_t i = 0; i < lg.fixes.size(); ++i) {
            const auto &fx = lg.fixes[i];
            if (fx.verb.empty()) noVerb.push_back(fx.what);
            else if (wp.tricks.count(fx.verb)) done.push_back(fx.verb);
            else {
                pending.push_back(fx.what);
                if (acts.size() < 2) acts.push_back({"page/win/fix/" + std::to_string(i), "Install " + fx.verb});
            }
        }
        std::string dlls;
        for (size_t i = 0; i < lg.missingDlls.size() && i < 4; ++i) dlls += (i ? ", " : "") + lg.missingDlls[i];
        if (lg.missingDlls.size() > 4) dlls += " and " + std::to_string(lg.missingDlls.size() - 4) + " more";
        if (!pending.empty() || !noVerb.empty()) {
            std::string d = "Missing: " + dlls + ". ";
            if (!pending.empty()) {
                std::string list;
                for (size_t i = 0; i < pending.size(); ++i) list += (i ? (i + 1 == pending.size() ? " and " : ", ") : "") + pending[i];
                d += "winetricks brings " + list + " into its Windows" + (wp.plan.runner.kind == winapps::RunnerKind::Proton ? ", through umu-run." : ".");
            }
            if (!done.empty()) {
                std::string list;
                for (size_t i = 0; i < done.size(); ++i) list += (i ? ", " : "") + done[i];
                d += " " + list + (done.size() == 1 ? " is" : " are") + " there now.";
            }
            if (!noVerb.empty()) d += " " + noVerb.front() + " comes with the graphics driver, not winetricks.";
            acts.push_back({"page/win/log", "What it printed"});
            notes.push_back({Warn, "extension", "It needed " + (lg.missingDlls.size() == 1 ? lg.missingDlls.front() : "libraries Windows doesn’t have") +
                             " the last time", d, acts});
        } else if (!done.empty() && wp.tricksStamp > lg.mtime) {
            std::string list;
            for (size_t i = 0; i < done.size(); ++i) list += (i ? ", " : "") + done[i];
            notes.push_back({Ok, "check_circle", list + " is in its Windows now", "It was missing " + dlls + " the last time: run it again to see if that was all.",
                             {{"page/win/run", installer ? "Run the installer again" : "Run it again"}, {"page/win/log", "What it printed"}}});
        }
        if (lg.needsMono) {
            const std::string cmd = Packages::system().apt ? std::string() : systemInstall("wine-mono");
            std::vector<std::pair<std::string, std::string>> ma;
            if (!cmd.empty()) ma.push_back({"page/win/getmono", "Install Wine Mono"});
            ma.push_back({"page/win/log", "What it printed"});
            notes.push_back({Warn, "extension", "It needs Wine Mono", "Wine’s stand-in for .NET wasn’t there when it ran. " +
                             std::string(cmd.empty() ? "Wine offers to download it on a new prefix’s first start." : "Your distribution packages it."), ma});
        }
        if (lg.crashed && pending.empty() && !lg.needsMono)
            notes.push_back({Bad, "error", "It crashed the last time (" + when(lg.mtime) + ")",
                             lg.crashLine.empty() ? "Wine caught an unhandled exception." : lg.crashLine, {{"page/win/log", "What it printed"}}});
    }
    if (in.dotnet && !lg.needsMono)
        notes.push_back({Info, "info", "A .NET program", "Wine runs it on Wine Mono; a program that wants Microsoft’s own .NET needs winetricks’ dotnet48 in its Windows.", {}});
    if (wp.planOk && wp.plan.newPrefix && wp.plan.ownPrefix && !in.dll)
        notes.push_back({Info, "wine_bar", "It gets a Windows of its own",
                         "An installer: what it installs is kept apart, in " + FsModel::collapseHome(wp.prefixDir) +
                             (wp.plan.runner.kind == winapps::RunnerKind::Proton ? ". Proton’s first start takes a while." : "."), {}});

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
        sk_sp<SkImage> img = wp.icon.empty() ? nullptr : kit::iconImage(wp.icon, 128);
        if (img) {
            const float s = std::min(ib.w / float(img->width()), ib.h / float(img->height()));
            const Box d{ib.cx() - float(img->width()) * s / 2.f, ib.cy() - float(img->height()) * s / 2.f, float(img->width()) * s, float(img->height()) * s};
            ui_.canvas()->drawImageRect(img, d.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
        } else {
            fill(ui_, ib, 16.f, fade(P.primary, 0.14f));
            glyph(ui_, installer ? "install_desktop" : "wine_bar", ib.cx(), ib.cy(), 34, P.primary);
        }
        const float tx = ib.right() + 16.f, tw = pw - (tx - px);
        const std::string product = in.product();
        const std::string title = product.empty() ? fs::path(f->path).stem().string() : product;
        text(ui_, elided(ui_, title, type::titleLarge.bold(600), tw), tx, y + 26.f, type::titleLarge.bold(600), P.colorOnSurface);
        std::string sub;
        auto add = [&](const std::string &s) {
            if (!s.empty() && s != title && sub.find(s) == std::string::npos) sub += (sub.empty() ? "" : "  ·  ") + s;
        };
        add(in.company());
        add(in.description());
        if (const std::string v = in.version(); !v.empty()) add("version " + v);
        if (sub.empty()) sub = product.empty() ? "It says nothing about itself: no name, maker or version inside." : std::string();
        const auto sl = pageWrapText(ui_, sub, type::bodyMedium, tw, 2);
        float sy = y + 50.f;
        for (const auto &l : sl) { text(ui_, l, tx, sy, type::bodyMedium, muted); sy += 19.f; }
        y = std::max(ib.bottom(), sy - 6.f) + 14.f;
    }
    {
        std::string about = in.msi ? in.comments : std::string();
        if (about.empty() && in.strings.count("Comments")) about = in.strings.at("Comments");
        if (!about.empty() && about != in.description()) {
            const auto dl = pageWrapText(ui_, about, type::bodyMedium, std::min(pw, 760.f), 6);
            for (const auto &l : dl) { text(ui_, l, px, y + 14.f, type::bodyMedium, P.colorOnSurface); y += 20.f; }
            y += 12.f;
        }
    }

    // ── How it runs here: tiles ──
    struct Tile {
        std::string title;
        std::vector<std::pair<std::string, bool>> lines;  // text, muted
        bool programs = false;
    };
    std::vector<Tile> tiles;
    if (wp.planOk) {
        Tile t{"Runs with", {{runner, false}}};
        if (wp.plan.runner.kind == winapps::RunnerKind::Proton) t.lines.push_back({"through umu-run", true});
        if (wp.plan.runner.kind == winapps::RunnerKind::Wine && winapps::protonAvailable())
            t.lines.push_back({"or " + winapps::protonBuilds().front().label, true});
        else if (wp.plan.runner.kind == winapps::RunnerKind::Proton && winapps::wineAvailable())
            t.lines.push_back({"or " + winapps::wine().label, true});
        tiles.push_back(t);
    }
    {
        Tile t{"Its Windows", {{FsModel::collapseHome(wp.prefixDir), false}}};
        t.lines.push_back({wp.plan.insidePrefix ? "the prefix it sits in" : wp.plan.ownPrefix ? "its own, as an installer" : "shared with other programs", true});
        if (wp.prefixExists) {
            std::string s = wp.prefix.windows;
            if (!wp.prefix.arch.empty()) s += (s.empty() ? "" : " · ") + wp.prefix.arch;
            if (!s.empty()) t.lines.push_back({s, true});
        } else {
            t.lines.push_back({"not made yet: the first start does", true});
        }
        tiles.push_back(t);
    }
    if ((wp.plan.ownPrefix || wp.plan.insidePrefix) && wp.prefixExists && !wp.prefix.programs.empty()) {
        Tile t{"Installed in it", {}, true};
        for (size_t i = 0; i < wp.prefix.programs.size() && i < 4; ++i) t.lines.push_back({wp.prefix.programs[i].name, false});
        if (wp.prefix.programs.size() > 4) t.lines.push_back({"and " + std::to_string(wp.prefix.programs.size() - 4) + " more", true});
        tiles.push_back(t);
    }
    {
        Tile t{"Last run", {}};
        if (lg.exists) {
            t.lines.push_back({when(lg.mtime), false});
            t.lines.push_back({lg.crashed ? "it crashed" : !lg.missingDlls.empty() ? "libraries were missing" : "nothing went wrong that Wine said", true});
        } else {
            t.lines.push_back({"Not run from Files yet", false});
            t.lines.push_back({"what it prints is kept", true});
        }
        tiles.push_back(t);
    }
    if (!tiles.empty()) {
        const int cols = std::max(1, std::min(int(tiles.size()), int((pw + 10.f) / 220.f)));
        const float tw = (pw - 10.f * float(cols - 1)) / float(cols);
        for (size_t r = 0; r < tiles.size(); r += size_t(cols)) {
            float rowH = 0.f;
            for (size_t c = r; c < std::min(tiles.size(), r + size_t(cols)); ++c)
                rowH = std::max(rowH, 14.f + 18.f + float(tiles[c].lines.size()) * (tiles[c].programs ? 30.f : 21.f) + 12.f);
            for (size_t c = r; c < std::min(tiles.size(), r + size_t(cols)); ++c) {
                const Tile &t = tiles[c];
                const Box tb{px + float(c - r) * (tw + 10.f), y, tw, rowH};
                fill(ui_, tb, 14.f, P.dark ? fade(P.surfaceContainerHigh, 0.9f) : P.surfaceContainerLowest);
                std::string up = t.title;
                for (auto &ch : up) ch = char(std::toupper(static_cast<unsigned char>(ch)));
                text(ui_, up, tb.x + 14.f, tb.y + 14.f + 11.f, type::labelSmall, muted);
                float ly = tb.y + 14.f + 18.f;
                for (size_t k = 0; k < t.lines.size(); ++k) {
                    const auto &[s, quiet] = t.lines[k];
                    if (t.programs && !quiet) {
                        const auto &pg = wp.prefix.programs[k];
                        const std::string ic = stillwater::pe::cachedIconPng(pg.exe);
                        sk_sp<SkImage> ai = ic.empty() ? nullptr : kit::iconImage(ic, 48);
                        const Box ab{tb.x + 14.f, ly + 3.f, 24.f, 24.f};
                        if (ai) ui_.canvas()->drawImageRect(ai, ab.sk(), SkSamplingOptions(SkFilterMode::kLinear, SkMipmapMode::kLinear), nullptr);
                        else glyph(ui_, "wine_bar", ab.cx(), ab.cy(), 20, P.primary);
                        float nameW = tb.w - 14.f - 32.f - 14.f;
                        if (live && wp.planOk) {
                            PillSpec op{.text = "Open", .variant = PillVariant::Text, .compact = true};
                            const float ow = pillWidth(ui_, op);
                            pillButton(ui_, "page/win/prog/" + std::to_string(k), tb.right() - 8.f - ow, ly - 1.f, op);
                            nameW -= ow;
                        }
                        text(ui_, elided(ui_, s, type::bodyMedium, nameW), ab.right() + 8.f, midBaseline(ui_, type::bodyMedium, ly, 30.f), type::bodyMedium,
                             P.colorOnSurface);
                        ly += 30.f;
                    } else {
                        text(ui_, elided(ui_, s, type::bodyMedium, tb.w - 28.f), tb.x + 14.f, ly + 15.f, type::bodyMedium, quiet ? muted : P.colorOnSurface);
                        ly += 21.f;
                    }
                }
            }
            y += rowH + 10.f;
        }
    }
    {
        float bx = px - 6.f;
        bool any = false;
        if (lg.exists && live) {
            PillSpec ps{.text = "What it printed", .icon = "notes", .variant = PillVariant::Text, .compact = true};
            pillButton(ui_, "page/win/log", bx, y + 2.f, ps);
            bx += pillWidth(ui_, ps) + 6.f;
            any = true;
        }
        if (wp.prefixExists && live) {
            PillSpec ps{.text = "Open its Windows", .icon = "folder_open", .variant = PillVariant::Text, .compact = true};
            pillButton(ui_, "page/win/prefix", bx, y + 2.f, ps);
            any = true;
        }
        if (any) y += 44.f;
    }
    du.winMax = std::max(0.f, y + 8.f - pv.y - pv.h);
}

// ── The panel ──

void App::winAboutRows(const FileItem &f, std::vector<std::pair<std::string, std::string>> &bigs,
                       std::vector<std::pair<std::string, std::string>> &facts) {
    const WinPage &wp = winPageFor(f);
    const auto &in = wp.info;
    if (in.pe || in.msi) {
        const std::string v = in.version();
        if (!v.empty() && v.size() <= 16) bigs.push_back({v, "version"});
        if (!in.machine.empty()) bigs.push_back({in.machine == "x86-64" ? "64-bit" : in.machine == "x86 (32-bit)" ? "32-bit" : in.machine, "Windows"});
        if (const std::string p = in.product(); !p.empty()) facts.push_back({"Product", p});
        if (const std::string c = in.company(); !c.empty()) facts.push_back({in.msi ? "Manufacturer" : "Company", c});
        if (const std::string d = in.description(); !d.empty() && d != in.product()) facts.push_back({"Description", d});
        if (!v.empty() && v.size() > 16) facts.push_back({"Version", v});
        facts.push_back({"Kind", winKindLabel(f)});
        if (!in.machine.empty()) facts.push_back({"Architecture", in.machine});
        if (in.msi && !in.platform.empty()) facts.push_back({"Platform", in.platform});
        if (!in.languages.empty()) facts.push_back({"Languages", in.languages});
        if (in.built > 0) facts.push_back({"Built", day(in.built)});
        if (in.created > 0) facts.push_back({"Created", day(in.created)});
        if (!in.appName.empty()) facts.push_back({"Made with", in.appName});
        if (auto it = in.strings.find("OriginalFilename"); it != in.strings.end() && !it->second.empty() && it->second != fs::path(f.path).filename().string())
            facts.push_back({"Original name", it->second});
        if (auto it = in.strings.find("LegalCopyright"); it != in.strings.end() && !it->second.empty()) facts.push_back({"Copyright", it->second});
        if (in.pe) facts.push_back({"Signature", in.signedPE ? "It has one (not checked here)" : "None"});
    }
    facts.push_back({"Size", f.size});
    facts.push_back({"Changed", f.modified});
    facts.push_back({"Location", FsModel::collapseHome(fs::path(f.path).parent_path().string())});
}

// ── Input ──

bool App::winPageButton(const kit::Event &e, const FileItem &f) {
    if (!e.under("page/win/")) return false;
    if (e.kind != Event::Click) return true;
    auto &du = page_.docUi;
    const WinPage &wp = winPageFor(f);
    std::string tail;
    auto runInTerm = [&](const std::string &cmd, const std::string &what) {
        if (cmd.empty()) return;
        winRun_ = {f.path, what, true, false};
        pageTermRun(cmd);
    };
    if (e.is("page/win/log")) { du.winView = 1; du.winScroll = 1e9f; }
    else if (e.is("page/win/back")) { du.winView = 0; du.winScroll = 0.f; }
    else if (e.is("page/win/run")) runWindowsProgram(f.path);
    else if (e.under("page/win/prog/", &tail)) {
        const size_t k = size_t(std::atoi(tail.c_str()));
        if (k < wp.prefix.programs.size()) runWindowsProgram(wp.prefix.programs[k].exe);
    } else if (e.is("page/win/prefix")) {
        const std::string dir = wp.prefixDir;
        page_.open = false;
        page_.shownPath.clear();
        ui_.snap("page/t", 0.f);
        navigateTo(dir);
    } else if (e.is("page/win/getwine")) {
        runInTerm(systemInstall("wine winetricks"), "Installing Wine");
    } else if (e.is("page/win/getmono")) {
        runInTerm(systemInstall("wine-mono"), "Installing Wine Mono");
    } else if (e.under("page/win/fix/", &tail)) {
        const size_t i = size_t(std::atoi(tail.c_str()));
        if (i < wp.log.fixes.size() && wp.planOk) {
            const auto &fx = wp.log.fixes[i];
            const std::string cmd = wininfo::winetricksCommand(wp.prefixDir, wp.plan.runner.kind == winapps::RunnerKind::Proton, wp.plan.runner.path, fx.verb);
            if (cmd.empty()) {
                const std::string get = systemInstall("winetricks");
                if (get.empty()) toastError("winetricks isn’t installed");
                else runInTerm(get, "Installing winetricks");
            } else {
                runInTerm(cmd, "Installing " + fx.verb);
            }
        }
    } else if (e.is("page/win/trash")) {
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

void App::winTermIdle(const std::string &path) {
    if (!winRun_.waiting || winRun_.path != path) return;
    winRun_.waiting = false;
    winRun_.done = true;
    winPage_.checked = {};  // the runner, the prefix's winetricks.log: looked at again
    dirty_ = true;
}

bool App::winPageWheel(double dy, int v120y) {
    auto &du = page_.docUi;
    if (du.pvBox.w <= 0.f || !du.pvBox.contains(float(px_), float(py_)) || du.winMax <= 0.f) return false;
    const float d = v120y != 0 ? float(v120y) / 120.f * 3.f * kMonoH * 1.5f : float(dy);
    du.winScroll = std::clamp(du.winScroll + d, 0.f, du.winMax);
    dirty_ = true;
    return true;
}

bool App::winPageKey(uint32_t sym, uint32_t mods) {
    auto &du = page_.docUi;
    if ((mods & MS_MOD_CTRL) || (mods & MS_MOD_ALT)) return false;
    const float step = std::max(120.f, du.pvBox.h - 60.f);
    float d = 0.f;
    switch (sym) {
    case XKB_KEY_Up: d = -60.f; break;
    case XKB_KEY_Down: d = 60.f; break;
    case XKB_KEY_Page_Up: d = -step; break;
    case XKB_KEY_Page_Down: d = step; break;
    case XKB_KEY_Home: d = -1e9f; break;
    case XKB_KEY_End: d = 1e9f; break;
    case XKB_KEY_BackSpace:
        if (du.winView == 0) return false;
        du.winView = 0;
        du.winScroll = 0.f;
        dirty_ = true;
        return true;
    default: return false;
    }
    if (du.winMax <= 0.f) return false;
    du.winScroll = std::clamp(du.winScroll + d, 0.f, du.winMax);
    dirty_ = true;
    return true;
}

}  // namespace files
